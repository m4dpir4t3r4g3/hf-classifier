// Decodes what can be decoded: every emission the detector reports gets its
// own channel out of the channelizer, turned into the audio of a USB
// receiver, and fed to the decoders that fit its bandwidth. A decoder's text
// is only published once it passes that decoder's quality gate; the first
// decoder to pass wins the emission and the other candidates are dropped.
//
// The gates: SITOR-B/NAVTEX and ALE have their own error detection (FEC,
// Golay, CRC). CW, PSK and RTTY have none, and fed a signal of another mode
// (random-data FSK, one tone of an MFSK signal, BPSK without Varicode) they
// print letters that pass any per-character statistic; their text must also
// read like what people send (callsigns, radio and common words, signal
// reports, or five-character code groups), and PSK must have a high decoder
// quality. Measured on synthetic signals of other modes: no false decodes.
//
//   Emission (Detector) -> session: Channelizer channel centred on the
//     emission, 12 kHz complex -> USB audio with the emission centred at
//     `audioCentre` -> candidate decoders -> quality gate -> DecodeEvent
//
// Candidates by occupied bandwidth B (the band holding 99 % of the power;
// measured, so generous ranges):
//
//   B <= 700 Hz        CW (morse; a strong hard-keyed tone measures wide)
//   B <= 250 Hz        PSK31, PSK63, PSK125 from 100 Hz; QPSK at the same rates
//   250 .. 800 Hz      PSK250, QPSK250
//   500 .. 1250 Hz     PSK500, QPSK500 (below ALE: a session is ALE or not)
//   200 .. 700 Hz      SITOR-B / NAVTEX (100 Bd, 170 Hz), RTTY 45.45 Bd / 170 Hz
//   350 .. 900 Hz      RTTY 50 Bd / 450 Hz
//   1300 .. 3600 Hz    ALE 2G (8FSK) and 3G/4G (8PSK bursts)
//
// Radars, DRM broadcasts and wideband modems come named by the
// WideSignalFinder (Emission::wide): no session, only their label.
//
// The user's locks (DecodeLock) have a decoder each for good, on a channel
// fixed at the lock's frequency, fed while an emission is in its band:
// those emissions get no session (LockBand, lockSamples).
//
// After 3 s of audio, decoders for what the feature meter measured join:
// RTTY at a measured 2-FSK shift and rate, BPSK and QPSK at a measured PSK
// rate of 31.25 to 500 Bd (addMeasuredCandidates).
//
// FT8 and FT4 are decoded separately, per sub-band rather than per emission:
// a 3 kHz channel at each dial frequency of ft8DialFrequenciesKhz() /
// ft4DialFrequenciesKhz() inside the band, cut into UTC slots (15 s / 7.5 s)
// and decoded in a worker thread (at most 50 messages per slot). Emissions
// inside these sub-bands get no session of their own. Only when the channels
// are exactly 12 kHz (every SDRconnect rate gives that).
//
// Threads: channelSamples() is the Channelizer's channel callback. It only
// keeps a session's (and a listed HFDL channel's) samples; at the end of
// each Channelizer block the sessions process theirs in parallel, on a
// pool of Config::threads, each touching only its own state, and their
// decodes and features are handed on afterwards, in channel order, in the
// caller's thread (so the results do not depend on the threads). The
// emission calls may come from the Channelizer's spectrum callback (adding
// and removing channels is safe there, but not from the channel callback).
// FT8/FT4 are decoded in a worker thread of their own; their results are
// delivered by poll() (call it regularly) and flush().
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "hfc/channelizer.hpp"
#include "hfc/detector.hpp"
#include "hfc/features.hpp"
#include "hfc/fax.hpp"
#include "hfc/frequency_list.hpp"
#include "hfc/interference.hpp"
#include "hfc/wide_signal.hpp"
#include "hfc/dsp.hpp"
#include "hfc/worker_pool.hpp"

