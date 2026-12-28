// Automatic recording: emissions that fit the user's rules (Settings,
// "Automatic recording") are recorded without anyone pressing a button.
//
// Just the emission (the default): an emission that could fit is recorded
// from its start, the moments before it was detected included (the
// channelizer's history), as a recording of its own: the 10 kHz around it,
// 12000 complex samples a second, cf32_le (96 kB a second), at most
// kMaxNarrow at a time per receiver. What is known only later (how long it
// lasts, how strong it gets, whether a decoder reads it, what the
// measurements and the model make of it) is judged when it ends, 3 s after
// its end as it may come back: the recording is kept, or deleted.
//
// The whole band: the receiver's whole IQ (ci16_le, as SDRconnect sends
// it), one recording at a time and never during a manual one, started once
// an emission has been on the air for the minimum time and fits so far, with
// the seconds before it from a buffer of the IQ; judged the same way when
// it ends.
//
// A narrow emission starting on a line of interference near the receiver
// that the interference model knows (measured there before, on a comb of
// them: Pipeline::knownInterference) is not recorded.
//
// Kept recordings go to the folder given (the recordings folder's "auto"),
// named <UTC>_<what>_<kHz>kHz.sigmf-*; while running they are partial_*,
// which a crash may leave and the next start deletes. Limits: so many an
// hour, so many megabytes (then stop, or delete the oldest automatic
// recordings), and the same frequency not again for so many minutes.
//
// Everything but AutoRecordShared runs in the receiver's thread.
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "hfc/features.hpp"
#include "hfc/pipeline.hpp"
#include "hfc/sigmf.hpp"

namespace hfc {

struct AutoRecordRules {
  bool on = false;
  // What is recorded (any of these): what no decoder read (but not a plain
  // carrier, nor an FT8/FT4/WSPR sub-band's traffic); what a decoder, the
  // measurements or the model call one of `match` ("ALE", "PSK", "STANAG
  // 4285": a word of the name, any case); everything.
  bool unknown = true;
  std::vector<std::string> match;
  bool everything = false;
  // Only: inside one of these (none: anywhere), at least this strong (peak
  // SNR), this long on the air, this wide (0: no limit).
  std::vector<std::pair<double, double>> rangesHz;
  double minSnrDb = 10;
  double minSeconds = 5;
  double minBandwidthHz = 0, maxBandwidthHz = 0;
  // How: until the emission ends, at most this long; the emission alone or
  // the whole band.
  double maxSeconds = 120;
  bool wholeBand = false;
  // Limits.
  int perHour = 20;
  double maxMegabytes = 2000;
  bool deleteOldest = false;  // when full, make room (else stop)
  double againMinutes = 10;   // the same frequency not again for this long
};

// "ALE, STANAG 4285; PSK" -> the words (at most 32, each at most 40
// characters); false if not acceptable.
bool parseAutoRecordWords(const std::string& text, std::vector<std::string>* words);
// "7000-7300, 14070-14100" (kHz) -> ranges in Hz (at most 32); false if
// malformed.
bool parseAutoRecordRanges(const std::string& text, std::vector<std::pair<double, double>>* rangesHz);

// What the receivers' automatic recordings share: the rules and folder, the
// limits, and the account the UI shows. Thread-safe.
class AutoRecordShared {
 public:
  // New rules or folder: the receivers finish and judge what they record,
  // then go on under these. Leftover partial_* files are deleted and the
  // folder's automatic recordings counted (for the limit in megabytes).
  void configure(const AutoRecordRules& rules, const std::string& folder);
  AutoRecordRules rules(uint64_t* generation) const;
  std::string folder() const;
  // May another recording start (at signal time `utc`)? If not, why:
  // "per_hour" or "full". Those running do not count: only those kept.
  bool mayStart(double utc, std::string* why) const;
  // The same, for one that would be kept: counted in the hour's number if
  // so (unadmit() takes it back if it could not be kept after all).
  bool admit(double utc, std::string* why);
  void unadmit(double utc);
  void began();
  // A recording ended: kept (as `base`.sigmf-data and -meta, `bytes` in
  // all) or deleted.
  void ended(bool kept, const std::string& base, uint64_t bytes, double utc, double hz, double widthHz,
             double seconds, const std::string& what);
  void failed(const std::string& why);
  // Was something kept within widthHz/2 of `hz` in the last againMinutes?
  bool recentlyRecorded(double hz, double widthHz, double utc) const;
  // {"on","folder","kept_hour","per_hour","used_mb","max_mb","full","kept",
  //  "dropped","running","last":{"file","what","hz","seconds"},"error"}
  std::string json() const;

