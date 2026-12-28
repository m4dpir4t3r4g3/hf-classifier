#include "hfc/interference.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <sstream>
#include <utility>

#include "hfc/json.hpp"

namespace hfc {

namespace {

constexpr double kPi = 3.14159265358979323846;

// The broadcasting bands (with the stretches beside them that stations use):
// their carriers are 5 kHz apart (9 or 10 on medium wave), and several at
// once, 3985, 3990 and 3995 kHz, look like a comb.
bool broadcastBand(double hz) {
  static const std::pair<double, double> kBands[] = {{0.148e6, 0.284e6}, {0.52e6, 1.72e6}, {2.3e6, 2.5e6}, {3.2e6, 3.4e6}, {3.9e6, 4.0e6}, {4.75e6, 5.06e6}, {5.85e6, 6.25e6},
                                                     {7.2e6, 7.6e6}, {9.25e6, 9.95e6}, {11.55e6, 12.15e6}, {13.55e6, 13.9e6}, {15.0e6, 15.85e6}, {17.45e6, 17.95e6},
                                                     {18.9e6, 19.05e6}, {21.45e6, 21.85e6}, {25.6e6, 26.1e6}};
  for (const auto& b : kBands)
    if (hz >= b.first && hz <= b.second) return true;
  return false;
}

// Where `hz` lies relative to the comb: its distance from the nearest line
// of it, and that line's index.
double combDistance(const InterferenceComb& c, double hz, long* index = nullptr) {
  const double k = std::round((hz - c.offsetHz) / c.spacingHz);
  if (index) *index = static_cast<long>(k);
  return std::fabs(hz - (c.offsetHz + k * c.spacingHz));
}

double toleranceOf(const InterferenceComb& c) {
  return c.exact ? InterferenceModel::kExactToleranceHz : InterferenceModel::kToleranceHz;
}

// Where the comb holds: across HF for one that is exact, else up to its
// second line beyond its members (with half a spacing to spare: a line
// right there is not left out by a fraction of a hertz of the fit).
bool covers(const InterferenceComb& c, double hz) {
  return c.exact || (hz >= c.loHz - 2.5 * c.spacingHz && hz <= c.hiHz + 2.5 * c.spacingHz);
}

double normalised(double offset, double spacing) { return std::fmod(std::fmod(offset, spacing) + spacing, spacing); }

// f = a + s k over the points by least squares (centred, for the
// precision), s given when fixedS > 0; and the worst point's distance.
struct Fit {
  double s = 0, a = 0, worst = 0;
};

Fit fitLine(const std::vector<double>& f, const std::vector<long>& k, double fixedS) {
  Fit r;
  const double n = static_cast<double>(f.size());
  double mk = 0, mf = 0;
  for (std::size_t i = 0; i < f.size(); ++i) mk += static_cast<double>(k[i]), mf += f[i];
  mk /= n, mf /= n;
  double skk = 0, skf = 0;
  for (std::size_t i = 0; i < f.size(); ++i) {
    const double dk = static_cast<double>(k[i]) - mk;
    skk += dk * dk, skf += dk * (f[i] - mf);
  }
  r.s = fixedS > 0 ? fixedS : (skk > 0 ? skf / skk : 0);
  r.a = mf - r.s * mk;
  for (std::size_t i = 0; i < f.size(); ++i)
    r.worst = std::max(r.worst, std::fabs(f[i] - (r.a + r.s * static_cast<double>(k[i]))));
  return r;
}

// The fit's line nearest to `hz`.
double lineNear(const Fit& f, double hz) { return f.a + f.s * std::round((hz - f.a) / f.s); }

// The spacing its own lines give a comb, and its standard error (their
// scatter about the fit, 2 Hz at least, over the spread of their places):
// a band's few lines fix it to about half a hertz.
struct OwnSpacing {
  double s = 0, se = 1e9;
};

OwnSpacing ownSpacing(const InterferenceComb& c, const std::vector<double>& f) {
  OwnSpacing o;
  if (f.size() < 3) return o;
  std::vector<long> k;
  for (double x : f) {
    long i = 0;
    combDistance(c, x, &i);
    k.push_back(i);
  }
  const Fit fit = fitLine(f, k, 0);
  double mk = 0;
  for (long i : k) mk += static_cast<double>(i);
  mk /= static_cast<double>(k.size());
  double skk = 0, rss = 0;
  for (std::size_t i = 0; i < f.size(); ++i) {
    const double dk = static_cast<double>(k[i]) - mk, r = f[i] - (fit.a + fit.s * static_cast<double>(k[i]));
    skk += dk * dk, rss += r * r;
  }
  if (!(skk > 0)) return o;
  o.s = fit.s;
  o.se = std::max(2.0, std::sqrt(rss / static_cast<double>(f.size() - 2))) / std::sqrt(skk);
  return o;
}

std::string dateOf(double utc) {
  const auto t = static_cast<std::time_t>(utc);
  std::tm tm{};
#ifdef _WIN32
  gmtime_s(&tm, &t);
#else
  gmtime_r(&t, &tm);
#endif
  char b[32];
  std::strftime(b, sizeof b, "%Y-%m-%d", &tm);
  return b;
}

}  // namespace

bool InterferenceModel::onCombLocked(double hz, InterferenceComb* comb) const {
  for (const auto& c : combs_)
    if (covers(c, hz) && combDistance(c, hz) <= toleranceOf(c)) {
      if (comb) *comb = c;
      return true;
    }
  return false;
}

bool InterferenceModel::onComb(double hz, InterferenceComb* comb) const {
  std::lock_guard<std::mutex> lock(m_);
  return onCombLocked(hz, comb);
}

bool InterferenceModel::knownLine(double hz, double withinHz) const {
  // (The line's own frequency on the comb: an emission's centre, as the
  // detector first gives it, is a few hertz off.)
  std::lock_guard<std::mutex> lock(m_);
  for (const auto& l : lines_)
    if (std::fabs(l.hz - hz) <= withinHz && onCombLocked(l.hz, nullptr)) return true;
  return false;
}

int InterferenceModel::timesSeen(double hz) const {
  std::lock_guard<std::mutex> lock(m_);
  for (const auto& l : lines_)
    if (std::fabs(l.hz - hz) <= kToleranceHz) return l.seen;
  return 0;
}

std::vector<InterferenceComb> InterferenceModel::combs() const {
  std::lock_guard<std::mutex> lock(m_);
  return combs_;
}

std::size_t InterferenceModel::lines() const {
  std::lock_guard<std::mutex> lock(m_);
  return lines_.size();
}

bool InterferenceModel::observeLine(double hz, double utc) {
  std::lock_guard<std::mutex> lock(m_);
  std::size_t at = lines_.size();
  for (std::size_t i = 0; i < lines_.size(); ++i)
    if (std::fabs(lines_[i].hz - hz) <= kToleranceHz && (at == lines_.size() || std::fabs(lines_[i].hz - hz) < std::fabs(lines_[at].hz - hz)))
      at = i;
  if (at == lines_.size()) {
    lines_.push_back({hz, utc, utc, 1});
  } else {
    // Seen again: its frequency follows a slow drift (the 8 kHz combs moved
    // by up to 10 Hz in an hour), from its last few sightings.
    Line& l = lines_[at];
    l.hz += (hz - l.hz) / static_cast<double>(std::min(l.seen + 1, 4));
    l.lastUtc = std::max(l.lastUtc, utc);
    l.firstUtc = std::min(l.firstUtc, utc);
    ++l.seen;
  }
  const double where = lines_[at].hz;
  for (auto& c : combs_)
    if (covers(c, where) && combDistance(c, where) <= toleranceOf(c)) {
      // On a comb already: seen again; fitted again (a new member, a drift).
      c.lastUtc = std::max(c.lastUtc, utc);
      const int before = c.members;
      refit(c);
      if (c.members == before) return false;
      mergeCombs();
      return true;
    }
  if (divideComb(utc)) return true;
  return findCombs(utc);
}

// Lines between those of a comb: every other one of its lines (or every
// third or fourth) was measured first, and its spacing taken for twice what
// it is. With two lines on none that fit the smaller spacing, and half its
// places filled as for a new comb, it is the comb's. (Without this they were
// on none until four of them made a second comb.) One across HF keeps its
// spacing: that is known.
bool InterferenceModel::divideComb(double utc) {
  for (auto& c : combs_) {
    if (c.exact) continue;
    for (int div = 2; div <= 4 && c.spacingHz / div >= 1000; ++div) {
      InterferenceComb d = c;
      d.spacingHz = c.spacingHz / div;
      d.offsetHz = normalised(c.offsetHz, d.spacingHz);
      const std::vector<double> f = membersOf(d);
      int between = 0;
      long lo = 0, hi = 0;
      for (std::size_t i = 0; i < f.size(); ++i) {
        long k = 0;
        combDistance(d, f[i], &k);
        lo = i ? std::min(lo, k) : k, hi = i ? std::max(hi, k) : k;
        between += !onCombLocked(f[i], nullptr) && !broadcastBand(f[i]);
      }
      if (between < 2 || 2 * static_cast<long>(f.size()) < hi - lo + 1) continue;
      c = d;
      c.lastUtc = std::max(c.lastUtc, utc);
      refit(c);
      mergeCombs();
      return true;
    }
  }
  return false;
}

// Combs among the lines on none yet: of every pair 1 to 16 kHz apart, the
// spacings it allows (its distance, or a half, third or quarter of it: lines
// between may not have been seen); the one with the most lines within
// kToleranceHz of it, filling half the positions they span or more; fitted,
// and its lines taken; again until none has kMinMembers. Lines in the
// broadcasting bands make none: they are stations (one they belong to is
// found by its lines elsewhere).
bool InterferenceModel::findCombs(double utc) {
  bool changed = false;
  // (A comb just found may join another, far away: mergeCombs.)
  for (;;) {
    std::vector<double> free;
    for (const auto& l : lines_)
      if (!onCombLocked(l.hz, nullptr) && !broadcastBand(l.hz)) free.push_back(l.hz);
    std::sort(free.begin(), free.end());
    if (static_cast<int>(free.size()) < kMinMembers) return changed;
    int bestN = 0;
    double bestS = 0, bestA = 0;
    std::vector<double> bestMembers;
    for (std::size_t i = 0; i < free.size(); ++i)
      for (std::size_t j = i + 1; j < free.size(); ++j) {
        const double d = free[j] - free[i];
        if (d > 16000) break;
        for (int div = 1; div <= 4; ++div) {
          const double s = d / div;
          if (s < 1000) break;
          // Its lines within kWindow spacings: one far away that falls near
          // the progression by chance is none of them (the places between
          // would be empty).
          std::vector<double> members;
          long kMin = 0, kMax = 0;
          const auto first = std::lower_bound(free.begin(), free.end(), free[i] - kWindow * s - kToleranceHz);
          const auto last = std::upper_bound(free.begin(), free.end(), free[i] + kWindow * s + kToleranceHz);
          for (auto it = first; it != last; ++it) {
            const double q = (*it - free[i]) / s;
            if (std::fabs(q - std::round(q)) * s <= kToleranceHz) {
              members.push_back(*it);
              kMin = std::min(kMin, std::lround(q));
              kMax = std::max(kMax, std::lround(q));
            }
          }
          const long n = static_cast<long>(members.size());
          if (n < kMinMembers || 2 * n < kMax - kMin + 1) continue;
          if (n > bestN || (n == bestN && s > bestS)) bestN = static_cast<int>(n), bestS = s, bestA = free[i], bestMembers = members;
        }
      }
    if (bestN < kMinMembers) return changed;
    std::vector<long> ks;
    for (double f : bestMembers) ks.push_back(std::lround((f - bestA) / bestS));
    const long kLo = *std::min_element(ks.begin(), ks.end()), kHi = *std::max_element(ks.begin(), ks.end());
    Fit fit = fitLine(bestMembers, ks, 0);
    InterferenceComb c;
    // A whole number of hertz, from members far enough apart to tell (over
    // 50 spacings, the fit's spacing is good to a few hundredths of a hertz).
    if (kHi - kLo >= 50 && std::fabs(fit.s - std::round(fit.s)) <= 0.2) {
      fit = fitLine(bestMembers, ks, std::round(fit.s));
      c.exact = true;
    }
    c.spacingHz = fit.s;
    c.offsetHz = normalised(fit.a, fit.s);
    c.loHz = bestMembers.front(), c.hiHz = bestMembers.back();
    c.members = bestN;
    c.firstUtc = c.lastUtc = utc;
    for (const auto& l : lines_)
      if (std::find(bestMembers.begin(), bestMembers.end(), l.hz) != bestMembers.end()) c.firstUtc = std::min(c.firstUtc, l.firstUtc);
    combs_.push_back(c);
    changed = true;
    mergeCombs();
  }
}

// The lines on a comb (near it, for one that holds near its lines only).
std::vector<double> InterferenceModel::membersOf(const InterferenceComb& c) const {
  std::vector<double> out;
  for (const auto& l : lines_)
    if (covers(c, l.hz) && combDistance(c, l.hz) <= toleranceOf(c)) out.push_back(l.hz);
  return out;
}

// The comb fitted again to its lines (after one joined, or drifted). One
// across HF keeps a spacing within kMaxPpm of its whole number of hertz:
// fitted from members kFreeSpan spacings apart or more, else that number.
void InterferenceModel::refit(InterferenceComb& c) {
  const std::vector<double> f = membersOf(c);
  if (f.empty()) return;
  c.loHz = *std::min_element(f.begin(), f.end());
  c.hiHz = *std::max_element(f.begin(), f.end());
  c.members = static_cast<int>(f.size());
  if (c.members < kMinMembers) return;
  std::vector<long> k;
  for (double x : f) {
    long i = 0;
    combDistance(c, x, &i);
    k.push_back(i);
  }
  const long span = *std::max_element(k.begin(), k.end()) - *std::min_element(k.begin(), k.end());
  if (span < 1) return;
  Fit fit;
  if (!c.exact) {
    fit = fitLine(f, k, 0);
  } else {
    const double whole = std::round(c.spacingHz);
    fit = fitLine(f, k, span >= kFreeSpan ? 0 : whole);
    if (std::fabs(fit.s - whole) > kMaxPpm * 1e-6 * whole) fit = fitLine(f, k, whole);
  }
  if (!(fit.s >= 1000)) return;
  c.spacingHz = fit.s;
  c.offsetHz = normalised(fit.a, fit.s);
}

// Two combs of about the same spacing (within 2 Hz), 50 spacings apart or
// more, whose lines all fit one comb with a spacing within kMaxPpm of a
// whole number of hertz, within kExactToleranceHz, and only one such comb:
// one comb across HF. (Each whole number places the lines on it by the
// circular mean of their remainders: a few ppm off it moves them by less
// than half a spacing across HF.)
bool InterferenceModel::mergeCombs() {
  bool merged = false;
  for (bool again = true; again;) {
    again = false;
    for (std::size_t i = 0; i < combs_.size() && !again; ++i)
      for (std::size_t j = i + 1; j < combs_.size() && !again; ++j) {
        const InterferenceComb a = combs_[i], b = combs_[j];
        if (std::fabs(a.spacingHz - b.spacingHz) > 2) continue;
        const std::vector<double> ma = membersOf(a), mb = membersOf(b);
        std::vector<double> all = ma;
        for (double f : mb)
          if (std::find(all.begin(), all.end(), f) == all.end()) all.push_back(f);
        if (all.size() < 2 * static_cast<std::size_t>(kMinMembers)) continue;
        const double lo = *std::min_element(all.begin(), all.end()), hi = *std::max_element(all.begin(), all.end());
        // (With a spacing free to within kMaxPpm of any whole number, two
        // groups of lines far apart could be bridged by chance; each group's
        // own lines must agree with it too.)
        const OwnSpacing oa = ownSpacing(a, ma), ob = ownSpacing(b, mb);
        std::vector<Fit> found;
        for (long S = std::lround(std::min(a.spacingHz, b.spacingHz)) - 2; S <= std::lround(std::max(a.spacingHz, b.spacingHz)) + 2; ++S) {
          const double whole = static_cast<double>(S);
          if ((hi - lo) / whole < 50) continue;
          double re = 0, im = 0;
          for (double f : all) {
            const double ph = 2 * kPi * std::fmod(f, whole) / whole;
            re += std::cos(ph), im += std::sin(ph);
          }
          const double c0 = std::atan2(im, re) / (2 * kPi) * whole;
          std::vector<long> k;
          for (double f : all) k.push_back(std::lround((f - c0) / whole));
          const long span = *std::max_element(k.begin(), k.end()) - *std::min_element(k.begin(), k.end());
          const Fit fit = fitLine(all, k, span >= kFreeSpan ? 0 : whole);
          if (std::fabs(fit.s - whole) > kMaxPpm * 1e-6 * whole || fit.worst > kExactToleranceHz) continue;
          if (std::fabs(fit.s - oa.s) > 3 * oa.se || std::fabs(fit.s - ob.s) > 3 * ob.se) continue;
          bool same = false;
          for (const Fit& g : found)
            same = same || (std::fabs(lineNear(g, lo) - lineNear(fit, lo)) < 1 && std::fabs(lineNear(g, hi) - lineNear(fit, hi)) < 1);
          if (!same) found.push_back(fit);
        }
        if (found.size() != 1) continue;
        InterferenceComb m;
        m.spacingHz = found[0].s, m.offsetHz = normalised(found[0].a, found[0].s), m.exact = true;
        m.loHz = lo, m.hiHz = hi;
        m.members = static_cast<int>(all.size());
        m.firstUtc = std::min(a.firstUtc, b.firstUtc), m.lastUtc = std::max(a.lastUtc, b.lastUtc);
        combs_.erase(combs_.begin() + static_cast<std::ptrdiff_t>(j));
        combs_[i] = m;
        merged = again = true;
      }
  }
  return merged;
}

void InterferenceModel::expire(double nowUtc) {
  std::lock_guard<std::mutex> lock(m_);
  const double cut = nowUtc - kExpirySeconds;
  lines_.erase(std::remove_if(lines_.begin(), lines_.end(), [&](const Line& l) { return l.lastUtc < cut; }), lines_.end());
  combs_.erase(std::remove_if(combs_.begin(), combs_.end(), [&](const InterferenceComb& c) { return c.lastUtc < cut; }), combs_.end());
}

bool InterferenceModel::save(const std::string& path) const {
  std::lock_guard<std::mutex> lock(m_);
  std::ostringstream o;
  o.precision(12);
  o << "{\"version\":2,\"lines\":[";
  for (std::size_t i = 0; i < lines_.size(); ++i)
    o << (i ? "," : "") << "{\"hz\":" << lines_[i].hz << ",\"first\":" << lines_[i].firstUtc << ",\"last\":" << lines_[i].lastUtc
      << ",\"seen\":" << lines_[i].seen << "}";
  o << "],\"combs\":[";
  for (std::size_t i = 0; i < combs_.size(); ++i) {
    const auto& c = combs_[i];
    o << (i ? "," : "") << "{\"spacing_hz\":" << c.spacingHz << ",\"offset_hz\":" << c.offsetHz << ",\"exact\":" << (c.exact ? "true" : "false")
      << ",\"lo_hz\":" << c.loHz << ",\"hi_hz\":" << c.hiHz << ",\"members\":" << c.members << ",\"first\":" << c.firstUtc
      << ",\"last\":" << c.lastUtc << "}";
  }
  o << "]}\n";
  const std::string tmp = path + ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f << o.str();
    if (!f) return false;
  }
  std::remove(path.c_str());
  return std::rename(tmp.c_str(), path.c_str()) == 0;
}