namespace hfc {

// Does decoded text read like something people send (callsigns, radio
// words, signal reports; or groups of five)? The gate of the decoders
// without error detection of their own (CW, PSK, RTTY). Exposed for tests.
bool looksLikeTraffic(const std::string& text);
// Morse that may pass without known words when its emission is measured as
// a keyed tone (OOK): at least 6 words, not mostly noise-like ones.
bool looksLikeKeyedText(const std::string& text);

struct DecodeEvent {
  uint64_t emissionId = 0;  // 0: not tied to a detected emission (FT8 below the detection threshold)
  double utc = 0;           // when the text was received (FT8: start of the transmission)
  std::string decoder;      // "CW", "PSK31", "NAVTEX", "SITOR-B", "RTTY 45.45/170", "ALE 2G", "FT8", ...
  std::string text;
  double freqHz = 0;        // RF: the emission's centre (FT8/FT4: of the signal)
  double quality = 0;       // 0..1, the decoder's own measure
  bool first = false;       // the first text of this decoder on this emission: the identification
  // A received picture (radiofax) that `text`, which holds "[picture]",
  // is about; else null.
  std::shared_ptr<const FaxImage> image;
  std::string lock;         // read by a lock's decoder (DecodeLock::id), else ""
};

// A frequency the user locked a decoder to (an emission's "Lock"): one
// decoder of its own for good, on a channel that stays at `hz`. It reads
// while the detector has an emission in its band, from just before that
// emission began (the channel's audio is kept a few seconds), and keeps
// what it learnt (Morse: the tone, speed and levels) however long the
// station is off, so a station back after minutes or days is read from its
// first signal on. The speed it reads Morse at is reported
// (Config::lockTiming), for the user to see; a new run's decoder measures
// it again from the first seconds (a station's partner on the same
// frequency, at another speed, may have been the last one read). Emissions
// in the band get no session of their own: the lock's text is theirs.
// Everything it reads is published (the user said what it is), so it reads
// short messages too.
struct DecodeLock {
  std::string id;
  double hz = 0;        // RF: the station (Morse: its tone)
  double widthHz = 0;   // the band, centred on hz, that its emissions are in (0: lockWidth(decoder))
  std::string decoder;  // a name chosenDecoders() lists, or "RTTY <baud>/<shift>"
};

// A frequency window the user set (on the waterfall, or a marker's "decode
// only with"): an emission centred in it gets only `decoder` (a name
// DecoderHost::chosenDecoders() lists, or "RTTY <baud>/<shift>"), or with
// "none" no session at all (no decoding, no classification). Where windows
// overlap, the narrowest decides.
struct DecodeRule {
  double loHz = 0, hiHz = 0;  // RF
  std::string decoder;
  // A marker's (its id; "" for a window): its Morse decoder is kept between
  // the station's transmissions for as long as the program runs, and the
  // speed it learns is reported (Config::markerTiming); `wpm`, the speed
  // learnt before (0: none), starts the next one.
  std::string marker;
  double wpm = 0;
};

class DecoderHost {
 public:
  struct Config {
    bool enable = true;       // per-emission decoding
    bool ftx = true;          // FT8 / FT4 sub-bands
    int maxSessions = 48;     // emissions decoded at once (and as many more with Morse only); more are left undecoded
    // What the processing is spent on (changeable while running: setPolicy).
    bool measureUnknown = true;   // measure and classify emissions no decoder fits
    double giveUpSeconds = 120;   // an emission no decoder has read in this long is left (0: never)
    double minSnrDb = 0;          // emissions weaker than this get no session
    int threads = 0;              // threads for the sessions, the caller's included (0: as many as useful)
    // Decoder families switched off: "CW", "PSK", "RTTY", "SITOR-B", "DSC",
    // "ALE", "Akula", "4:3 code", "Serial modem" (wideband data too),
    // "FAX", "SSTV", "TIME", "DRM", "Voice", "Radar" (per emission) and
    // "FT8", "FT4", "WSPR", "HFDL" (the sub-bands and listed channels
    // decoded all the time).
    std::set<std::string> disabled;
    double audioCentre = 1500.0;
    // Known frequencies (may be null): shown with an emission's features,
    // rank the catalogue's modes, and name decoders to try.
    std::shared_ptr<const FrequencyList> frequencies;
    // Interference near the receiver (InterferenceModel): steady narrow
    // lines are learnt, and those on a comb of them labelled "Interference"
    // once measured (their sessions end then). Shared by the receivers and
    // kept between runs by the program. Null: none.
    std::shared_ptr<InterferenceModel> interference;
    std::shared_ptr<const std::vector<DecodeRule>> rules;  // the user's windows (setPolicy changes them)
    std::shared_ptr<const std::vector<DecodeLock>> locks;  // the user's locks (setPolicy changes them)
    // A marker's Morse decoder learnt its station's speed (from the
    // processing thread; may be empty).
    std::function<void(const std::string& marker, double wpm)> markerTiming;
    // ... a lock's (by its id; at most when the speed changed by 1.5 WPM).
    std::function<void(const std::string& lock, double wpm)> lockTiming;
  };
  using DecodeFn = std::function<void(const DecodeEvent&)>;
  // An emission's measured features (FeatureMeter): once after 8 s of
  // audio, or when it ends earlier (from 1.5 s). Before that, when the
  // emission starts on a listed frequency, once with only `listed` filled
  // in (`valid` false).
  using FeaturesFn = std::function<void(uint64_t emissionId, const EmissionFeatures&)>;
  void setFrequencies(std::shared_ptr<const FrequencyList> list) {
    cfg_.frequencies = std::move(list);
    planHfdl();
  }
  // The listed HFDL channels inside the band (their dial frequencies).
  std::vector<double> hfdlChannels() const;

