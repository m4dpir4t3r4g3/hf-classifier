// Second generation ALE (MIL-STD-188-141A) by its spectrum: eight tones 250 Hz
// apart, 750 to 2500 Hz above the dial, one at a time, 8 ms each. Averaged over
// two seconds that is eight equal teeth with a gap half way between any two,
// whatever is sent.
//
// A weak call used to come out as eight emissions, a tone each, begun at
// different moments, and no decoder got it whole: on the user's recordings of
// December 2026 five of 27 calls, which the decoder reads once given the
// channel. Where a call is found the detector has it as one emission
// (WideSignal::Kind::Ale), and its session is centred on its eight tones.
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace hfc {

struct AleCall {
  uint64_t id = 0;
  double dialHz = 0;  // RF, upper sideband: its tones are 750 to 2500 Hz above
  double sinceUtc = 0, lastUtc = 0;
  double contrastDb = 0;  // its teeth over its gaps, of late
};

class AleFinder {
 public:
  // One frame of the detector's: power and noise floor in dB, ascending from
  // `lowHz` (the middle of the first bin), `binHz` apart. Another band forgets
  // everything. True when the calls were looked at again.
  bool frame(const std::vector<float>& db, const std::vector<float>& floorDb, double lowHz, double binHz, double utc);
  // Another band: what it knows is of the last one. (The numbers go on.)
  void forget();
  // The calls on the air.
  const std::vector<AleCall>& calls() const { return told_; }

 private:
  struct Track {
    AleCall call;
    int good = 0, bad = 0;  // looks in a row with it, without it
    int needs = 0;          // ... until it is one
    bool told = false;
    double low = 0, high = 0;  // its dial, look by look: from where to where
  };
  void look(double utc);
  void remember(double dialHz, double utc);
  double lowHz_ = 0, binHz_ = 0;
  std::vector<std::vector<float>> ring_;  // the last frames: power over the floor
  std::vector<double> utc_;
  std::size_t at_ = 0;
  int since_ = 0;
  std::vector<float> level_;
  std::vector<Track> tracks_;
  std::vector<AleCall> told_;
  std::vector<std::pair<double, double>> known_;  // dials of calls, and when they were last heard
  uint64_t next_ = 1;
};

}  // namespace hfc