bool InterferenceModel::load(const std::string& path, double nowUtc) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  std::stringstream ss;
  ss << f.rdbuf();
  std::vector<JsonField> top;
  if (!parseJsonObject(ss.str(), top, nullptr)) return false;
  // (Version 1, a test build's: combs across HF fitted with a whole number
  // of hertz as their spacing. Learnt again, in minutes.)
  if (std::atoi(jsonField(top, "version").c_str()) < 2) return false;
  auto num =[](const std::vector<JsonField>& o, const char* k) { return std::atof(jsonField(o, k).c_str()); };
  std::vector<Line> lines;
  std::vector<InterferenceComb> combs;
  std::vector<JsonField> arr;
  if (parseJsonArray(jsonField(top, "lines"), arr, nullptr))
    for (const auto& e : arr) {
      std::vector<JsonField> o;
      if (!parseJsonObject(e.value, o, nullptr)) continue;
      lines.push_back({num(o, "hz"), num(o, "first"), num(o, "last"), static_cast<int>(num(o, "seen"))});
    }
  arr.clear();
  if (parseJsonArray(jsonField(top, "combs"), arr, nullptr))
    for (const auto& e : arr) {
      std::vector<JsonField> o;
      if (!parseJsonObject(e.value, o, nullptr)) continue;
      InterferenceComb c;
      c.spacingHz = num(o, "spacing_hz");
      c.offsetHz = num(o, "offset_hz");
      c.exact = jsonField(o, "exact") == "true";
      c.loHz = num(o, "lo_hz"), c.hiHz = num(o, "hi_hz");
      c.members = static_cast<int>(num(o, "members"));
      c.firstUtc = num(o, "first"), c.lastUtc = num(o, "last");
      if (c.spacingHz >= 1000) combs.push_back(c);
    }
  {
    std::lock_guard<std::mutex> lock(m_);
    lines_ = std::move(lines);
    combs_ = std::move(combs);
  }
  expire(nowUtc);
  return true;
}