  // Changes maxSessions, measureUnknown, giveUpSeconds, minSnrDb, disabled,
  // rules and locks of the Config (from the thread that feeds it). Sessions
  // of decoders now disabled end; sub-bands are planned again. A new lock
  // takes over the decoder already reading its station (a session's, or one
  // parked there), with what it learnt; a lock removed publishes what it
  // holds, and its emissions get sessions again.
  void setPolicy(const Config& policy);
  // The band a lock of `decoder` reads emissions in when it gives none.
  static double lockWidth(const std::string& decoder);
  // The decoders a lock can have (those of chosenDecoders() that read text
  // or pictures), and whether `name` is one.
  static std::vector<std::string> lockDecoders();
  static bool lockable(const std::string& name);
  // Is decoder family `family` (or the decoder named `name`, by its
  // family) switched off?
  bool disabled(const std::string& name) const;
  // Does an emission starting at `hz`, `bwHz` wide (at `utc`), start on a
  // line of interference near the receiver, measured there before, on a
  // comb (InterferenceModel::knownLine)? Within a quarter of its width (the
  // detector's first estimate of a narrow emission is a few bins wide and
  // off by up to half of them), 12 Hz at least. Never where a frequency
  // list names a station (within 100 Hz), in a window the user gave a
  // decoder, or with the "Interference" family switched off.
  bool knownInterference(double hz, double bwHz, double utc) const;
  // Leave emission `id`: its session ends and it gets no new one.
  void ignore(uint64_t emissionId);

  // Where the processing time went, since the start (seconds of CPU time
  // of this thread and of the FT8/WSPR worker), and what each session is
  // doing now.
  struct SessionInfo {
    uint64_t emissionId = 0;
    double centreHz = 0, widthHz = 0, snrDb = 0;
    double channelHz = 0;   // where its channel is centred
    std::string state;      // "decoding", "trying", "measuring"; "locked" (a lock's, reading), "waiting" (a lock's, nothing in its band)
    std::string decoder;    // the winner (decoding), else the decoders tried, comma-separated
    double ageSeconds = 0;  // since the session started
    double cpuSeconds = 0;
    std::string lock;       // a lock's (its id; emissionId 0 while waiting), else ""
  };
  struct Usage {
    std::map<std::string, double> seconds;  // by activity: "decoder CW", "measuring", "FT8/FT4", ...
    double inside = 0;                      // of this thread's, spent in channelSamples
    std::vector<SessionInfo> sessions;
    int givenUp = 0, ignored = 0, measuredOnly = 0;  // emissions left so far, by reason
    // Emissions still known (on the air, or ended within a minute) that were
    // left, with why: 'g' given up, 'i' stopped by the user, 'm' measured,
    // no decoder for them.
    std::vector<std::pair<uint64_t, char>> leftRecent;
    std::size_t leftKept = 0;  // remembered one by one (those on the air of late)
  };
  Usage usage() const;
  using UtcFn = std::function<double(uint64_t inputSample)>;

