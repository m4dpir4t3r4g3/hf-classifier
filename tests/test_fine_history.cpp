// The close view's rows: against the noise floor, the asked part of the band
// only, and only what is new.
#include <cstring>
#include <string>
#include <vector>

#include "hfc/fine_history.hpp"
#include "test_framework.hpp"

using namespace hfc;

namespace {

struct Rows {
  int bins = 0, rows = 0;
  double lowHz = 0, binHz = 0;
  std::vector<double> utc;
  std::vector<std::vector<uint8_t>> v;
};

Rows read(const std::string& s) {
  Rows r;
  CHECK(s.size() >= 24 && s.compare(0, 4, "ZM01") == 0);
  auto u8 = [&](std::size_t i) { return static_cast<uint8_t>(s[i]); };
  auto f64 = [&](std::size_t i) {
    double d;
    std::memcpy(&d, s.data() + i, 8);
    return d;
  };
  r.bins = u8(4) | u8(5) << 8;
  r.rows = u8(6) | u8(7) << 8;
  r.lowHz = f64(8), r.binHz = f64(16);
  CHECK(s.size() == 24 + static_cast<std::size_t>(r.rows) * (8 + static_cast<std::size_t>(r.bins)));
  for (int i = 0; i < r.rows; ++i) {
    const std::size_t at = 24 + static_cast<std::size_t>(i) * (8 + static_cast<std::size_t>(r.bins));
    r.utc.push_back(f64(at));
    r.v.emplace_back(s.begin() + static_cast<std::ptrdiff_t>(at + 8), s.begin() + static_cast<std::ptrdiff_t>(at + 8 + static_cast<std::size_t>(r.bins)));
  }
  return r;
}

}  // namespace

TEST(fine_history_gives_the_asked_band) {
  FineHistory h(10.0);
  std::vector<float> db(1000, -100.0f), floor(1000, -110.0f);
  db[500] = -80.0f;
  // Bins 10 Hz apart from 5 000 000 Hz; a frame every 50 ms for 20 s.
  for (int i = 0; i < 400; ++i) h.add(db, floor, 5000000.0, 10.0, 1000.0 + 0.05 * i);
  const Rows r = read(h.rows(5004900, 5005100, 0));
  CHECK(r.binHz == 10.0 && r.lowHz <= 5004900 && r.lowHz > 5004880 && r.bins >= 20 && r.bins <= 22);
  // (10 s of rows every 0.05 s.)
  CHECK(r.rows >= 199 && r.rows <= 202);
  for (int b = 0; b < r.bins && r.rows; ++b) {
    const double middle = r.lowHz + (b + 0.5) * r.binHz;
    CHECK(r.v[0][static_cast<std::size_t>(b)] == (middle == 5005000.0 ? 40 + 4 * 30 : 40 + 4 * 10));
  }
  // What came after the last row asked for; nothing new.
  CHECK(read(h.rows(5004900, 5005100, r.utc.at(r.utc.size() - 4))).rows == 3);
  CHECK(read(h.rows(5004900, 5005100, r.utc.back())).rows == 0);
  // Outside the band: nothing; another band forgets this one.
  CHECK(read(h.rows(6000000, 6001000, 0)).bins == 0);
  h.add(db, floor, 6000000.0, 10.0, 1021.0);
  CHECK(read(h.rows(5004900, 5005100, 0)).rows == 0);
}

// A wide band at most so many bytes.
TEST(fine_history_stays_small) {
  FineHistory h(1000.0, 10000);
  std::vector<float> db(1000, -100.0f), floor(1000, -110.0f);
  for (int i = 0; i < 400; ++i) h.add(db, floor, 5000000.0, 10.0, 1000.0 + 0.05 * i);
  CHECK(read(h.rows(5000000, 5010000, 0)).rows == 10);
}
