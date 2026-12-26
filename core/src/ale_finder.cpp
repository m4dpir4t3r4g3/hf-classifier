#include "hfc/ale_finder.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace hfc {

namespace {

constexpr std::size_t kFrames = 16;      // looked at together: 2 s
constexpr int kEvery = 4;                // ... every half second (kWide bins and more: every second)
constexpr std::size_t kWide = 40000;
constexpr double kStepHz = 250.0, kFirstHz = 750.0;
constexpr double kFindDb = 1.3, kKeepDb = 0.7;  // the second weakest tooth over the second strongest gap
constexpr double kOverDb = 0.8;                 // ... and over the noise floor
constexpr int kGood = 4, kBad = 3;              // looks in a row: it is one, it has gone
constexpr int kGoodAgain = 2;                   // ... on the dial of one before: an answer may take three seconds
constexpr double kRememberSeconds = 900.0;
constexpr double kSameHz = 45.0;
constexpr double kStillHz = 18.0;               // its dial stands still, from look to look
constexpr double kOnDb = 0.5;                   // a tooth beyond the eight: so much of their contrast
constexpr double kShoulderHz = 45.0, kShoulder = 0.35;  // how far from its middle, and what is left there of a tooth

}  // namespace

bool AleFinder::frame(const std::vector<float>& db, const std::vector<float>& floorDb, double lowHz, double binHz, double utc) {
  if (db.empty() || db.size() != floorDb.size() || binHz > 45.0) return false;
  if (ring_.empty() || ring_[0].size() != db.size() || lowHz != lowHz_ || binHz != binHz_ || (!utc_.empty() && utc < utc_.back())) {
    forget();
    ring_.assign(1, std::vector<float>(db.size()));
    lowHz_ = lowHz, binHz_ = binHz;
  }
  if (ring_.size() <= at_) ring_.resize(at_ + 1, std::vector<float>(db.size()));
  std::vector<float>& r = ring_[at_];
  for (std::size_t i = 0; i < db.size(); ++i) r[i] = std::exp2(std::min(12.0f, 0.33219281f * (db[i] - floorDb[i])));
  at_ = (at_ + 1) % kFrames;
  utc_.assign(1, utc);
  if (++since_ < kEvery * (db.size() >= kWide ? 2 : 1) || ring_.size() < kFrames) return false;
  since_ = 0;
  look(utc);
  return true;
}

void AleFinder::forget() {
  ring_.clear();
  utc_.clear();
  at_ = 0, since_ = 0;
  tracks_.clear();
  told_.clear();
  known_.clear();
}

void AleFinder::remember(double dialHz, double utc) {
  known_.erase(std::remove_if(known_.begin(), known_.end(), [&](const auto& k) { return std::fabs(k.first - dialHz) < kSameHz || utc - k.second > kRememberSeconds; }), known_.end());
  known_.emplace_back(dialHz, utc);
}