  DecoderHost(Channelizer& channelizer, const Config& config);
  ~DecoderHost();
  DecoderHost(const DecoderHost&) = delete;
  DecoderHost& operator=(const DecoderHost&) = delete;

  void setDecodeCallback(DecodeFn fn) { decodeFn_ = std::move(fn); }
  void setFeaturesCallback(FeaturesFn fn) { featuresFn_ = std::move(fn); }
  // Maps an input sample index (Channelizer numbering) to UTC.
  void setUtcFunction(UtcFn fn) { utcFn_ = std::move(fn); }
  // Receiver centre frequency (RF Hz). A change ends all sessions (flushing
  // their decoders) and re-plans the FT8/FT4 sub-bands.
  void setCentre(double hz);

  void emissionStarted(const Emission& e);
  void emissionUpdated(const Emission& e);
  void emissionEnded(const Emission& e);
  void channelSamples(int channelId, const cfloat* samples, std::size_t n, uint64_t firstSample);

  // Delivers finished FT8/FT4 slots.
  void poll();
  // End of input: flushes every decoder, decodes the last FT8/FT4 slots if
  // long enough, waits for the worker and delivers everything.
  void flush();

  std::size_t sessions() const { return sessions_.size(); }
  // The emissions whose Morse is being read now, and until when: the decoder
  // reads a station through fades that hide it from the detector, which must
  // not end its emission meanwhile (Detector::heard).
  std::vector<std::pair<uint64_t, double>> beingRead() const;
  // The telegraphs (F1B: two tones keyed in turn) its sessions' meters have
  // recognised, for the detector to follow as one signal each.
  std::vector<WideSignal> telegraphs() const;
  // RF ranges where no voice is to be looked for: the radiofaxes (from their
  // start tones on) and SSTV pictures being received, and where Akula was
  // recognised in the last 90 s (it comes in bursts).
  const std::vector<std::pair<double, double>>& notVoice() const { return notVoice_; }
  // RF ranges of the FT8/FT4 sub-bands being decoded.
  struct Band {
    double dialHz;
    bool ft4;
    bool wspr;
  };
  std::vector<Band> ftxBands() const;
  // Decoder names a session would try for an emission of this bandwidth.
  static std::vector<std::string> candidatesFor(double bandwidthHz);
  // The decoders a window or marker can be given ("RTTY <baud>/<shift>" is
  // accepted too, at 30-300 Bd and 50-1100 Hz), and whether `name` is one.
  static std::vector<std::string> chosenDecoders();
  static bool choosable(const std::string& name);
  // Decoders that were to listen to an audio view their session lacks
  // (left out; a bug if not 0), since the program started: for the tests.
  static int viewMisses();

 private:
  struct Session;
  struct FtxBand;
  struct HfdlBand;
  struct LockBand;
  class FtxWorker;

  // The locks (by id), each with its decoder, and their channels.
  std::map<std::string, std::unique_ptr<LockBand>> locks_;
  std::map<int, LockBand*> lockChannels_;  // by channel id
  // Brings locks_ in line with cfg_.locks and the receiver's band: channels
  // for the locks inside it (their decoders kept), what the ones gone held
  // published.
  void planLocks();
  // The lock whose band emission `e` is in (null: none).
  LockBand* lockFor(const Emission& e) const;
  // A new lock's decoder: the one reading its station now, if any (a
  // session's, which ends; or a parked Morse decoder).
  void adoptDecoder(LockBand& b);
  void closeLock(LockBand& b);
  void lockSamples(LockBand& b, const cfloat* samples, std::size_t n, uint64_t firstSample);
  void publishLock(LockBand& b, bool all, double utc);
  // Before each block's samples are processed: the emissions in each
  // lock's band (in the caller's thread; the lock's job reads its copy).
  void noteLockEmissions();

