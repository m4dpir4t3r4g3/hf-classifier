// Measured features of one emission, from its audio (USB, the emission
// centred at a known audio frequency): the first layer of classifying what
// no decoder recognises (docs/PLAN.md, milestone 4).
//
//   tones          distinct spectral lines in the emission's band (FSK: one
//                  per frequency used; a PSK or OFDM signal has none or a
//                  few; a carrier one)
//   tone spacing   the median gap between adjacent lines; 2-FSK: the shift
//   symbol rate    the strongest periodicity of the signal's transitions:
//                  a line at the symbol rate in the spectrum of the
//                  discriminator's changes (FSK, PSK) or of the envelope
//                  (PSK, ASK); its strength above the spectrum around it
//   envelope       variation of the amplitude (standard deviation / mean):
//                  FSK and MFSK are near 0, PSK31's reversals and OFDM are
//                  0.4 and more, Morse keying is bimodal; and the same
//                  within 200 ms windows, which slow fading hardly changes
//   tone share     with three or more evenly spaced tones: the share of
//                  their power in the strongest, in frames one spacing long
//                  (MFSK: one tone at a time, 0.7 to 1; a multi-carrier
//                  modem's N tones at once, about H(N) / N)
//   frame          the period at which the signal repeats itself, from the
//                  autocorrelation of its complex baseband at lags of 10 to
//                  650 ms: a modem's frame (a known sequence sent in every
//                  frame: STANAG 4285's 80-symbol preamble every 256
//                  symbols, 106.67 ms) or any other repeated pattern. Its
//                  strength |R(T)| / R(0) is about the fraction of the
//                  signal that repeats (0.31 for STANAG 4285), less with
//                  noise; random data gives about 1 / sqrt(bandwidth x
//                  duration). Taken only when it stands out from the lags
//                  around it and repeats at twice the period: a carrier, the
//                  beat of two FSK tones and a modem's symbols, which also
//                  correlate at many lags, give no frame
//   band           the occupied band as ITU-R SM.443 measures it, on the
//                  averaged spectrum less the noise: the 99 % band and the
//                  -26 dB band, "estimated" when the peak stands less than
//                  30 dB above the noise. A wide emission whose band the
//                  detector gave clearly narrower is measured over this one.
//                  Strong narrow lines on top of a wide signal (a carrier,
//                  an interference comb) are taken out before measuring it
//   FSK pair       a narrow emission that is one tone of an FSK signal (a
//                  weak one's tones can come out of the detector apart): the
//                  other tone, found in the audio around it keyed the other
//                  way, and the pair measured instead
//   modulation     a cautious summary of the above: "FSK", "MFSK",
//                  "multi-carrier", "PSK", "OOK", "carrier", or "" when the
//                  measurements do not agree with one of these; "sweep" for
//                  a radar (the WideSignalFinder's, not measured here: its
//                  period is frameMs)
//
// Measured on up to `maxSeconds` of audio after the emission started. These
// are measurements, not identifications: a 2-FSK signal of 850 Hz shift and
// 75 Bd is consistent with several catalogued modes.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace hfc {

// A catalogued mode the features are consistent with (Catalogue::match).
struct ConsistentMode {
  std::string mode, provenance;
  bool partial = false;  // a parameter the catalogue lists was not measured
  bool frame = false;    // the measured frame period agreed with the catalogue's
  bool listed = false;   // a frequency list names this mode here (FrequencyList)
  bool burst = false;    // the measured ARQ burst period agreed
  double probability = -1;  // Catalogue::score (-1: not scored)
};

// A frequency list's entry at or near the emission (FrequencyList::lookup).
struct ListedHere {
  double hz = 0;
  std::string label, mode, source;
};

constexpr std::size_t kFeatureVector = 86;