 private:
  struct File {
    std::string base;
    uint64_t bytes = 0;
  };
  bool fullLocked() const;
  bool roomLocked(double utc, std::string* why) const;
  mutable std::mutex mu_;
  AutoRecordRules rules_;
  std::string folder_, cleaned_;  // cleaned_: the folder whose leftovers were deleted
  uint64_t generation_ = 0;
  mutable double seen_ = 0;  // the newest signal time heard of
  std::deque<File> files_;  // kept, oldest first
  uint64_t usedBytes_ = 0;
  // While configure() reads the folder: what was kept and deleted meanwhile.
  int reading_ = 0;
  std::vector<File> keptMeanwhile_;
  std::vector<std::string> goneMeanwhile_;
  std::deque<double> keptAt_;  // signal times of those kept (the last hour's count)
  struct Recent {
    double hz, widthHz, utc;
  };
  std::deque<Recent> recent_;
  int running_ = 0;
  uint64_t kept_ = 0, dropped_ = 0;
  std::string lastFile_, lastWhat_, error_;
  double lastHz_ = 0, lastSeconds_ = 0;
};

class AutoRecorder {
 public:
  static constexpr int kMaxNarrow = 6;          // recordings of single emissions at once
  static constexpr double kTailSeconds = 3.0;   // recorded after the end (it may come back)
  static constexpr double kNarrowWidthHz = 10000.0;
  static constexpr double kReplaySeconds = 0.75; // the decoders' history (DecoderHost)
  static constexpr double kPreRollSeconds = 2.0; // whole band: before the emission's start

  // `changed`: something the UI shows changed (a recording began or ended).
  AutoRecorder(int rx, AutoRecordShared& shared, std::function<void()> changed);
  ~AutoRecorder();
  AutoRecorder(const AutoRecorder&) = delete;
  AutoRecorder& operator=(const AutoRecorder&) = delete;

  // The pipeline's events (from inside process(), poll(), flush()).
  void emission(Pipeline& p, Pipeline::EmissionEvent k, const Emission& e, const std::string& label);
  void features(uint64_t id, const EmissionFeatures& f);
  // A decode, of an emission (0: none) at `freqHz`: also counted for a
  // recording running at that frequency, whatever emission it names (a Morse
  // decoder reads a station across its pauses, and gives what it holds after
  // the emission it read has ended).
  void decoded(uint64_t emissionId, const std::string& decoder, double freqHz);
  // After every block of IQ, once the pipeline has processed it: the whole
  // band's recording and buffer; new rules taken; finished recordings put
  // away. `manual`: a manual recording is running (no whole band then).
  void block(Pipeline& p, const int16_t* iq, std::size_t pairs, double rate, double centreHz, double utc,
             bool manual, const std::string& hardware);
  // Everything running ends now and is judged (the end of the input, the
  // receiver stopping). `p` may be null.
  void finishAll(Pipeline* p);
  // [{"hz","seconds","what"}] of the recordings running (any thread).
  std::string runningJson() const;
  int running() const;

 private:
  struct Part;
  struct Rec;
  struct Watch;
  struct Block;
  void loadRules(Pipeline* p);
  bool inRange(double hz) const;
  bool subBandWanted() const;
  bool nearRunning(double hz) const;
  Rec* recFor(uint64_t id);
  void merge(Rec& r, uint64_t id, const Watch& w);
  void tryNarrow(Pipeline& p, uint64_t id);
  void tryBand(Pipeline& p, double rate);
  void writeBand(Rec& r, const Block& b);
  void onTap(uint64_t serial, const cfloat* s, std::size_t n, double utc);
  void finish(Rec& r, const char* why);
  bool judge(const Rec& r, std::string* what) const;
  std::string matched(const std::set<std::string>& names) const;
  void sweep(Pipeline* p);
  void updateInfo();
  void publish();
  std::string partialBase(double hz, double utc);

  int rx_;
  AutoRecordShared& shared_;
  std::function<void()> changed_;
  AutoRecordRules rules_;
  uint64_t generation_ = ~0ull;
  std::string folder_, hardware_;
  uint64_t serial_ = 0;
  std::map<uint64_t, std::unique_ptr<Watch>> watch_;  // emissions on the air
  std::vector<std::unique_ptr<Rec>> recs_;
  std::set<uint64_t> doneIds_;  // emissions recorded to the maximum: not again
  double now_ = 0;              // signal time of the newest IQ
  double lastRetry_ = -1e300;
  // Whole band: the last seconds of IQ.
  struct Block {
    std::vector<int16_t> iq;
    double rate = 0, centreHz = 0, utc = 0;
  };
  std::deque<Block> ring_;
  std::size_t ringBytes_ = 0;
  mutable std::mutex infoMu_;
  std::string runningJson_ = "[]";
  int runningCount_ = 0;
};

}  // namespace hfc