std::string InterferenceModel::describe(const InterferenceComb& c) {
  char b[280];
  const double off = c.offsetHz > c.spacingHz / 2 ? c.offsetHz - c.spacingHz : c.offsetHz;
  if (c.exact) {
    // A spacing fitted across HF: to the millihertz (4 kHz harmonics on a
    // clock 1.5 ppm off are 3999.994 Hz apart).
    char every[48], from[48];
    if (std::fabs(c.spacingHz - std::round(c.spacingHz)) < 5e-4) std::snprintf(every, sizeof every, "%.0f Hz", c.spacingHz);
    else std::snprintf(every, sizeof every, "%.3f Hz", c.spacingHz);
    if (std::fabs(off) < 2) std::snprintf(from, sizeof from, "its harmonics");
    else std::snprintf(from, sizeof from, "%+.0f Hz from its multiples", off);
    std::snprintf(b, sizeof b, "a line of a comb every %s (%s), %d of its lines seen since %s: interference near the receiver, most likely",
                  every, from, c.members, dateOf(c.firstUtc).c_str());
  } else {
    std::snprintf(b, sizeof b,
                  "a line of a comb every %.0f Hz, %d of its lines seen from %.3f to %.3f MHz since %s: interference near the "
                  "receiver, most likely",
                  c.spacingHz, c.members, c.loHz / 1e6, c.hiHz / 1e6, dateOf(c.firstUtc).c_str());
  }
  return b;
}

}  // namespace hfc