struct EmissionFeatures {
  bool valid = false;           // enough audio was measured
  double seconds = 0;           // audio measured
  int tones = 0;
  std::vector<double> toneHz;   // offsets of the lines from the emission's centre
  double toneSpacingHz = 0;     // median adjacent spacing (0: fewer than two tones)
  double symbolRate = 0;        // Bd, 0: no clear line
  double symbolRateDb = 0;      // the line's strength above its surroundings
  double envelopeCv = 0;        // standard deviation / mean of the amplitude
  double envelopeCvShort = 0;   // the same within 200 ms windows (median), while on
  double toneShare = 0;         // evenly spaced tones: the strongest's share of their power (0: not measured)
  double offFraction = 0;       // fraction of the time with the amplitude below 20 % of its median when on (keying)
  int gaps = 0;                 // keying: stretches of 15 ms or more below a fifth of the level around them
  double onSeconds = 0;         // ... over this long with the signal there
  double frameMs = 0;           // repetition period (ms), 0: none found
  double band99Hz = 0;          // ITU-R SM.443: the band holding 99 % of the power (0: not measured)
  double band26Hz = 0;          // ... and the -26 dB band (0: the peak too weak to show it)
  double bandOffsetHz = 0;      // the 99 % band's middle from the emission's centre
  double bandPeakDb = 0;        // the averaged spectrum's peak above the noise
  bool bandEstimated = false;   // below 30 dB: not to SM.443's accuracy
  double analysedHz = 0;        // the band the measurements above were made on
  int notches = 0;              // strong narrow lines taken out of a wide signal's band first
  double partnerHz = 0;         // one tone of an FSK pair: the other tone, from this emission's centre (0: not so)
  double frameStrength = 0;     // |R(T)| / R(0) at that period
  // ARQ: the period at which bursts start (ms; 0: none regular), and each
  // burst's length (ms). An ARQ link sends a block and waits for its
  // acknowledgement: SITOR-A every 450 ms, PACTOR every 1.25 s.
  double burstMs = 0;
  double burstOnMs = 0;
  std::string modulation;
  // A voice's: how it is received ("USB", "LSB" or "AM"), its designator
  // ("J3E", "R3E", "H3E", "A3E"), the dial (RF), the carrier's level against
  // the voice's peaks (-99: none), the pitch; and whether the mode is the one
  // the user set for the frequency.
  std::string voiceMode, designator;
  double dialHz = 0, carrierDb = -99, pitchHz = 0;  // (the dial also of a 2G ALE call, upper sideband)
  bool modeChosen = false;
  // A fixed-length description of the signal for the learned family model
  // (FamilyModel): kFeatureVector numbers, see features.cpp. Not in json().
  std::vector<float> vector;
  // The learned model's opinion (FamilyModel; filled in by the decoder
  // host): the family it finds most probable, that probability, whether it
  // is sure enough to name it, and the model's version. A prediction,
  // unlike everything above, which is measured.
  std::string predicted;
  double predictedConfidence = 0;
  bool predictedSure = false;
  std::string modelVersion;
  // Catalogued modes consistent with these measurements, best first
  // (filled in by the decoder host from Catalogue::builtin()).
  std::vector<ConsistentMode> consistent;
  // That it is none of the catalogue's modes (Catalogue::score; -1: not
  // scored).
  double unknownProbability = -1;
  // What frequency lists give at or near this emission's frequency (filled
  // in by the decoder host). Evidence, not an identification.
  std::vector<ListedHere> listed;
  // "2-FSK, shift 170 Hz, 45.5 Bd", "PSK, 2400 Bd, frame 106.7 ms": for
  // logs and exports.
  std::string summary() const;
  // {"modulation":"FSK","tones":2,"spacing_hz":170,"symbol_rate":45.45,...}
  std::string json() const;
};

class FeatureMeter {
 public:
  // `rate`: the audio's sample rate; `audioCentre`: where the emission's
  // centre lies in the audio; `channelHz`: the width of the channel the
  // audio came through, centred there (0: not limited), beyond whose
  // passband the spectrum is its filter's skirts, not noise.
  FeatureMeter(double rate, double audioCentre, double maxSeconds = 8.0, double channelHz = 0);
  void add(const float* audio, std::size_t n);  // stores until maxSeconds
  double seconds() const;
  bool full() const;
  // The audio stored so far (from the start of the emission's session).
  const std::vector<float>& audio() const { return audio_; }
  // Measures the stored audio; `bandwidthHz`: the emission's occupied band.
  EmissionFeatures measure(double bandwidthHz) const;

 private:
  double rate_, centre_;
  std::size_t max_;
  std::vector<float> audio_;
  double channel_ = 0;
};

}  // namespace hfc