  bool inFtxBand(double loHz, double hiHz) const;
  void startSession(const Emission& e);
  // Ends a session, publishing what its decoder still holds; `park`: its
  // emission ended, and its Morse decoder is kept for the next one there.
  void endSession(std::map<int, std::unique_ptr<Session>>::iterator it, bool park = false);
  // Morse decoders of emissions that ended, kept a while by frequency: the
  // next emission there (the same station after a pause, or the other side
  // of a contact) continues with what the decoder learnt and the text it
  // read (CwCandidate).
  struct ParkedCw;
  std::vector<std::unique_ptr<ParkedCw>> parkedCw_;
  void parkCw(Session& s);
  void expireParked(double now, std::size_t count = static_cast<std::size_t>(-1));
  // (`marker`: the session's; a marker's own decoder is taken first.)
  std::unique_ptr<ParkedCw> takeParkedCw(const Emission& e, double bandwidthHz, const std::string& marker = "");
  // A marker's station's speed, learnt this run (by marker id).
  std::map<std::string, double> markerWpm_;
  void noteMarkerSpeed(const std::string& marker, bool passed, double wpm);
  // Ends it silently (its emission turned out to be part of another).
  void dropSession(std::map<int, std::unique_ptr<Session>>::iterator it);
  void planFtx();
  void planHfdl();
  bool inHfdlBand(double loHz, double hiHz) const;
  void hfdlSamples(HfdlBand& b, const cfloat* samples, std::size_t n, uint64_t firstSample);
  void ftxSamples(FtxBand& b, const cfloat* samples, std::size_t n, uint64_t firstSample);
  void submitSlot(FtxBand& b);
  void emit(const DecodeEvent& e);
  void deliver(const DecodeEvent& e);
  // The sessions' and HFDL channels' kept samples, processed in parallel.
  void runPending();
  void sessionSamples(Session& s, const cfloat* samples, std::size_t n, uint64_t firstSample);
  // The time accounting of the job running in this thread, or the host's.
  std::map<std::string, double>& busyMap();
  double& insideTime();
  // Measures the session's features and reports them (once).
  void reportFeatures(Session& s, bool last = false);
  // At 3 s: decoders for the parameters measured (RTTY at the measured
  // shift and rate, BPSK and QPSK at the measured rate), fed the audio so far.
  void addMeasuredCandidates(Session& s);
  void markKeyed(Session& s);
  double utcOf(uint64_t sample) const;

