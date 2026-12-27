// Voices in the wideband spectrum: where each one's receiver dial belongs,
// and which sideband it is.
//
// A voiced sound is a row of harmonics, every one a multiple of the pitch.
// Sent by single sideband they lie at
//
//     dial + n * pitch   (upper sideband)      dial - n * pitch   (lower)
//
// where "dial" is the suppressed carrier, the frequency a receiver must be
// set to. In one moment the row fits many dials (one pitch further on it
// fits again); but the pitch moves with every word, and the row then opens
// and closes like a fan. Its pivot, the one frequency that fits all the time,
// is the dial. The side the row lies on is the sideband, and a station with
// the same pivot for both sides has both (AM). Nothing else on the air does
// that: a modem, Morse, a telegraph's tones and noise have no pivot, a hum or
// a comb of interference fits with one pitch that never changes.
//
//   spectra of 65 ms (the Channelizer's) -> each bin over the noise, as a
//        logarithm, less its own mean of late (so steady lines count nothing)
//     -> for every dial and some fifty pitches from 80 to 340 Hz: how much
//        the bins at the harmonics (250 to 2750 Hz of audio) stand above
//        those halfway between them; the best pitch's
//     -> less the same for the dials beside it: a hit where it stands 1.5 out
//     -> hits counted over `windowSeconds`, with how much their pitch varied
//     -> a dial whose hits add up, with a pitch that moves: a station. What
//        else the same sounds fit (dials a pitch to the side, or at the
//        other edge of the band, as the other sideband) is dropped
//
// Measured on the user's recordings: on the amateur bands, where the
// sideband is known (lower below 10 MHz, upper above), see docs/RESEARCH.md,
// section 3.10. The dials come out within 10 Hz of round kilohertz.
//
// Then the carrier itself: whether a line stands on the dial, and how strong
// it is against the voice's peaks: none (J3E), 12 to 30 dB less (R3E, the
// reduced carrier), near them (H3E, the full carrier), or with both sidebands
// (A3E).
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace hfc {

struct VoiceStation {
  enum class Side { Upper, Lower, Both };
  uint64_t id = 0;        // the finder's own numbering
  Side side = Side::Upper;
  double dialHz = 0;      // RF: the carrier, suppressed or not
  double loHz = 0, hiHz = 0;  // RF: its band
  double pitchHz = 0;     // its usual pitch
  double carrierDb = -99; // the carrier's power against the voice's peaks (-99: none seen)
  double sinceUtc = 0;    // heard since about then...
  double lastUtc = 0;     // ... and last
  int hits = 0;           // voiced moments that fitted, in all
  // How like a voice, for tools and tests: how much its pitch moves (the
  // logarithm's standard deviation), the share of its usual pitch, the share
  // of the two dials most hit of all about it, and how much stronger its low
  // sounds are than its high ones (a logarithm).
  double spread = 0, steady = 0, lone = 0, tilt = 0;
  // "J3E", "R3E", "H3E" or "A3E".
  const char* designator() const;
  // "USB", "LSB" or "AM".
  const char* mode() const;
};

class VoiceFinder {
 public:
  struct Config {
    double windowSeconds = 8.0;  // hits are counted over this
    int minHits = 10;            // ... at least these for a station
    double holdSeconds = 20.0;   // a station silent for this long is gone
    double minPitchHz = 80.0, maxPitchHz = 340.0;
    // Bins worked on (a wider band would cost too much at every moment:
    // of those only the ones where something is heard, the strongest first).
    std::size_t maxBins = 70000;
  };

  // `bins` and `hopSeconds` of the spectra given (Channelizer::SpectrumFn).
  VoiceFinder(double sampleRate, std::size_t bins, double hopSeconds);
  VoiceFinder(double sampleRate, std::size_t bins, double hopSeconds, const Config& config);
  ~VoiceFinder();
  VoiceFinder(const VoiceFinder&) = delete;
  VoiceFinder& operator=(const VoiceFinder&) = delete;

  // RF centre of the band; a change forgets every station.
  void setCentre(double hz);
  // RF ranges where no voice is to be looked for: the modems and radars known.
  void setTaken(std::vector<std::pair<double, double>> ranges);
  // ... and what a decoder knows to be something else (a radiofax, an SSTV
  // picture, Akula's bursts): a station found in one is dropped.
  void setNotVoice(std::vector<std::pair<double, double>> ranges);
  // Sidebands the user set: a voice whose band's middle is in such a range
  // is looked for on that side.
  struct Chosen {
    double loHz = 0, hiHz = 0;  // RF
    VoiceStation::Side side = VoiceStation::Side::Upper;
  };
  void setChosen(std::vector<Chosen> sides);

  // One spectrum in ascending frequency, the noise floor per bin (dB, the
  // Detector's), and the time of its middle. True when the stations were
  // looked at again (once a second): stations() may have changed.
  bool addSpectrum(const float* power, const std::vector<float>& floorDb, double utc);

  // The stations on the air now (heard within holdSeconds).
  const std::vector<VoiceStation>& stations() const;
  // What is known of every dial looked at now, a line each (for tools).
  std::string report() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace hfc
