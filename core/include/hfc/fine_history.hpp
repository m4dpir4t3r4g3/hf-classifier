// The latest half minute of the spectrum at the detector's own resolution
// (15 Hz a bin), for the window's close view of a few kilohertz: the
// waterfall shows 1024 points of the whole band, 122 Hz each at 125 kS/s,
// and a Morse station on top of a modem, or a voice's dial, cannot be
// pointed at there.
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace hfc {

class FineHistory {
 public:
  // At most so long, and so many bytes (a band of several megahertz: fewer
  // seconds).
  explicit FineHistory(double seconds = 32.0, std::size_t maxBytes = std::size_t(40) << 20) : seconds_(seconds), maxBytes_(maxBytes) {}

  // One frame (of the detector's, 0.13 s): power and noise floor in dB,
  // ascending from `lowHz` (the middle of the first bin), `binHz` apart.
  // Another band forgets the rest.
  void add(const std::vector<float>& db, const std::vector<float>& floorDb, double lowHz, double binHz, double utc);

  // The rows later than `sinceUtc` between `loHz` and `hiHz` (4096 bins at
  // most), oldest first: "ZM01", bins and rows (16 bits each), the lower edge
  // of the first bin and the bins' width (doubles), then for each row its UTC
  // (a double) and a byte for every bin, 40 + 4 * dB over the noise floor.
  // Little-endian throughout.
  std::string rows(double loHz, double hiHz, double sinceUtc) const;

 private:
  struct Row {
    double utc;
    std::vector<uint8_t> v;
  };
  mutable std::mutex mu_;
  double seconds_;
  std::size_t maxBytes_;
  double lowHz_ = 0, binHz_ = 0;
  std::size_t bins_ = 0;
  std::deque<Row> rows_;
};

}  // namespace hfc