  Channelizer& ch_;
  Config cfg_;
  double rate_;  // the channels' sample rate: 12 kHz for every SDRconnect rate
  DecodeFn decodeFn_;
  FeaturesFn featuresFn_;
  UtcFn utcFn_;
  double centre_ = 0;
  bool centreSet_ = false;
  std::map<int, std::unique_ptr<Session>> sessions_;  // by channel id
  std::map<uint64_t, int> byEmission_;                // emission id -> channel id
  std::map<uint64_t, Emission> active_;               // for tying FT8 decodes to emissions
  std::map<int, std::unique_ptr<FtxBand>> ftx_;       // by channel id
  std::map<int, std::unique_ptr<HfdlBand>> hfdl_;     // by channel id
  std::unique_ptr<FtxWorker> worker_;
  // Time accounting (this thread) and emissions left, by reason.
  struct Chunk {
    std::vector<cfloat> samples;
    uint64_t firstSample = 0;
  };
  std::map<int, std::vector<Chunk>> pending_;  // by channel id, until the block ends
  std::unique_ptr<WorkerPool> pool_;
  std::map<std::string, double> busy_;
  double inside_ = 0;
  double lastEnforce_ = -1;
  double nowUtc_ = -1;  // the latest time an emission was seen (stream time)  // stream time of the last enforce()
  // 'g' given up, 'i' ignored, 'm' measured, no decoder for it. Forgotten with
  // the emission (active_), and only counted then.
  std::map<uint64_t, char> left_;
  std::map<char, int> leftBefore_;
  void forgetLeft(uint64_t id);
  // Ends sessions that the policy no longer wants (given up, disabled).
  void enforce();
  // Removes the session's decoders of families switched off.
  void prune(Session& s);
  // A session to make room for one that can be decoded: one measuring an
  // emission no decoder fits, if there is one.
  bool evictForDecodable();
  bool evictUndecided();
  bool evictAnyUnchosen();  // for an emission in a window the user gave a decoder
  // The Morse band service: sessions decoding Morse only do not count
  // against maxSessions (there may be as many of them again).
  bool light(const Session& s) const;
  int heavySessions() const;
  int lightSessions() const;
  bool evictUndecidedMorse();
  bool evictPausedMorse();
  // Steady narrow lines measured (reportFeatures, on the workers): when a
  // comb is found, those of them still on the air and on it are labelled
  // too (labelCombLines, from enforce).
  struct MeasuredLine {
    uint64_t id;
    double hz;
    bool labelled;
  };
  std::mutex linesMu_;
  std::vector<MeasuredLine> measuredLines_;
  std::atomic<bool> combsChanged_{false};
  void labelCombLines();
  // Wide signals (Emission::wide) that the finder has named: a radar, DRM,
  // a wideband modem. Their emissions are labelled with it and described in
  // one line, a second after they began (or when they end), and get no
  // session. True for such an emission.
  bool nameWide(const Emission& e, bool ending = false);
  struct WideNamed {
    double since = 0;
    bool told = false;
  };
  std::map<uint64_t, WideNamed> wideNamed_;
  // A voice (Emission::wide of kind Voice) or an AM station (carrierHz):
  // labelled, with its sideband, dial and designator, told again when more is
  // known; no session. True for such an emission.
  bool nameVoice(const Emission& e, bool ending = false);
  struct VoiceNamed {
    bool told = false;
    double utc = 0, dialHz = 0;
    std::string label, mode, designator;
  };
  std::map<uint64_t, VoiceNamed> voiceNamed_;
  // Telegraphs: what the sessions' meters found, after each block; kept for
  // some minutes after one was last recognised (its next transmission is one
  // emission from the start), but dropped when what is there is not one.
  struct KnownTelegraph {
    WideSignal signal;  // (heardUtc: last recognised)
    bool idle = true;
    double agree = 0;
    // How often each rate and shift was measured lately (the usual one is
    // given: a weak one's shift is measured 10 Hz off now and then).
    std::map<int, double> rates, shifts;
  };
  std::vector<KnownTelegraph> telegraphs_;
  uint64_t nextTelegraph_ = 1;
  void noteTelegraphs();
  void noteNotVoice();
  std::vector<std::pair<double, double>> notVoice_;
  std::map<long, double> akulaAt_;  // channel in kHz: last recognised there (UTC)
  bool becomeTelegraphic(Session& s);
  // Labels a telegraph's emission "F1B" with its rate and shift, until a
  // decoder reads it; said again when one that idled begins to send.
  void nameTelegraph(const Emission& e);
  struct TelegraphNamed {
    double baud = 0, shiftHz = 0;
    bool idle = true;
  };
  std::map<uint64_t, TelegraphNamed> telegraphNamed_;
  // Labels a 2G ALE call nothing could be read of, when it ends; those read.
  void nameAle(const Emission& e);
  std::set<uint64_t> aleRead_;
  // Its measurements (features: what it is, and its dial), once it is sure.
  bool aleSure(const Emission& e) const;
  void tellAle(const Emission& e);
  std::set<uint64_t> aleTold_;
  // Serial modems whose session started over on their band's middle: how
  // often.
  std::map<uint64_t, int> moved_;
  const DecodeRule* ruleFor(double hz) const;
  // The one that decides for emission `e`. A window is for what the user
  // saw there: one over a modem (wider than 1 kHz) is not for the Morse
  // station on top of it (Emission::overlaid), nor one with a decoder of a
  // narrow mode, for that station, for the modem.
  const DecodeRule* ruleFor(const Emission& e) const;
  bool excluded(double loHz, double hiHz) const;  // in a "none" window
};

}  // namespace hfc