void AleFinder::look(double utc) {
  const std::size_t n = ring_[0].size();
  // Each bin's median of the 2 s (a click, a moment of something else does not
  // count), over 75 Hz: a tone is 125 Hz wide.
  std::vector<float> median(n);
  std::array<float, kFrames> v;
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t k = 0; k < kFrames; ++k) v[k] = ring_[k][i];
    std::nth_element(v.begin(), v.begin() + kFrames / 2, v.end());
    median[i] = v[kFrames / 2];
  }
  const std::size_t w = static_cast<std::size_t>(std::lround(30.0 / binHz_));
  level_.assign(n, 0.0f);
  double sum = 0;
  for (std::size_t i = 0; i < n; ++i) {
    sum += median[i];
    if (i >= 2 * w + 1) sum -= median[i - 2 * w - 1];
    if (i >= 2 * w) level_[i - w] = std::max(1e-3f, static_cast<float>(sum / static_cast<double>(2 * w + 1)));
  }
  const double step = kStepHz / binHz_;
  std::array<std::size_t, 8> tooth;
  std::array<std::size_t, 9> gap;
  const std::size_t before = static_cast<std::size_t>(std::ceil(0.5 * step)) + w + 1;
  for (std::size_t k = 0; k < 8; ++k) tooth[k] = static_cast<std::size_t>(std::lround(static_cast<double>(k) * step));
  for (std::size_t k = 0; k < 9; ++k) gap[k] = static_cast<std::size_t>(std::lround((static_cast<double>(k) - 0.5) * step) + static_cast<long>(before));
  const std::size_t span = static_cast<std::size_t>(std::ceil(7.5 * step)) + w + 1;
  struct Found {
    std::size_t at;
    double contrast, fit;
  };
  std::vector<Found> found;
  auto fitAt = [&](std::size_t b) {
    double fit = 0;
    for (const std::size_t k : tooth) fit += std::log10(level_[b + k]) / 8.0;
    for (const std::size_t k : gap) fit -= std::log10(level_[b - before + k]) / 9.0;
    return 10.0 * fit;
  };
  const float least = static_cast<float>(std::pow(10.0, kOverDb / 10.0)), ratio = static_cast<float>(std::pow(10.0, kKeepDb / 10.0));
  for (std::size_t b = before; b + span < n; ++b) {
    // (The second weakest tooth: one may fade, or have a notch; the second
    // strongest gap: one may have a station in it.)
    float t1 = 1e30f, t2 = 1e30f, g1 = 0, g2 = 0;
    for (const std::size_t k : tooth) {
      const float x = level_[b + k];
      if (x < t1) t2 = t1, t1 = x;
      else if (x < t2) t2 = x;
    }
    if (t2 < least) continue;
    for (const std::size_t k : gap) {
      const float x = level_[b - before + k];
      if (x > g1) g2 = g1, g1 = x;
      else if (x > g2) g2 = x;
    }
    if (t2 < ratio * g2) continue;
    found.push_back({b, 10.0 * std::log10(t2 / g2), fitAt(b)});
  }
  // Eight teeth and no more: fading fringes of a wide signal, a radar's lines
  // go on. And each as wide as a tone of 8 ms (two thirds of its power is left
  // 45 Hz off its middle): music, FT8 stations, harmonics are lines.
  const long size = static_cast<long>(n);
  auto levelAt = [&](const Found& f, double k) -> double {
    const long i = std::lround(static_cast<double>(f.at) + k * step);
    return i < static_cast<long>(w) || i + static_cast<long>(w) >= size ? 0.0 : level_[static_cast<std::size_t>(i)];
  };
  auto goesOn = [&](const Found& f, double k) {
    const double beside = std::max(levelAt(f, k - 0.5), levelAt(f, k + 0.5)), at = levelAt(f, k);
    return beside > 0 && at > 0 && 10.0 * std::log10(at / beside) > kOnDb * f.fit;
  };
  const std::size_t q = static_cast<std::size_t>(std::max(1L, std::lround(kShoulderHz / binHz_)));
  auto wideEnough = [&](const Found& f) {
    std::array<double, 9> g;
    for (std::size_t k = 0; k < 9; ++k) g[k] = level_[f.at - before + gap[k]];
    std::nth_element(g.begin(), g.begin() + 4, g.end());
    std::array<double, 8> left;
    for (std::size_t k = 0; k < 8; ++k) {
      const std::size_t i = f.at + tooth[k];
      const double middle = (median[i - 1] + median[i] + median[i + 1]) / 3.0, shoulder = 0.5 * (median[i - q] + median[i + q]);
      left[k] = (shoulder - g[4]) / std::max(1e-6, middle - g[4]);
    }
    std::nth_element(left.begin(), left.begin() + 4, left.end());
    return left[4] >= kShoulder;
  };
  // Shifted by a tooth or two most of them are still there: the best fit for
  // 700 Hz either side.
  // (They are in order: only those near are compared.)
  const std::size_t reach = static_cast<std::size_t>(2.8 * step);
  std::vector<Found> best;
  for (std::size_t i = 0; i < found.size(); ++i) {
    const Found& f = found[i];
    bool top = true;
    for (std::size_t k = i; top && k-- > 0 && f.at - found[k].at <= reach;) top = found[k].fit < f.fit;
    for (std::size_t k = i + 1; top && k < found.size() && found[k].at - f.at <= reach; ++k) top = found[k].fit <= f.fit;
    if (!top) continue;
    const bool below = goesOn(f, -1), above = goesOn(f, 8);
    if ((below && (above || goesOn(f, -2))) || (above && goesOn(f, 9)) || !wideEnough(f)) continue;
    best.push_back(f);
  }
  for (Track& t : tracks_) ++t.bad;
  for (const Found& f : best) {
    // (Between the bins: the best fit's parabola.)
    double part = 0;
    if (f.at > before && f.at + span + 1 < n) {
      const double a = fitAt(f.at - 1), c = fitAt(f.at + 1), den = a - 2.0 * f.fit + c;
      if (den < 0) part = std::clamp(0.5 * (a - c) / den, -0.5, 0.5);
    }
    const double dial = lowHz_ + (static_cast<double>(f.at) + part) * binHz_ - kFirstHz;
    Track* t = nullptr;
    for (Track& x : tracks_)
      if (std::fabs(x.call.dialHz - dial) < kSameHz && (!t || std::fabs(x.call.dialHz - dial) < std::fabs(t->call.dialHz - dial))) t = &x;
    if (!t) {
      if (f.contrast < kFindDb) continue;
      tracks_.emplace_back();
      t = &tracks_.back();
      t->call.dialHz = dial;
      t->call.sinceUtc = utc - 1.5;
      t->call.contrastDb = f.contrast;
      t->low = t->high = dial;
      t->needs = kGood;
      for (const auto& [hz, when] : known_)
        if (std::fabs(hz - dial) < kSameHz && utc - when < kRememberSeconds) t->needs = kGoodAgain;
    }
    t->bad = 0;
    t->low = std::min(t->low, dial), t->high = std::max(t->high, dial);
    // (Fringes drift across the band.)
    if (!t->told && t->high - t->low > kStillHz) {
      t->bad = kBad;
      continue;
    }
    if (f.contrast >= kFindDb || t->told) ++t->good;
    t->call.dialHz += (dial - t->call.dialHz) / std::min(8, std::max(1, t->good));
    t->call.contrastDb += 0.3 * (f.contrast - t->call.contrastDb);
    t->call.lastUtc = utc;
    if (!t->told && t->good >= t->needs) {
      t->told = true;
      t->call.id = next_++;
    }
    if (t->told) remember(t->call.dialHz, utc);
  }
  tracks_.erase(std::remove_if(tracks_.begin(), tracks_.end(), [](const Track& t) { return t.bad >= (t.told ? kBad : 1); }), tracks_.end());
  told_.clear();
  for (const Track& t : tracks_)
    if (t.told) told_.push_back(t.call);
}

}  // namespace hfc
