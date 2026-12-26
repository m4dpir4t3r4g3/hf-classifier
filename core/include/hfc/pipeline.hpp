// IQ in, emissions and decodes out: the Channelizer, Detector and
// DecoderHost wired together, with the bookkeeping between them (sample
// numbering to UTC, retunes, a new sample rate) and a reduced waterfall for
// displays.
//
//   IQ blocks (index, UTC) -> Channelizer -> spectra -> Detector -> emissions
//                                        |             ^
//                                        |-> blocks -> WideSignalFinder
//                                        `-> channels -> DecoderHost -> decodes
//
// Single-threaded except for FT8/FT4 decoding (DecoderHost); every callback
// comes from process(), poll() or flush().
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "hfc/ale_finder.hpp"
#include "hfc/channelizer.hpp"
#include "hfc/decoder_host.hpp"
#include "hfc/detector.hpp"
#include "hfc/voice_finder.hpp"
#include "hfc/wide_signal.hpp"

namespace hfc {

struct WaterfallRow {
  double utc = 0;
  double lowHz = 0, highHz = 0;  // RF of the first bin's lower edge and the last bin's upper edge
  std::vector<float> db;         // power in dB, ascending frequency, max over the bins merged
  std::vector<float> floorDb;    // the detector's noise floor, same bins
};

class Pipeline {
 public:
  struct Config {
    Detector::Config detector;
    DecoderHost::Config decoders;
    std::size_t waterfallBins = 1024;
    bool wideSignals = true;  // radars, DRM and wideband modems found and followed whole
    bool voices = true;       // voices found by their dial, and followed whole
    bool ale = true;          // 2G ALE calls found by their eight tones, and followed whole
  };
  enum class EmissionEvent { Started, Updated, Ended };
  using EmissionFn = std::function<void(EmissionEvent, const Emission&)>;
  using DecodeFn = std::function<void(const DecodeEvent&)>;
  using WaterfallFn = std::function<void(const WaterfallRow&)>;
  // Every frame at the detector's resolution: power and noise floor in dB,
  // ascending from `lowHz` (the first bin's middle), `binHz` apart.
  using FineFn = std::function<void(const std::vector<float>& db, const std::vector<float>& floorDb, double lowHz, double binHz, double utc)>;
  using FeaturesFn = DecoderHost::FeaturesFn;

  explicit Pipeline(const Config& config);
  Pipeline();
  ~Pipeline();

  void setEmissionCallback(EmissionFn fn) { emissionFn_ = std::move(fn); }
  void setDecodeCallback(DecodeFn fn) { decodeFn_ = std::move(fn); }
  void setWaterfallCallback(WaterfallFn fn) { waterfallFn_ = std::move(fn); }
  void setFineCallback(FineFn fn) { fineFn_ = std::move(fn); }
  // An emission's measured features (DecoderHost), once per emission.
  void setFeaturesCallback(FeaturesFn fn) { featuresFn_ = std::move(fn); }

  // Sample rate and centre frequency of the IQ that follows. A new rate
  // rebuilds everything (ending all emissions); a new centre ends all
  // emissions and re-plans the FT8/FT4 sub-bands. Emission ids are unique
  // over the pipeline's life. False for a rate outside 12 kS/s .. 100 MS/s:
  // the IQ is then ignored until the next configure().
  // The decoders' policy (DecoderHost::setPolicy) and leaving an emission
  // (DecoderHost::ignore), from the thread that calls process().
  void setDecoderPolicy(const DecoderHost::Config& policy);
  void ignore(uint64_t emissionId);
  // Where the processing time went since the start: the decoder host's
  // account, plus "spectrum and detector" (the FFT, the detector and
  // cutting out channels), and the seconds of IQ processed.
  DecoderHost::Usage usage(double* iqSeconds = nullptr) const;
  // Replaces the known frequencies (Config::decoders.frequencies), from the
  // thread that calls process(). Emissions already running keep what they had.
  void setFrequencies(std::shared_ptr<const FrequencyList> list);
  bool configure(double sampleRate, double centreHz, double utc);
  // `pairs` interleaved int16 I/Q pairs whose first sample was received at
  // `utc` (IqClock). Gaps need nothing special: UTC simply jumps.
  void process(const int16_t* iq, std::size_t pairs, double utc);
  void process(const cfloat* iq, std::size_t pairs, double utc);
  // Delivers FT8/FT4 results; call regularly (e.g. after each block).
  void poll();
  // End of input: ends all emissions, flushes the decoders.
  void flush();

  double sampleRate() const { return rate_; }
  double centre() const { return centre_; }
  const std::vector<Emission>& active() const;
  // The decoder that identified an emission ("" if none yet).
  std::string label(uint64_t emissionId) const;
  const Channelizer* channelizer() const { return ch_.get(); }

  // A channel of its own (an automatic recording of one emission): complex
  // baseband at channelRate() around `rfHz`, passing +-bandwidthHz/2 (at
  // most about 10 kHz), replayed first from up to `replaySeconds` before
  // now (as far as the decoders' history goes). `fn` gets the samples and
  // the UTC time of the first; once with n = 0 when the tap has ended by
  // itself (a new sample rate or centre frequency, the end of the input).
  // From the thread that calls process(), also from the emission callback;
  // never removeTap() from inside `fn`. 0 when there is nothing to tap.
  using TapFn = std::function<void(const cfloat* samples, std::size_t n, double utc)>;
  int addTap(double rfHz, double bandwidthHz, double replaySeconds, TapFn fn);
  void removeTap(int id);
  double channelRate() const { return ch_ ? ch_->channelRate() : 0.0; }
  // Inside one of the FT8/FT4/WSPR sub-bands being decoded?
  bool inDigitalSubBand(double hz) const;
  // Does an emission starting at `hz`, `bwHz` wide, start on a known line
  // of interference near the receiver (DecoderHost::knownInterference)?
  bool knownInterference(double hz, double bwHz, double utc) const;

 private:
  void build();
  void endTaps();
  void planNoGroup();
  double utcOf(uint64_t sample) const;
  void anchor(double utc);

  Config cfg_;
  double rate_ = 0, centre_ = 0;
  uint64_t nextId_ = 1;
  std::unique_ptr<Channelizer> ch_;
  std::unique_ptr<Detector> det_;
  // What the finders know is on the air, to the detector; and where no voice
  // is to be looked for, to the voice finder.
  void tellDetector();
  void tellVoiceFinder();
  std::unique_ptr<VoiceFinder> voice_;
  std::unique_ptr<AleFinder> ale_;
  bool aleNews_ = false;        // it has looked since the detector was told
  std::vector<float> floorDb_;  // the detector's, of its latest frame
  double readAt_ = 0;           // when the host was last asked what it is reading
  std::unique_ptr<WideSignalFinder> wide_;
  std::unique_ptr<DecoderHost> host_;
  double processSeconds_ = 0, iqSeconds_ = 0;
  struct Anchor {
    uint64_t sample;
    double utc;
  };
  std::deque<Anchor> anchors_;
  std::map<uint64_t, std::string> labels_;
  std::set<uint64_t> live_;  // emissions started and not ended
  std::map<int, TapFn> taps_;  // channel id -> its receiver
  EmissionFn emissionFn_;
  DecodeFn decodeFn_;
  WaterfallFn waterfallFn_;
  FineFn fineFn_;
  FeaturesFn featuresFn_;
  static const std::vector<Emission> kNone;
};

}  // namespace hfc
