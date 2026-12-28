#include "hfc/detector.hpp"

#include <algorithm>
#include <cmath>

namespace hfc {

namespace {

float toDb(double p) { return static_cast<float>(10.0 * std::log10(p + 1e-30)); }
double fromDb(double db) { return std::pow(10.0, db / 10.0); }

// Slow layer: the frames' power summed over this many bins for the
// steadiness test, which is made every this many frames.
constexpr std::size_t kSlowBlock = 8;
constexpr uint64_t kSlowEvery = 4;

// Keyed lines: how long one is kept without a mark, and how many of the last
// frames count as one mark seen (noise alone passes a frame's threshold in
// about 2 % of them).
constexpr double kLineKeepSeconds = 16.0;
constexpr std::size_t kLineMarkFrames = 12;
constexpr int kLineMarks = 3;
// What belongs to one is at most this wide (with a strong one's key clicks).
constexpr double kLineMaxHz = 250.0;
// A voice is on the air for so long after its last sound.
constexpr double kVoiceGapSeconds = 1.5;
// A telegraph too faint for its power to tell is there for so long after its
// meter last recognised it (which looks every 2 to 4 s; a new session's is
// sure after 9 s).
constexpr double kTelegraphHeardSeconds = 12.0;
// Near what turned out to be a modem's own line, none is taken for so long.
constexpr double kNotLineSeconds = 600.0;

// The least SNR a segment is given in a frame.
constexpr float kAtFloorDb = -10.0f;

}  // namespace

Detector::Detector(double sampleRate, std::size_t bins, double hopSeconds)
    : Detector(sampleRate, bins, hopSeconds, Config()) {}

Detector::Detector(double sampleRate, std::size_t bins, double hopSeconds, const Config& cfg)
    : cfg_(cfg), rate_(sampleRate), bins_(bins) {
  hopsPerFrame_ = std::max(1, static_cast<int>(std::lround(cfg_.frameSeconds / hopSeconds)));
  acc_.assign(bins_, 0.0);
  lin_.resize(bins_);
  db_.resize(bins_);
  floor_.resize(bins_);
  floorSmooth_.resize(bins_);
  level_.resize(bins_);
  need_.resize(bins_);
  slowDb_.resize(bins_);
  slowFloor_.resize(bins_);
}

void Detector::setEmissionCallbacks(EmissionFn started, EmissionFn updated, EmissionFn ended) {
  started_ = std::move(started);
  updated_ = std::move(updated);
  ended_ = std::move(ended);
}

double Detector::binToHz(double bin) const {
  return centre_ + (bin - static_cast<double>(bins_) / 2.0) * binHz();
}

void Detector::setCentre(double hz, double utc) {
  if (hz == centre_) return;
  endAll(utc);
  centre_ = hz;
  std::fill(acc_.begin(), acc_.end(), 0.0);
  accHops_ = 0;
  floorInit_ = false;
  slowInit_ = false;
  blocksCount_ = blocksNext_ = 0;
  slowRegions_.clear();
  amStations_.clear();
  wide_.clear();
  lineCount_ = lineNext_ = 0;
  lines_.clear();
  lineTries_.clear();
  notLines_.clear();
  hums_.clear();
  // The next hops' FFT blocks still hold samples from before the retune.
  skipHops_ = 2;
}

void Detector::addSpectrum(const float* power, std::size_t n, double utc) {
  if (n != bins_) return;
  if (skipHops_ > 0) {
    --skipHops_;
    return;
  }
  for (std::size_t i = 0; i < n; ++i) acc_[i] += power[i];
  if (++accHops_ < hopsPerFrame_) return;
  for (std::size_t i = 0; i < n; ++i) {
    const double p = acc_[i] / accHops_;
    lin_[i] = static_cast<float>(p);
    db_[i] = toDb(p);
  }
  std::fill(acc_.begin(), acc_.end(), 0.0);
  accHops_ = 0;
  runFrame(utc);
}

void Detector::runFrame(double utc) {
  ++frames_;
  noiseFloor();
  measureWide(utc);
  level_ = floorSmooth_;
  raiseInWide(db_, level_, 0.0f);
  need_ = floorSmooth_;
  raiseInWide(db_, need_, static_cast<float>(cfg_.wideMarginDb));
  updateSlow();
  findLines(utc);
  findHum();
  findSegments();
  addLineSegments(utc);
  track(utc);
  if (frameFn_) frameFn_(db_, floorSmooth_, utc);
}

// The level of the noise in `db`, per bin. In each segment the 10th and 30th
// percentiles are taken: for noise alone their distance measures the spread
// of the averaged power, and the mean lies about that far above the 30th.
// Using low percentiles keeps the estimate right when signals occupy most
// of a segment. Between the segments' middles, interpolated; so too across
// the wide signals, whose bins are left out (setWideSignals).
bool Detector::segmentFloor(const std::vector<float>& db, std::vector<float>& out) const {
  const std::size_t seg = std::max<std::size_t>(64, static_cast<std::size_t>(cfg_.segmentHz / binHz()));
  const std::size_t guard = static_cast<std::size_t>(cfg_.edgeGuard * static_cast<double>(bins_));
  const std::size_t lo = guard, hi = bins_ - guard;
  std::vector<double> centres, levels;
  std::vector<float> tmp;
  for (std::size_t s = lo; s < hi; s += seg) {
    const std::size_t e = std::min(hi, s + seg);
    if (e - s < seg / 2 && !levels.empty()) break;
    if (wide_.empty()) {
      tmp.assign(db.begin() + static_cast<std::ptrdiff_t>(s), db.begin() + static_cast<std::ptrdiff_t>(e));
    } else {
      tmp.clear();
      for (std::size_t i = s; i < e; ++i) {
        bool taken = false;
        for (const WideBand& w : wide_) taken = taken || (i >= w.lo && i <= w.hi);
        if (!taken) tmp.push_back(db[i]);
      }
      if (tmp.size() < std::max<std::size_t>(32, (e - s) / 5)) continue;
    }
    const std::size_t i10 = tmp.size() / 10, i30 = tmp.size() * 3 / 10;
    std::nth_element(tmp.begin(), tmp.begin() + static_cast<std::ptrdiff_t>(i30), tmp.end());
    const float p30 = tmp[i30];
    std::nth_element(tmp.begin(), tmp.begin() + static_cast<std::ptrdiff_t>(i10), tmp.begin() + static_cast<std::ptrdiff_t>(i30));
    const float p10 = tmp[i10];
    centres.push_back(0.5 * static_cast<double>(s + e));
    levels.push_back(p30 + (p30 - p10));
  }
  if (levels.empty()) return false;
  for (std::size_t i = 0; i < bins_; ++i) {
    const double x = static_cast<double>(i);
    double v;
    if (x <= centres.front()) v = levels.front();
    else if (x >= centres.back()) v = levels.back();
    else {
      const std::size_t j = static_cast<std::size_t>(std::upper_bound(centres.begin(), centres.end(), x) - centres.begin());
      const double t = (x - centres[j - 1]) / (centres[j] - centres[j - 1]);
      v = levels[j - 1] + t * (levels[j] - levels[j - 1]);
    }
    out[i] = static_cast<float>(v);
  }
  return true;
}

// The noise floor of the frames, smoothed over time.
void Detector::noiseFloor() {
  if (!segmentFloor(db_, floor_)) return;
  if (!floorInit_) {
    floorSmooth_ = floor_;
    floorInit_ = true;
    return;
  }
  // A rise across most of the band is the noise itself getting stronger
  // (gain or antenna change, band opening), not signals: signals cannot lift
  // the low percentiles of most segments at once. Taken at once; otherwise
  // the whole band would sit above a stale floor and turn into emissions.
  std::vector<float> diff;
  const std::size_t stride = std::max<std::size_t>(1, bins_ / 512);
  for (std::size_t i = 0; i < bins_; i += stride) diff.push_back(floor_[i] - floorSmooth_[i]);
  std::nth_element(diff.begin(), diff.begin() + static_cast<std::ptrdiff_t>(diff.size() / 2), diff.end());
  const float rise = diff[diff.size() / 2];
  if (rise > 1.0f)
    for (auto& v : floorSmooth_) v += rise;
  for (std::size_t i = 0; i < bins_; ++i) {
    const float d = floor_[i] - floorSmooth_[i];
    floorSmooth_[i] += d < 0 ? 0.5f * d : 0.05f * d;
  }
}

void Detector::heard(uint64_t id, double utc) {
  for (Track& t : tracks_)
    if (t.e.confirmed && t.e.id == id) t.heard = std::max(t.heard, utc);
}

std::vector<std::pair<double, double>> Detector::hums() const {
  std::vector<std::pair<double, double>> out;
  for (const Hum& h : hums_)
    if (h.active) out.emplace_back(binToHz(h.bin) - 50.0 * Hum::kReach, binToHz(h.bin) + 50.0 * Hum::kReach);
  return out;
}

void Detector::findHum() {
  humBins_.assign(bins_, 0);
  const double step = 50.0 / binHz();
  if (step < 3.0) return;  // (bins too wide to tell them apart)
  const std::size_t reach = static_cast<std::size_t>(std::ceil(Hum::kReach * step)) + 4;
  const std::size_t from = static_cast<std::size_t>(cfg_.edgeGuard * static_cast<double>(bins_)) + reach;
  for (std::size_t i = from; i + from < bins_; ++i) {
    // The strongest line for 800 Hz either side, 22 dB over the noise.
    const float p = db_[i];
    if (p < floorSmooth_[i] + 22.0f || p < db_[i - 1] || p <= db_[i + 1]) continue;
    // (An idling telegraph's keying makes such lines too, at multiples of half
    // its rate: not hum, and the voice about it, RAF Volmet's on 5450 kHz, no
    // less a voice.)
    if (std::any_of(wide_.begin(), wide_.end(), [&](const WideBand& w) { return w.telegraph() && binToHz(static_cast<double>(i)) > w.s.loHz - 50 && binToHz(static_cast<double>(i)) < w.s.hiHz + 50; })) continue;
    bool top = true;
    for (std::size_t k = i - reach + 4; k <= i + reach - 4 && top; ++k) top = k == i || db_[k] < p || (db_[k] == p && k > i);
    if (!top) continue;
    const double den = db_[i - 1] - 2.0 * p + db_[i + 1];
    const double at = static_cast<double>(i) + (den < 0 ? std::clamp(0.5 * (db_[i - 1] - db_[i + 1]) / den, -0.5, 0.5) : 0.0);
    Hum* h = nullptr;
    for (Hum& x : hums_)
      if (std::fabs(x.bin - at) < 1.2) h = &x;
    if (!h) {
      hums_.emplace_back();
      h = &hums_.back();
      h->bin = at;
    }
    h->bin += 0.2 * (at - h->bin);
    h->seen = frames_;
    int lines = 0, kept = 0, pairs = 0;
    for (int j = -Hum::kReach; j <= Hum::kReach; ++j) {
      float& on = h->on[j + Hum::kReach];
      if (std::abs(j) >= 2) {
        const double pos = h->bin + j * step;
        const std::size_t b = static_cast<std::size_t>(std::lround(pos));
        const float peak = std::max({db_[b - 1], db_[b], db_[b + 1]});
        const float beside = 0.5f * (db_[static_cast<std::size_t>(std::lround(pos - 0.5 * step))] + db_[static_cast<std::size_t>(std::lround(pos + 0.5 * step))]);
        const bool there = peak > floorSmooth_[b] + 5.0f && peak > beside + 3.0f && peak < p - 6.0f;
        on += 0.04f * ((there ? 1.0f : 0.0f) - on);
      }
      if (j % 2 == 0 && j != 0) lines += on >= 0.3f, kept += on >= 0.2f;
    }
    for (int j = 2; j <= Hum::kReach; j += 2) pairs += h->on[Hum::kReach - j] >= 0.3f && h->on[Hum::kReach + j] >= 0.3f;
    h->active = h->active ? kept >= 3 : pairs >= 2 && lines >= 5;
    if (!h->active) continue;
    for (int j = -Hum::kReach; j <= Hum::kReach; ++j) {
      if (std::abs(j) < 2 || h->on[j + Hum::kReach] < 0.12f) continue;
      const std::size_t b = static_cast<std::size_t>(std::lround(h->bin + j * step));
      if (db_[b] < p - 6.0f) humBins_[b - 1] = humBins_[b] = humBins_[b + 1] = 1;
    }
  }
  // (Gone for five seconds: forgotten.)
  const uint64_t most = static_cast<uint64_t>(std::lround(5.0 / cfg_.frameSeconds));
  hums_.erase(std::remove_if(hums_.begin(), hums_.end(), [&](const Hum& h) { return h.seen + most < frames_; }), hums_.end());
}

void Detector::findSegments() {
  segments_.clear();
  const std::size_t guard = static_cast<std::size_t>(cfg_.edgeGuard * static_cast<double>(bins_));
  const std::size_t bridge = std::max<std::size_t>(1, static_cast<std::size_t>(cfg_.bridgeHz / binHz()));
  const std::size_t minBins = std::max<std::size_t>(2, static_cast<std::size_t>(cfg_.minBandwidthHz / binHz()));
  const float thr = static_cast<float>(cfg_.thresholdDb);
  std::size_t i = guard;
  while (i < bins_ - guard) {
    if (db_[i] <= need_[i] + thr || humBins_[i]) {
      ++i;
      continue;
    }
    std::size_t lo = i, hi = i, gap = 0;
    for (std::size_t j = i + 1; j < bins_ - guard; ++j) {
      if (db_[j] > need_[j] + thr && !humBins_[j]) {
        hi = j;
        gap = 0;
      } else if (++gap > bridge) {
        break;
      }
    }
    i = hi + 1;
    if (hi - lo + 1 < minBins) continue;
    segments_.push_back(makeSegment(lo, hi));
  }
  findWideSegments();
  addSlowSegments();
  addAmSegments();
  addWideSegments();
  std::sort(segments_.begin(), segments_.end(), [](const Segment& x, const Segment& y) { return x.lo < y.lo; });
}

Segment Detector::makeSegment(std::size_t lo, std::size_t hi) const { return makeSegment(lo, hi, level_); }

Segment Detector::makeSegment(std::size_t lo, std::size_t hi, const std::vector<float>& floor) const {
  Segment s;
  s.lo = lo;
  s.hi = hi;
  double sig = 0, noise = 0, wsum = 0, wbin = 0, peak = -1e9;
  for (std::size_t k = lo; k <= hi; ++k) {
    const double p = fromDb(db_[k]), nf = fromDb(floor[k]);
    const double ex = std::max(0.0, p - nf);
    sig += ex;
    noise += nf;
    wsum += ex;
    wbin += ex * static_cast<double>(k);
    peak = std::max(peak, static_cast<double>(db_[k] - floor[k]));
  }
  s.peakDb = static_cast<float>(peak);
  // (A wide signal can be at the noise floor, or under one set too high: no
  // frame counts for less than that. Noise alone comes to about -8 dB.)
  s.snrDb = std::max(kAtFloorDb, toDb(sig / std::max(noise, 1e-30)));
  s.centreBin = wsum > 0 ? wbin / wsum : 0.5 * static_cast<double>(lo + hi);
  return s;
}

bool Detector::inNoGroup(double loHz, double hiHz) const {
  for (const auto& r : noGroup_)
    if (hiHz > r.first && loHz < r.second) return true;
  return false;
}

// The runs where the running median of `db` over wideSmoothHz stands `thr`
// above `floor`, at least wideMinHz wide (gaps up to `bridgeHz` bridged), as
// bin ranges. The median is taken every half window (the regions sought are
// many windows wide), gaps counted in those steps.
std::vector<std::pair<std::size_t, std::size_t>> Detector::medianRuns(const std::vector<float>& db,
                                                                      const std::vector<float>& floor,
                                                                      float thr, double bridgeHz) const {
  std::vector<std::pair<std::size_t, std::size_t>> runs;
  const std::size_t guard = static_cast<std::size_t>(cfg_.edgeGuard * static_cast<double>(bins_));
  const std::size_t half = std::max<std::size_t>(1, static_cast<std::size_t>(0.5 * cfg_.wideSmoothHz / binHz()));
  const std::size_t minBins = static_cast<std::size_t>(cfg_.wideMinHz / binHz());
  const std::size_t bridge = std::max<std::size_t>(1, static_cast<std::size_t>(bridgeHz / binHz()));
  if (bins_ < 2 * (guard + half) + minBins) return runs;
  const std::size_t step = std::max<std::size_t>(1, half / 2);
  const std::size_t bridgeSteps = std::max<std::size_t>(1, bridge / step);
  std::vector<float> win(2 * half + 1);
  std::size_t lo = 0, hi = 0, gap = 0;
  bool open = false;
  auto close = [&] {
    if (open && hi - lo + 1 >= minBins) runs.emplace_back(lo, hi);
    open = false;
  };
  for (std::size_t i = guard + half; i + half < bins_ - guard; i += step) {
    std::copy(db.begin() + static_cast<std::ptrdiff_t>(i - half), db.begin() + static_cast<std::ptrdiff_t>(i + half + 1), win.begin());
    std::nth_element(win.begin(), win.begin() + static_cast<std::ptrdiff_t>(half), win.end());
    if (win[half] > floor[i] + thr) {
      if (!open) {
        open = true;
        lo = i;
      }
      hi = std::min(i + step - 1, bins_ - guard - 1);
      gap = 0;
    } else if (open && ++gap > bridgeSteps) {
      close();
    }
  }
  close();
  return runs;
}

// Wide regions: the running median of the frame over wideSmoothHz, at least
// wideThresholdDb above the floor over at least wideMinHz. Each becomes one
// segment, taking in the threshold's segments inside it.
void Detector::findWideSegments() {
  if (cfg_.wideMinHz <= 0) return;
  const std::size_t bridge = std::max<std::size_t>(1, static_cast<std::size_t>(cfg_.bridgeHz / binHz()));
  for (const auto& [a, b] : medianRuns(db_, need_, static_cast<float>(cfg_.wideThresholdDb), cfg_.bridgeHz)) {
    if (inNoGroup(binToHz(static_cast<double>(a)), binToHz(static_cast<double>(b)))) continue;
    auto inside = [&](const Segment& s) { return s.hi + bridge >= a && s.lo <= b + bridge; };
    bool strong = false;
    for (const Segment& s : segments_) strong = strong || (inside(s) && s.peakDb >= cfg_.wideMaxPeakDb);
    if (strong) continue;
    std::size_t from = a, to = b;
    std::vector<Segment> keep;
    for (const Segment& s : segments_) {
      if (inside(s)) {
        from = std::min(from, s.lo);
        to = std::max(to, s.hi);
      } else {
        keep.push_back(s);
      }
    }
    keep.push_back(makeSegment(from, to));
    keep.back().region = true;
    segments_.swap(keep);
  }
}

// The slow layer: the frames averaged over about slowSeconds, and the last
// steadySeconds of frames summed in blocks of kSlowBlock bins. Every
// kSlowEvery frames, its wide regions are judged (findSlowRegions).
void Detector::updateSlow() {
  if (cfg_.slowSeconds <= 0 || cfg_.wideMinHz <= 0) return;
  if (!slowInit_) {
    slow_.assign(lin_.begin(), lin_.end());
    slowInit_ = true;
  } else {
    const double a = std::min(1.0, cfg_.frameSeconds / cfg_.slowSeconds);
    for (std::size_t i = 0; i < bins_; ++i) slow_[i] += a * (static_cast<double>(lin_[i]) - slow_[i]);
  }
  const std::size_t keep = static_cast<std::size_t>(std::max(2L, std::lround(cfg_.steadySeconds / cfg_.frameSeconds)));
  const std::size_t nb = (bins_ + kSlowBlock - 1) / kSlowBlock;
  if (blocks_.size() != keep || blocks_[0].size() != nb) {
    blocks_.assign(keep, std::vector<float>(nb, 0.0f));
    blocksNext_ = blocksCount_ = 0;
  }
  std::vector<float>& b = blocks_[blocksNext_];
  std::fill(b.begin(), b.end(), 0.0f);
  for (std::size_t i = 0; i < bins_; ++i) b[i / kSlowBlock] += lin_[i];
  blocksNext_ = (blocksNext_ + 1) % keep;
  blocksCount_ = std::min(blocksCount_ + 1, keep);
  if (blocksCount_ == keep && frames_ % kSlowEvery == 0) {
    findSlowRegions();
    findAmStations();
  }
}

// The slow layer's wide regions (as in the frames, against its own floor),
// judged: steady power from frame to frame and sharp edges, for
// acceptSeconds in a row, make a region accepted; an accepted one is kept
// while the slow layer shows it, and for holdSeconds after.
void Detector::findSlowRegions() {
  for (std::size_t i = 0; i < bins_; ++i) slowDb_[i] = toDb(slow_[i]);
  slowFloorOk_ = segmentFloor(slowDb_, slowFloor_);
  if (!slowFloorOk_) return;
  raiseInWide(slowDb_, slowFloor_, static_cast<float>(cfg_.wideMarginDb));
  const std::size_t guard = static_cast<std::size_t>(cfg_.edgeGuard * static_cast<double>(bins_));
  const std::size_t nearBins = std::max<std::size_t>(1, static_cast<std::size_t>(150.0 / binHz()));
  const std::size_t farBins = std::max<std::size_t>(nearBins + 1, static_cast<std::size_t>(450.0 / binHz()));
  struct Found {
    std::size_t lo, hi;
    bool edges, steady, noLine;
  };
  std::vector<Found> found;
  std::vector<float> tmp;
  auto median = [&](std::size_t from, std::size_t to) {  // of slowDb_ in [from, to)
    tmp.assign(slowDb_.begin() + static_cast<std::ptrdiff_t>(from), slowDb_.begin() + static_cast<std::ptrdiff_t>(to));
    const auto mid = tmp.begin() + static_cast<std::ptrdiff_t>(tmp.size() / 2);
    std::nth_element(tmp.begin(), mid, tmp.end());
    return *mid;
  };
  std::vector<double> ex, steps;
  for (const auto& [a, b] : medianRuns(slowDb_, slowFloor_, static_cast<float>(cfg_.wideThresholdDb), cfg_.slowBridgeHz)) {
    if (a < guard + farBins || b + farBins + 1 >= bins_ - guard) continue;
    if (inNoGroup(binToHz(static_cast<double>(a)), binToHz(static_cast<double>(b)))) continue;
    float ref = slowFloor_[a - farBins], peak = -1e9f;
    for (std::size_t k = a - farBins; k <= b + farBins; ++k) ref = std::min(ref, slowFloor_[k]);
    for (std::size_t k = a; k <= b; ++k) peak = std::max(peak, slowDb_[k]);
    // Edges: the level inside (its middle three fifths) against the 150-450
    // Hz just outside each side, all against the lowest floor around (the
    // floor itself can step where a hump of noise is).
    const std::size_t q = (b - a + 1) / 5;
    const float inside = median(a + q, b + 1 - q) - ref;
    // A line far above the rest (a carrier, a Morse station, the tones of
    // FSK): not one flat emission, the frames have it right; but a region
    // already accepted stays (a carrier that comes up inside a modem is
    // taken in with it rather than splitting it again).
    const bool noLine = peak - ref - inside < cfg_.slowLineDb;
    const float left = median(a - farBins, a - nearBins) - ref;
    const float right = median(b + nearBins + 1, b + farBins + 1) - ref;
    const bool edges = inside - std::max(left, right) >= cfg_.edgeDb;
    // Steady: its power above the floor in each of the last frames, oldest
    // first. Speech changes by about 4 dB from one frame to the next and
    // pauses; a modem, even fading, by 0.4-0.6 dB (the median change), and
    // its fades are slow (measured on the recordings, 2026-11-30).
    const std::size_t ba = a / kSlowBlock, bb = b / kSlowBlock;
    double fl = 0;
    for (std::size_t k = ba * kSlowBlock; k < std::min(bins_, (bb + 1) * kSlowBlock); ++k) fl += fromDb(slowFloor_[k]);
    ex.clear();
    for (std::size_t i = 0; i < blocksCount_; ++i) {
      const std::vector<float>& frame = blocks_[(blocksNext_ + i) % blocksCount_];
      double p = 0;
      for (std::size_t k = ba; k <= bb; ++k) p += frame[k];
      ex.push_back((p - fl) / std::max(fl, 1e-30));
    }
    auto dB = [](double x) { return 10.0 * std::log10(std::max(x, 0.0) + 1e-3); };
    steps.clear();
    for (std::size_t i = 1; i < ex.size(); ++i) steps.push_back(std::fabs(dB(ex[i]) - dB(ex[i - 1])));
    std::nth_element(steps.begin(), steps.begin() + static_cast<std::ptrdiff_t>(steps.size() / 2), steps.end());
    const double step = steps[steps.size() / 2];
    std::sort(ex.begin(), ex.end());
    const double med = ex[ex.size() / 2];
    const bool steady = med > 0 && ex.front() >= 0.25 * med && step <= cfg_.steadyDb;
    found.push_back({a, b, edges, steady, noLine});
  }
  const double evalSeconds = static_cast<double>(kSlowEvery) * cfg_.frameSeconds;
  const int need = std::max(1, static_cast<int>(std::lround(cfg_.acceptSeconds / evalSeconds)));
  const int holdEvals = std::max(1, static_cast<int>(std::lround(cfg_.holdSeconds / evalSeconds)));
  // The runs found now and the regions so far, joined where they overlap
  // (by half the narrower): each group is one region now. A fade or a
  // notch can show one region as several runs, or several regions (pieces
  // accepted on their own) as one run.
  const std::size_t nf = found.size(), nr = slowRegions_.size();
  std::vector<std::size_t> group(nf + nr);
  for (std::size_t i = 0; i < group.size(); ++i) group[i] = i;
  auto root = [&](std::size_t i) {
    while (group[i] != i) i = group[i] = group[group[i]];
    return i;
  };
  for (std::size_t f = 0; f < nf; ++f)
    for (std::size_t r = 0; r < nr; ++r) {
      const Found& g = found[f];
      const SlowRegion& o = slowRegions_[r];
      const double ov = static_cast<double>(std::min(g.hi, o.hi)) - static_cast<double>(std::max(g.lo, o.lo));
      if (ov > 0.5 * static_cast<double>(std::min(g.hi - g.lo, o.hi - o.lo))) group[root(f)] = root(nf + r);
    }
  std::vector<SlowRegion> next;
  std::vector<bool> done(nf + nr, false), seen(nr, false);
  for (std::size_t f = 0; f < nf; ++f) {
    const std::size_t g0 = root(f);
    if (done[g0]) continue;
    done[g0] = true;
    SlowRegion r;
    bool ok = false, accepted = false;
    std::size_t runLo = bins_, runHi = 0, okLo = bins_, okHi = 0, accLo = bins_, accHi = 0;
    for (std::size_t i = 0; i < nf; ++i) {
      if (root(i) != g0) continue;
      const Found& g = found[i];
      runLo = std::min(runLo, g.lo);
      runHi = std::max(runHi, g.hi);
      if (g.edges && g.steady && g.noLine) {
        ok = true;
        okLo = std::min(okLo, g.lo);
        okHi = std::max(okHi, g.hi);
      }
    }
    for (std::size_t j = 0; j < nr; ++j) {
      if (root(nf + j) != g0) continue;
      seen[j] = true;
      const SlowRegion& o = slowRegions_[j];
      r.passes = std::max(r.passes, o.passes);
      if (o.accepted) {
        accepted = true;
        accLo = std::min(accLo, o.lo);
        accHi = std::max(accHi, o.hi);
      }
    }
    // Runs with a line in them keep an accepted region, nothing else.
    bool anyNoLine = false;
    for (std::size_t i = 0; i < nf; ++i)
      if (root(i) == g0 && found[i].noLine) anyNoLine = true;
    if (!accepted && !anyNoLine) continue;
    r.passes = ok ? r.passes + 1 : 0;
    if (accepted) {
      // As wide as it has been seen whole (a fade can show only part of it).
      r.accepted = true;
      r.lo = std::min(accLo, ok ? okLo : accLo);
      r.hi = std::max(accHi, ok ? okHi : accHi);
    } else {
      r.accepted = r.passes >= need;
      r.lo = runLo;
      r.hi = runHi;
    }
    next.push_back(r);
  }
  // Accepted regions not seen now: kept a while (a deep fade).
  for (std::size_t j = 0; j < nr; ++j) {
    if (seen[j] || !slowRegions_[j].accepted) continue;
    SlowRegion o = slowRegions_[j];
    if (++o.absent > holdEvals) continue;
    next.push_back(o);
  }
  slowRegions_.swap(next);
}

// Every accepted region the slow layer shows now is one segment, taking in
// the segments mostly inside it.
void Detector::addSlowSegments() {
  for (const SlowRegion& r : slowRegions_) {
    if (!r.accepted || r.absent > 0) continue;
    std::size_t from = r.lo, to = r.hi;
    std::vector<Segment> keep;
    for (const Segment& s : segments_) {
      const std::size_t lo = std::max(s.lo, r.lo), hi = std::min(s.hi, r.hi);
      if (hi >= lo && 2 * (hi - lo + 1) >= s.hi - s.lo + 1) {
        from = std::min(from, s.lo);
        to = std::max(to, s.hi);
      } else {
        keep.push_back(s);
      }
    }
    keep.push_back(makeSegment(from, to));
    keep.back().region = true;
    segments_.swap(keep);
  }
}

// AM stations (see the header): carriers in the slow layer with a sideband
// on each side whose levels rise and fall together.
void Detector::findAmStations() {
  if (cfg_.amMinSideHz <= 0 || !slowFloorOk_ || blocksCount_ < 4) return;
  const double bin = binHz();
  const long n = static_cast<long>(bins_);
  const long guard = static_cast<long>(cfg_.edgeGuard * static_cast<double>(bins_));
  const long nearB = std::max(1L, std::lround(150.0 / bin)), farB = std::max(nearB + 1, std::lround(600.0 / bin));
  const long inner = std::max(nearB, std::lround(300.0 / bin));  // sidebands from here (the carrier's skirts inside)
  const long minSide = std::max(inner + 3, std::lround(cfg_.amMinSideHz / bin));
  const long maxSide = std::max(minSide, std::lround(cfg_.amMaxSideHz / bin));
  const long half = std::max(1L, std::lround(0.5 * cfg_.wideSmoothHz / bin));
  const long bridge = std::max(1L, std::lround(cfg_.slowBridgeHz / bin));
  auto above = [&](long k) { return slowDb_[static_cast<std::size_t>(k)] - slowFloor_[static_cast<std::size_t>(k)]; };
  // Lines: a local maximum standing out from the floor and from either side.
  std::vector<float> tmp;
  std::vector<double> lines;
  std::vector<float> lineDb;
  for (long k = guard + inner + minSide; k + inner + minSide < n - guard; ++k) {
    const float v = slowDb_[static_cast<std::size_t>(k)];
    if (above(k) < cfg_.amCarrierDb) continue;
    bool peak = true;
    for (long j = k - 3; j <= k + 3 && peak; ++j)
      if (j != k && (slowDb_[static_cast<std::size_t>(j)] > v || (j < k && slowDb_[static_cast<std::size_t>(j)] == v))) peak = false;
    if (!peak) continue;
    tmp.clear();
    for (long j = nearB; j <= farB; ++j) {
      tmp.push_back(slowDb_[static_cast<std::size_t>(k - j)]);
      tmp.push_back(slowDb_[static_cast<std::size_t>(k + j)]);
    }
    std::nth_element(tmp.begin(), tmp.begin() + static_cast<std::ptrdiff_t>(tmp.size() / 2), tmp.end());
    if (v - tmp[tmp.size() / 2] < cfg_.amLineDb) continue;
    // The line's centre, power-weighted over it and its neighbours.
    double w = 0, wk = 0;
    for (long j = k - 1; j <= k + 1; ++j) {
      const double p = fromDb(slowDb_[static_cast<std::size_t>(j)]);
      w += p;
      wk += p * static_cast<double>(j);
    }
    lines.push_back(wk / w);
    lineDb.push_back(v);
  }
  // A carrier is the strongest line within amMinSideHz (the others near it
  // are tones in its programme).
  std::vector<std::size_t> carriers;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    bool strongest = true;
    for (std::size_t j = 0; j < lines.size() && strongest; ++j)
      if (j != i && std::fabs(lines[j] - lines[i]) <= static_cast<double>(minSide) &&
          (lineDb[j] > lineDb[i] || (lineDb[j] == lineDb[i] && j < i)))
        strongest = false;
    if (strongest) carriers.push_back(i);
  }
  const double farLine = 2000.0 / bin;
  // A frame-by-frame level (dB) of the blocks wholly inside [from, to] bins.
  std::vector<double> series;
  auto level = [&](long from, long to, std::vector<double>& out) {
    out.assign(blocksCount_, 0.0);
    const long b0 = (from + static_cast<long>(kSlowBlock) - 1) / static_cast<long>(kSlowBlock);
    const long b1 = (to + 1) / static_cast<long>(kSlowBlock) - 1;
    if (b1 < b0) return false;
    for (std::size_t i = 0; i < blocksCount_; ++i) {
      const std::vector<float>& frame = blocks_[(blocksNext_ + i) % blocksCount_];
      double p = 0;
      for (long b = b0; b <= b1; ++b) p += frame[static_cast<std::size_t>(b)];
      out[i] = 10.0 * std::log10(p + 1e-30);
    }
    return true;
  };
  // Correlation of two series; `flat` when neither moves enough to tell.
  auto correlation = [](const std::vector<double>& x, const std::vector<double>& y, bool& flat) {
    const double m = static_cast<double>(x.size());
    double sx = 0, sy = 0;
    for (std::size_t i = 0; i < x.size(); ++i) sx += x[i], sy += y[i];
    sx /= m;
    sy /= m;
    double xx = 0, yy = 0, xy = 0;
    for (std::size_t i = 0; i < x.size(); ++i) {
      xx += (x[i] - sx) * (x[i] - sx);
      yy += (y[i] - sy) * (y[i] - sy);
      xy += (x[i] - sx) * (y[i] - sy);
    }
    flat = std::sqrt(xx / m) < 0.3 && std::sqrt(yy / m) < 0.3;
    return xx > 0 && yy > 0 ? xy / std::sqrt(xx * yy) : 0.0;
  };
  std::vector<double> lower, upper;
  std::vector<float> mirrored;
  std::vector<AmStation> next;
  std::vector<bool> kept(amStations_.size(), false);
  for (std::size_t ci : carriers) {
    const double c = lines[ci];
    const long k = std::lround(c);
    // Halfway to the next station's carrier: a line over 2 kHz away, at
    // most 25 dB weaker, without a mirror image on the other side (a tone
    // in the programme has one).
    long limit = maxSide;
    for (std::size_t i = 0; i < lines.size(); ++i) {
      const double d = std::fabs(lines[i] - c);
      if (d <= farLine || lineDb[i] < lineDb[ci] - 25.0f) continue;
      bool mirror = false;
      for (double p : lines) mirror = mirror || std::fabs((2.0 * c - lines[i]) - p) <= 4.0;
      if (!mirror) limit = std::min(limit, static_cast<long>(d / 2));
    }
    limit = std::min({limit, k - guard, n - guard - 1 - k});
    // Against the lowest floor around (in a crowded broadcast band most of
    // a floor segment is stations, and its floor stands at their level).
    float ref = slowFloor_[static_cast<std::size_t>(k)];
    for (long j = std::max(guard, k - 2 * maxSide); j <= std::min(n - guard - 1, k + 2 * maxSide); ++j)
      ref = std::min(ref, slowFloor_[static_cast<std::size_t>(j)]);
    auto over = [&](long j) { return slowDb_[static_cast<std::size_t>(j)] - ref; };
    // The sidebands' extent: the lower of the two mirrored levels, as a
    // running median, above the threshold (gaps bridged).
    mirrored.assign(static_cast<std::size_t>(std::max(0L, limit + 1)), -100.0f);
    for (long d = inner; d <= limit; ++d) mirrored[static_cast<std::size_t>(d)] = std::min(over(k - d), over(k + d));
    long side = 0, gap = 0;
    for (long d = inner + half; d + half <= limit; ++d) {
      tmp.assign(mirrored.begin() + (d - half), mirrored.begin() + (d + half + 1));
      std::nth_element(tmp.begin(), tmp.begin() + half, tmp.end());
      if (tmp[static_cast<std::size_t>(half)] > cfg_.wideThresholdDb) {
        side = d + half;
        gap = 0;
      } else if (++gap > bridge) {
        break;
      }
    }
    // The tests: wide enough, alike in level, and moving together.
    int verdict = -1;  // -1 failed, 0 cannot tell, 1 passed
    if (side >= minSide) {
      double lo = 0, hi = 0;
      for (long d = inner; d <= side; ++d) lo += over(k - d), hi += over(k + d);
      const double cnt = static_cast<double>(side - inner + 1);
      if (std::fabs(lo - hi) / cnt <= cfg_.amSideDiffDb && level(k - side, k - inner, lower) && level(k + inner, k + side, upper)) {
        bool flat = false;
        const double whole = correlation(lower, upper, flat);
        if (flat) {
          verdict = 0;
        } else if (whole >= cfg_.amCorrelation) {
          // Not the whole band rising and falling (fading over the band,
          // static crashes, a crowd of Morse stations that all key up and
          // down with the band's propagation): the bands just outside the
          // station, as wide as a sideband (up to 1.5 kHz), move with its
          // sidebands much less than they move with each other. (Measured on
          // the user's 80 m Morse recording: a strong Morse station among
          // others passed with 0.65-0.9.)
          const long gapB = std::max(1L, std::lround(300.0 / bin));
          const long wOut = std::min(side - inner, std::lround(1500.0 / bin));
          std::vector<double> outLo, outHi;
          double outside = -1;
          if (k - side - gapB - wOut >= guard && level(k - side - gapB - wOut, k - side - gapB, outLo)) {
            bool f = false;
            outside = std::max(outside, correlation(lower, outLo, f));
          }
          if (k + side + gapB + wOut < n - guard && level(k + side + gapB, k + side + gapB + wOut, outHi)) {
            bool f = false;
            outside = std::max(outside, correlation(upper, outHi, f));
          }
          verdict = -1;
          if (outside <= whole - 0.3) {
            // And piece by piece: three mirrored thirds of the sidebands.
            int alike = 0, pieces = 0;
            for (int p = 0; p < 3; ++p) {
              const long d1 = inner + (side - inner) * p / 3, d2 = inner + (side - inner) * (p + 1) / 3;
              if (!level(k - d2, k - d1, lower) || !level(k + d1, k + d2, upper)) continue;
              bool f = false;
              const double r = correlation(lower, upper, f);
              ++pieces;
              if (r >= cfg_.amCorrelation - 0.1) ++alike;
            }
            verdict = pieces >= 2 && alike >= pieces - 1 ? 1 : -1;
          }
        }
      }
    }
    // The station it continues (its carrier within 3 bins).
    AmStation st;
    for (std::size_t j = 0; j < amStations_.size(); ++j)
      if (!kept[j] && std::fabs(amStations_[j].carrier - c) <= 3.0) {
        st = amStations_[j];
        kept[j] = true;
        break;
      }
    st.carrier = c;
    st.absent = 0;
    if (verdict > 0) {
      ++st.passes;
      st.side = static_cast<std::size_t>(side);
    } else if (verdict < 0) {
      st.passes = 0;
    }
    const double evalSeconds = static_cast<double>(kSlowEvery) * cfg_.frameSeconds;
    if (st.passes >= std::max(1, static_cast<int>(std::lround(cfg_.acceptSeconds / evalSeconds)))) st.accepted = true;
    // (An accepted station is followed over its sidebands' extent, but not
    // past the next station's half once that has lasted 10 s: a tone in the
    // programme, without its mirror for a moment, would otherwise cut the
    // station down until it next passed. A strong tone of a second stays a
    // line in the slow average for several seconds.)
    const int capEvals = std::max(1, static_cast<int>(std::lround(10.0 / evalSeconds)));
    if (limit >= 0 && static_cast<std::size_t>(limit) < st.side) {
      ++st.capped;
    } else {
      st.capped = 0;
    }
    st.extent = st.capped >= capEvals ? static_cast<std::size_t>(std::max(0L, limit)) : st.side;
    if (st.accepted || st.passes > 0) next.push_back(st);
  }
  // Accepted stations whose carrier is not found now: kept a while (a fade).
  const double evalSeconds = static_cast<double>(kSlowEvery) * cfg_.frameSeconds;
  const int holdEvals = std::max(1, static_cast<int>(std::lround(cfg_.holdSeconds / evalSeconds)));
  for (std::size_t j = 0; j < amStations_.size(); ++j) {
    if (kept[j] || !amStations_[j].accepted) continue;
    AmStation o = amStations_[j];
    if (++o.absent > holdEvals) continue;
    next.push_back(o);
  }
  amStations_.swap(next);
}

// Every accepted AM station whose carrier is seen now is one segment, its
// carrier and both sidebands, taking in the segments mostly inside it and
// cutting the others back to outside it.
void Detector::addAmSegments() {
  for (const AmStation& st : amStations_) {
    if (!st.accepted || st.absent > 0 || st.extent == 0) continue;
    const double c = st.carrier, w = static_cast<double>(st.extent);
    if (c - w < 0 || c + w >= static_cast<double>(bins_)) continue;
    const std::size_t lo = static_cast<std::size_t>(std::lround(c - w)), hi = static_cast<std::size_t>(std::lround(c + w));
    std::vector<Segment> keep;
    for (const Segment& s : segments_) {
      const std::size_t a = std::max(s.lo, lo), b = std::min(s.hi, hi);
      if (b < a) {
        keep.push_back(s);
        continue;
      }
      if (2 * (b - a + 1) >= s.hi - s.lo + 1) continue;  // mostly inside: taken in
      // Cut back to its larger part outside.
      const std::size_t below = s.lo < lo ? lo - s.lo : 0, aboveN = s.hi > hi ? s.hi - hi : 0;
      if (std::max(below, aboveN) < 2) continue;
      Segment t = below >= aboveN ? makeSegment(s.lo, lo - 1) : makeSegment(hi + 1, s.hi);
      t.region = s.region;
      if (s.carrierBin >= static_cast<double>(t.lo) && s.carrierBin <= static_cast<double>(t.hi)) {
        t.carrierBin = s.carrierBin;  // (another station's, cut back where they meet)
        t.centreBin = s.carrierBin;
      }
      keep.push_back(t);
    }
    Segment am = makeSegment(lo, hi);
    am.region = true;
    am.carrierBin = c;
    am.centreBin = c;
    keep.push_back(am);
    segments_.swap(keep);
  }
}

void Detector::setWideSignals(const std::vector<WideSignal>& signals) {
  std::vector<WideBand> next;
  const double first = centre_ - 0.5 * static_cast<double>(bins_) * binHz();
  for (const WideSignal& s : signals) {
    WideBand w;
    for (const WideBand& o : wide_)
      if (o.s.id == s.id) w = o;
    w.s = s;
    const double lo = std::max(0.0, std::floor((s.loHz - first) / binHz()));
    const double hi = std::min(static_cast<double>(bins_ - 1), std::ceil((s.hiHz - first) / binHz()));
    if (hi < lo + (s.kind == WideSignal::Kind::Telegraph ? 1.0 * kSlowBlock : s.channel() ? 4.0 * kSlowBlock : 64.0)) continue;
    w.lo = static_cast<std::size_t>(lo);
    w.hi = static_cast<std::size_t>(hi);
    next.push_back(w);
  }
  wide_.swap(next);
}

// Of each wide signal in this frame: is it on the air, and from where to
// where its body goes.
void Detector::measureWide(double utc) {
  for (WideBand& w : wide_) {
    const bool was = w.present;
    w.bodyLo = w.lo;
    w.bodyHi = w.hi;
    const std::size_t n = (w.hi - w.lo + 1) / kSlowBlock;
    // Its power over the floor, in cells; the usual one's (the 70th
    // percentile: neither a station on top of it nor a notch in it counts).
    std::vector<float> over(n);
    for (std::size_t c = 0; c < n; ++c) {
      double p = 0, f = 0;
      for (std::size_t k = w.lo + c * kSlowBlock; k < w.lo + (c + 1) * kSlowBlock; ++k) p += fromDb(db_[k]), f += fromDb(floorSmooth_[k]);
      over[c] = static_cast<float>(p / std::max(f, 1e-30) - 1.0);
    }
    std::vector<float> sorted = over;
    const auto at = sorted.begin() + static_cast<std::ptrdiff_t>(std::min(n - 1, w.voice() ? n * 17 / 20 : n * 7 / 10));
    std::nth_element(sorted.begin(), at, sorted.end());
    const double now = w.now = std::max(0.0f, *at);
    // A hopping radar leaves from one frame to the next; the finder sees it
    // a second or two later. (One too faint for its power to tell is there
    // while the finder says so; a strong one is, however deep it fades,
    // while its power is twice the noise's.)
    if (w.usual < 0) w.usual = now;
    w.present = w.usual < 0.3 || now >= std::min(0.2 * w.usual, 1.0);
    if (w.voice()) {
      // Between words there is nothing: it goes on for a moment. A faint
      // one is there while the finder hears it.
      const bool power = now >= std::max(0.3, std::min(0.2 * w.usual, 1.0)) || utc - w.s.heardUtc < 1.5;
      if (power) w.powerUtc = utc;
      w.quiet = !power;
      w.present = utc - w.powerUtc < kVoiceGapSeconds;
    } else if (w.telegraph()) {
      // (One known from before is not there until something is.)
      const bool power = now >= std::max(0.5, std::min(0.2 * w.usual, 1.0)) || utc - w.s.heardUtc < kTelegraphHeardSeconds;
      if (power) w.powerUtc = utc;
      w.quiet = !power;
      w.present = utc - w.powerUtc < kVoiceGapSeconds;
    }
    if (!w.present) continue;
    if (!was) w.presentSince = utc;
    w.usual += 0.1 * (now - w.usual);
    if (now < 2.0 || w.channel()) continue;
    const float least = std::max(1.0f, static_cast<float>(0.1 * now));
    auto mean = [&](std::size_t c) {
      const std::size_t x = c >= 2 ? c - 2 : 0, y = std::min(n - 1, c + 2);
      float v = 0;
      for (std::size_t k = x; k <= y; ++k) v += over[k] / static_cast<float>(y - x + 1);
      return v;
    };
    std::size_t a = 0, b = n - 1;
    while (a + 8 < b && mean(a) < least) ++a;
    while (b > a + 8 && mean(b) < least) --b;
    w.bodyLo = w.lo + a * kSlowBlock;
    w.bodyHi = std::min(w.hi, w.lo + (b + 1) * kSlowBlock - 1);
  }
}

// The level a wide signal has at each place: the 30th percentile of the
// cells (of kSlowBlock bins) below it, and of those above it, the higher of
// the two. In its body of up to 4.5 kHz either side: a modem on top of it
// stands out of both, its own edges of neither. In its skirts, where the
// level falls fast, of 1.5 kHz.
void Detector::raiseInWide(const std::vector<float>& db, std::vector<float>& floor, float margin) const {
  std::vector<float> cell, side;
  for (const WideBand& w : wide_) {
    if (!w.present || w.channel()) continue;
    const std::size_t n = (w.hi - w.lo + 1) / kSlowBlock;
    cell.resize(n);
    for (std::size_t c = 0; c < n; ++c) {
      double p = 0;
      for (std::size_t k = w.lo + c * kSlowBlock; k < w.lo + (c + 1) * kSlowBlock; ++k) p += fromDb(db[k]);
      cell[c] = toDb(p / static_cast<double>(kSlowBlock));
    }
    const std::size_t a = (w.bodyLo - w.lo) / kSlowBlock, b = std::min(n - 1, (w.bodyHi - w.lo) / kSlowBlock);
    const std::size_t body = std::max<std::size_t>(8, static_cast<std::size_t>(4500.0 / binHz()) / kSlowBlock);
    const std::size_t skirt = std::max<std::size_t>(6, static_cast<std::size_t>(1500.0 / binHz()) / kSlowBlock);
    auto low = [&](std::size_t from, std::size_t to) {  // of cells [from, to)
      if (to < from + 4) return -1e9f;
      side.assign(cell.begin() + static_cast<std::ptrdiff_t>(from), cell.begin() + static_cast<std::ptrdiff_t>(to));
      const auto k = side.begin() + static_cast<std::ptrdiff_t>(side.size() * 3 / 10);
      std::nth_element(side.begin(), k, side.end());
      return *k;
    };
    for (std::size_t c = 0; c < n; ++c) {
      const bool in = c >= a && c <= b;
      const std::size_t reach = in ? body : skirt, first = in ? a : 0, end = in ? b + 1 : n;
      const float own = std::max(low(std::max(first, c >= reach ? c - reach : 0), c), low(c + 1, std::min(end, c + 1 + reach)));
      const std::size_t last = c + 1 == n ? w.hi : w.lo + (c + 1) * kSlowBlock - 1;
      for (std::size_t i = w.lo + c * kSlowBlock; i <= last; ++i) floor[i] = std::max(floor[i], own) + margin;
    }
  }
}

// Every wide signal on the air in this frame is one segment, over the noise
// either side of it; what stands out of it (findSegments) stays its own.
void Detector::addWideSegments() {
  addModemSegments();
  for (const WideBand& w : wide_) {
    if (!w.present || w.channel()) continue;
    Segment g = makeSegment(w.bodyLo, w.bodyHi, floorSmooth_);
    g.region = true;
    g.wide = w.s.id;
    segments_.push_back(g);
  }
}

// Every serial modem, voice and telegraph on the air in this frame is one
// segment: what was found inside it is part of it, but for a line far above a
// modem's own level; of what reaches beyond it (neighbours joined with it),
// the larger part outside is left. Not inside an AM station.
void Detector::addModemSegments() {
  struct Band {
    const WideBand* w;
    std::size_t lo, hi, from, to;
    bool any;  // something of it was found in this frame
  };
  std::vector<Band> bands;
  for (const WideBand& w : wide_) {
    if (!w.present || !w.channel()) continue;
    bool am = false;
    for (const Segment& g : segments_) am = am || (g.carrierBin >= 0 && g.lo < w.hi && g.hi > w.lo);
    if (!am) bands.push_back({&w, w.lo, w.hi, w.lo, w.hi, false});
  }
  if (bands.empty()) return;
  std::sort(bands.begin(), bands.end(), [](const Band& x, const Band& y) { return x.lo < y.lo; });
  // With a little beyond the edge: a line there, a strong one's skirt.
  auto little = [&](const WideBand& w) {
    return std::max<std::size_t>(2, static_cast<std::size_t>((w.telegraph() ? 75.0 : w.voice() ? 150.0 : 300.0) / binHz()));
  };
  const std::size_t line = std::max<std::size_t>(2, static_cast<std::size_t>(250.0 / binHz()));
  std::vector<Segment> keep;
  for (const Segment& g : segments_) {
    // What of it lies outside every modem, the largest piece; and the modem
    // it has most of.
    std::size_t covered = 0, most = 0, pos = g.lo, outLo = 0, outN = 0;
    Band* in = nullptr;
    bool mostOfOne = false;
    for (Band& b : bands) {
      const std::size_t lo = std::max(g.lo, b.lo), hi = std::min(g.hi, b.hi);
      if (hi < lo) continue;
      if (lo > pos && lo - pos > outN) outLo = pos, outN = lo - pos;
      pos = std::max(pos, hi + 1);
      covered += hi - lo + 1;
      mostOfOne = mostOfOne || 2 * (hi - lo + 1) >= b.hi - b.lo + 1;
      if (hi - lo + 1 > most) most = hi - lo + 1, in = &b;
    }
    if (g.hi + 1 > pos && g.hi + 1 - pos > outN) outLo = pos, outN = g.hi + 1 - pos;
    const std::size_t width = g.hi - g.lo + 1;
    // Beside a telegraph (what of it is outside), within its shift or three
    // times its rate, and 5 dB and more below it: the sidebands of its keying
    // (a NAVTEX 36 dB over the noise was read from them too, again and again).
    // Beside a voice, 10 dB below: what is
    // left of the other sideband, on its dial and up to 450 Hz beyond (read
    // as Morse it was, on a user's 80 m recording), and its splatter.
    if (outN > 0 || !in) {
      const std::size_t a = in ? outLo : g.lo, z = in ? outLo + outN - 1 : g.hi;
      bool sideband = false;
      for (Band& b : bands) {
        if (!b.w->telegraph() && !b.w->voice()) continue;
        double under = std::max({150.0, b.w->s.shiftHz, 3.0 * b.w->s.baud}), above = under, share = 0.3;
        if (b.w->voice()) under = b.w->s.side == 'U' ? 600.0 : 300.0, above = b.w->s.side == 'L' ? 600.0 : 300.0, share = 0.1;
        else if (a + static_cast<std::size_t>(under / binHz()) < b.lo || z > b.hi + static_cast<std::size_t>(above / binHz()))
          under = above = std::max(under, 7.0 * b.w->s.baud), share = 0.02;  // (further out, the fainter ones of a strong one)
        if (a + static_cast<std::size_t>(under / binHz()) < b.lo || z > b.hi + static_cast<std::size_t>(above / binHz())) continue;
        double own = 0, its = 0;
        for (std::size_t k = a; k <= z; ++k) own = std::max(own, fromDb(db_[k]));
        for (std::size_t k = b.lo; k <= b.hi; ++k) its = std::max(its, fromDb(db_[k]));
        if (own < share * its) sideband = true, b.any = b.any || b.w->telegraph();
      }
      if (sideband) {
        if (in) in->any = true;
        continue;
      }
    }
    // (Of what stands out in this frame, a burst of a neighbour's overlaps
    // the modem's edge: whole, or its decoders get it off its middle.)
    if (!in || ((g.region ? 3 : 2) * covered < width && !mostOfOne)) {
      keep.push_back(g);
      continue;
    }
    if (width <= line && outN == 0 && in->w->s.kind == WideSignal::Kind::Modem) {
      // Its power in the 125 Hz about its peak, against the modem's.
      std::size_t peak = g.lo;
      for (std::size_t k = g.lo; k <= g.hi; ++k)
        if (db_[k] > db_[peak]) peak = k;
      const std::size_t a = std::max(in->lo, peak >= kSlowBlock / 2 ? peak - kSlowBlock / 2 : 0), b = std::min(in->hi, a + kSlowBlock - 1);
      double p = 0, f = 0;
      for (std::size_t k = a; k <= b; ++k) p += fromDb(db_[k]), f += fromDb(floorSmooth_[k]);
      if (p / std::max(f, 1e-30) > fromDb(cfg_.modemLineDb) * (in->w->now + 1.0)) {
        keep.push_back(g);
        continue;
      }
    }
    in->any = true;
    if (outN <= little(*in->w)) {
      in->from = std::min(in->from, g.lo);
      in->to = std::max(in->to, g.hi);
      continue;
    }
    // (The skirt of a strong one is no neighbour: 20 dB and more below it.)
    auto mean = [&](std::size_t a, std::size_t b) {
      double p = 0;
      for (std::size_t k = a; k <= b; ++k) p += fromDb(db_[k]);
      return p / static_cast<double>(b - a + 1);
    };
    if (mean(outLo, outLo + outN - 1) < 0.01 * mean(in->lo, in->hi)) continue;
    Segment rest = makeSegment(outLo, outLo + outN - 1);
    if (rest.snrDb <= kAtFloorDb) continue;  // (nothing there in this frame)
    rest.region = g.region;
    keep.push_back(rest);
  }
  segments_.swap(keep);
  for (const Band& b : bands) {
    if (b.w->quiet && !b.any) continue;  // (between a voice's words)
    Segment g = makeSegment(b.from, b.to);
    g.region = true;
    g.wide = b.w->s.id;
    segments_.push_back(g);
  }
}

// Looks for keyed lines on top of the modems on the air (and the slow layer's
// regions): Morse on a frequency that a modem covers.
void Detector::findLines(double utc) {
  if (cfg_.lineDb <= 0) return;
  const double bin = binHz();
  const std::size_t keep = std::max<std::size_t>(8, static_cast<std::size_t>(std::lround(cfg_.lineSeconds / cfg_.frameSeconds)));
  if (lineRows_.size() != keep) {
    lineRows_.assign(keep, {});
    lineUtc_.assign(keep, 0.0);
    lineNext_ = lineCount_ = 0;
  }
  // This frame's bands, each bin against the level beside it.
  std::vector<std::pair<std::size_t, std::size_t>> bands;
  for (const WideBand& w : wide_)
    if (w.present && w.s.kind == WideSignal::Kind::Modem) bands.emplace_back(w.lo, w.hi);
  for (const SlowRegion& r : slowRegions_) {
    if (!r.accepted) continue;
    bool had = false;
    for (const auto& b : bands) had = had || (r.lo <= b.second && r.hi >= b.first);
    if (!had) bands.emplace_back(r.lo, r.hi);
  }
  const std::size_t from = std::max<std::size_t>(2, static_cast<std::size_t>(std::lround(45.0 / bin)));
  const std::size_t to = std::max<std::size_t>(from + 3, static_cast<std::size_t>(std::lround(350.0 / bin)));
  std::vector<LineRow>& row = lineRows_[lineNext_];
  row.clear();
  std::vector<float> side;
  auto median = [&](std::size_t a, std::size_t b) {  // of db_ in [a, b]
    side.assign(db_.begin() + static_cast<std::ptrdiff_t>(a), db_.begin() + static_cast<std::ptrdiff_t>(b) + 1);
    const auto m = side.begin() + static_cast<std::ptrdiff_t>(side.size() / 2);
    std::nth_element(side.begin(), m, side.end());
    return *m;
  };
  for (const auto& [lo, hi] : bands) {
    if (static_cast<double>(hi - lo + 1) * bin < 900.0 || lo < to || hi + to >= bins_) continue;
    // (Beyond its edges too: other lines of it may be there, its band
    // taken too narrow.)
    const std::size_t more = static_cast<std::size_t>(700.0 / bin);
    const std::size_t a = std::max(to, lo > more ? lo - more : 0), b = std::min(bins_ - to - 1, hi + more);
    LineRow r;
    r.lo = a;
    r.inLo = lo;
    r.inHi = hi;
    r.over.resize(b - a + 1);
    for (std::size_t k = a; k <= b; ++k) r.over[k - a] = db_[k] - std::max(median(k - to, k - from), median(k + from, k + to));
    row.push_back(std::move(r));
  }
  lineUtc_[lineNext_] = utc;
  lineNext_ = (lineNext_ + 1) % keep;
  lineCount_ = std::min(lineCount_ + 1, keep);
  lines_.erase(std::remove_if(lines_.begin(), lines_.end(), [&](const KeyedLine& l) { return utc - l.lastUtc > kLineKeepSeconds; }),
               lines_.end());
  if (frames_ % kSlowEvery != 0 || row.empty()) return;

  // Every bin's last frames, oldest first; a bin of a band that was not
  // there in a frame has none.
  auto history = [&](std::size_t k, std::size_t frames, std::vector<float>& out, std::vector<double>* times) {
    out.clear();
    if (times) times->clear();
    for (std::size_t i = frames; i-- > 0;) {
      const std::size_t at = (lineNext_ + keep - 1 - i) % keep;
      for (const LineRow& r : lineRows_[at])
        if (k >= r.lo && k < r.lo + r.over.size()) {
          out.push_back(r.over[k - r.lo]);
          if (times) times->push_back(lineUtc_[at]);
          break;
        }
    }
  };
  lineTries_.erase(std::remove_if(lineTries_.begin(), lineTries_.end(), [&](const LineTry& x) { return x.frame + kSlowEvery < frames_; }), lineTries_.end());
  struct Found {
    long bin;
    float strong;
    double since;
    std::vector<float> power;  // in each frame, its peak's 1
    bool keyed;
  };
  std::vector<float> h, sorted;
  std::vector<double> times;
  for (const LineRow& r : row) {
    std::vector<Found> found;
    std::vector<std::pair<long, float>> standing;  // every bin that stands out, and how far
    for (std::size_t i = 0; i < r.over.size(); ++i) {
      const std::size_t k = r.lo + i;
      // One 5 dB stronger than needed is believed after half the time.
      for (const bool half : {false, true}) {
        const std::size_t frames = half ? keep / 2 : keep;
        if (lineCount_ < frames) continue;
        history(k, frames, h, &times);
        if (h.size() < frames) continue;
        sorted = h;
        const auto q = sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() * 3 / 4);
        std::nth_element(sorted.begin(), q, sorted.end());
        const float strong = *q;
        if (half == (lineCount_ < keep) && strong >= cfg_.lineDb - 1.5) standing.emplace_back(static_cast<long>(k), strong);
        if (k < r.inLo || k > r.inHi || strong < cfg_.lineDb + (half ? 5.0 : 0.0)) continue;
        // On in half the frames at least (Morse's marks and the spaces
        // inside its characters), and keyed: it leaves the level of its
        // marks and comes back, three times. (A carrier of someone's stays;
        // a fading one leaves it slowly, once.)
        std::size_t on = 0;
        int leaves = 0;
        bool up = false;
        for (float v : h) {
          if (v > 6.0f) ++on;
          if (v > strong - 4.0f) up = true;
          else if (up && v < strong - 8.0f) ++leaves, up = false;
        }
        if (2 * on < h.size()) continue;
        // (One that is not may be the other tone of one that seems so: below.)
        Found f{static_cast<long>(k), strong, times.front(), {}, leaves >= 3};
        bool begun = false;
        for (std::size_t j = 0; j < h.size(); ++j) {
          f.power.push_back(static_cast<float>(std::min(2.0, fromDb(h[j] - strong))));
          if (!begun && h[j] > std::max(8.0f, strong - 9.0f)) begun = true, f.since = times[j];
        }
        found.push_back(std::move(f));
        break;
      }
    }
    // Of neighbouring bins, the strongest (its key clicks and the window's
    // skirts are the others).
    std::sort(found.begin(), found.end(), [](const Found& x, const Found& y) { return x.strong > y.strong; });
    std::vector<Found> peaks;
    for (Found& f : found) {
      bool near = false;
      for (const Found& p : peaks) {
        const double off = std::fabs(static_cast<double>(p.bin - f.bin)) * bin;
        // (Clicks of a strong one reach further, weaker.)
        near = near || off < 60.0 || (off < 250.0 && f.strong < p.strong - 8.0f);
      }
      if (!near) peaks.push_back(std::move(f));
    }
    // Two of which one is weaker whenever the other is stronger are the
    // tones of an FSK signal (several symbols fit in a frame, so that both
    // are there in most), and many at once are a modem's own.
    if (peaks.size() > 3) continue;
    // A modem of a few lines, keyed in a pattern of its own: two others at
    // least stand out with each. (On the user's recordings one with lines 160
    // and 320 Hz apart, on 6446, 8314, 4232 and 8589 kHz, its pattern 5.9 s
    // long, was read as T and 0; the Morse on a modem stood alone.) Not the
    // clicks of a much stronger one.
    auto others = [&](const Found& f) {
      int count = 0;
      for (std::size_t i = 0; i < standing.size(); ++i) {
        const auto& [k, strong] = standing[i];
        bool top = std::fabs(static_cast<double>(k - f.bin)) * bin >= 100.0 && strong > f.strong - 15.0f && strong >= cfg_.lineDb - 0.5 &&
                   k >= static_cast<long>(r.inLo) && k <= static_cast<long>(r.inHi);
        for (std::size_t j = 0; j < standing.size() && top; ++j)
          if (j != i && std::fabs(static_cast<double>(standing[j].first - k)) * bin < 60.0 &&
              (standing[j].second > strong || (standing[j].second == strong && j < i)))
            top = false;
        count += top;
      }
      return count;
    };
    std::vector<char> tone(peaks.size(), 0);
    for (std::size_t a = 0; a < peaks.size(); ++a)
      for (std::size_t b = a + 1; b < peaks.size(); ++b) {
        const std::vector<float>&x = peaks[a].power, &y = peaks[b].power;
        const std::size_t n = std::min(x.size(), y.size());
        double sx = 0, sy = 0, sxx = 0, syy = 0, sxy = 0;
        for (std::size_t j = 1; j <= n; ++j) {
          const double u = x[x.size() - j], v = y[y.size() - j];
          sx += u, sy += v, sxx += u * u, syy += v * v, sxy += u * v;
        }
        const double m = static_cast<double>(n), den = std::sqrt(std::max(0.0, (m * sxx - sx * sx) * (m * syy - sy * sy)));
        if (den > 0 && (m * sxy - sx * sy) / den < -0.5) tone[a] = tone[b] = 1;
      }
    for (std::size_t a = 0; a < peaks.size(); ++a) {
      const Found& f = peaks[a];
      KeyedLine* old = nullptr;
      for (KeyedLine& l : lines_)
        if (std::fabs(static_cast<double>(l.bin - f.bin)) * bin <= 40.0) old = &l;
      // Or one other line keyed with it, not much weaker (its clicks are): on
      // the user's recordings that modem's lines rise and fall together
      // (correlation 0.5 to 0.94 over 6 s); Morse with what is beside it, no.
      auto together = [&] {
        const std::size_t frames = std::min(keep, lineCount_);
        std::vector<float> mine, its;
        history(static_cast<std::size_t>(f.bin), frames, mine, nullptr);
        for (const auto& [k, strong] : standing) {
          if (std::fabs(static_cast<double>(k - f.bin)) * bin < 100.0 || strong < f.strong - 10.0f) continue;
          history(static_cast<std::size_t>(k), frames, its, nullptr);
          if (its.size() != mine.size() || mine.empty()) continue;
          double sx = 0, sy = 0, sxx = 0, syy = 0, sxy = 0;
          for (std::size_t j = 0; j < mine.size(); ++j) {
            const double u = mine[j], v = its[j];
            sx += u, sy += v, sxx += u * u, syy += v * v, sxy += u * v;
          }
          const double m = static_cast<double>(mine.size()), den = std::sqrt(std::max(0.0, (m * sxx - sx * sx) * (m * syy - sy * sy)));
          if (den > 0 && (m * sxy - sx * sy) / den >= 0.5) return true;
        }
        return false;
      };
      const bool own = tone[a] || others(f) >= 2 || together();
      if (own) {
        // Also one taken before, while the modem's other lines were in a
        // fade: it is given up, and none is taken near it for a while.
        if (old && ++old->strikes >= 2) {
          notLines_.emplace_back(old->bin, utc + kNotLineSeconds);
          lines_.erase(lines_.begin() + (old - lines_.data()));
        }
        continue;
      }
      if (old) old->strikes = 0;
      if (!peaks[a].keyed) continue;
      bool known = false;
      for (const auto& [k, until] : notLines_) known = known || (utc < until && std::fabs(static_cast<double>(k - f.bin)) * bin <= 700.0);
      if (known && !old) continue;
      if (old) {
        old->bin = f.bin;
        old->strong = f.strong;
        old->lastUtc = utc;
      } else {
        // A weak one three times in a row: of a modem's lines, coming up, one
        // may stand out a moment before the others do.
        if (f.strong < cfg_.lineDb + 5.0) {
          LineTry* tried = nullptr;
          for (LineTry& x : lineTries_)
            if (x.frame + kSlowEvery == frames_ && std::fabs(static_cast<double>(x.bin - f.bin)) * bin <= 40.0) tried = &x;
          if (!tried) {
            lineTries_.push_back({f.bin, 0, 0});
            tried = &lineTries_.back();
          }
          tried->bin = f.bin;
          tried->frame = frames_;
          if (++tried->passes < 3) continue;
        }
        lines_.push_back({nextLine_++, f.bin, f.strong, f.since, utc, {}});
      }
    }
  }
}

// Every keyed line with a mark in this frame is one segment, over the
// modem's level beside it. What the threshold found there in a piece is it.
void Detector::addLineSegments(double utc) {
  if (lines_.empty()) return;
  lineLevel_ = level_;
  const std::vector<LineRow>& row = lineRows_[(lineNext_ + lineRows_.size() - 1) % lineRows_.size()];
  const std::size_t narrow = static_cast<std::size_t>(kLineMaxHz / binHz());
  for (KeyedLine& l : lines_) {
    const LineRow* r = nullptr;
    for (const LineRow& x : row)
      if (l.bin >= static_cast<long>(x.lo) + 4 && l.bin + 4 < static_cast<long>(x.lo + x.over.size())) r = &x;
    if (!r) continue;  // (the modem has gone: the station is seen without it)
    // (Beside its strongest bin the line may reach the end of what was measured.)
    auto over = [&](long k) {
      const long i = k - static_cast<long>(r->lo);
      return i >= 0 && i < static_cast<long>(r->over.size()) ? r->over[static_cast<std::size_t>(i)] : 0.0f;
    };
    long peak = l.bin;
    for (long k = l.bin - 1; k <= l.bin + 1; ++k)
      if (over(k) > over(peak)) peak = k;
    const float least = std::max(8.0f, l.strong - 12.0f);
    const bool mark = over(peak) > least;
    l.marks.push_back(mark);
    if (l.marks.size() > kLineMarkFrames) l.marks.erase(l.marks.begin());
    if (!mark || std::count(l.marks.begin(), l.marks.end(), 1) < std::min<long>(kLineMarks, static_cast<long>(l.marks.size()))) continue;
    l.lastUtc = utc;
    long lo = peak, hi = peak;
    while (lo > peak - 4 && over(lo - 1) > 5.0f) --lo;
    while (hi < peak + 4 && over(hi + 1) > 5.0f) ++hi;
    if (lo == hi) --lo, ++hi;
    for (long k = lo; k <= hi; ++k) lineLevel_[static_cast<std::size_t>(k)] = db_[static_cast<std::size_t>(k)] - over(k);
    const std::size_t a = static_cast<std::size_t>(lo), b = static_cast<std::size_t>(hi);
    segments_.erase(std::remove_if(segments_.begin(), segments_.end(),
                                   [&](const Segment& g) { return !g.wide && !g.line && g.hi - g.lo + 1 <= narrow && g.lo <= b + 2 && g.hi + 2 >= a; }),
                    segments_.end());
    Segment g = makeSegment(a, b, lineLevel_);
    g.line = l.id;
    segments_.push_back(g);
  }
  std::sort(segments_.begin(), segments_.end(), [](const Segment& x, const Segment& y) { return x.lo < y.lo; });
}

// The power above the floor in each bin of a segment, added to the
// emission's spectrum (summed over its life).
void Detector::addPower(Track& tr, const Segment& g) const {
  bool broad = false;
  for (const WideBand& w : wide_) broad = broad || (g.wide && w.s.id == g.wide && !w.channel());
  const std::vector<float>& floor = broad ? floorSmooth_ : g.line ? lineLevel_ : level_;
  for (std::size_t k = g.lo; k <= g.hi; ++k) {
    const double ex = fromDb(db_[k]) - fromDb(floor[k]);
    if (ex > 0) tr.power[static_cast<long>(k)] += ex;
  }
}

// Occupied band: from the emission's summed spectrum, the band with 0.5 %
// of the power below it and 0.5 % above (the ITU-R SM.328 definition).
void Detector::updateOccupied(Track& tr) const {
  double total = 0;
  for (const auto& [k, v] : tr.power) total += v;
  if (total <= 0) return;
  double acc = 0;
  bool loSet = false;
  for (const auto& [k, v] : tr.power) {
    if (!loSet && acc + v >= 0.005 * total) {
      tr.e.occLoHz = binToHz(static_cast<double>(k) - 0.5);
      loSet = true;
    }
    acc += v;
    if (acc >= 0.995 * total) {
      tr.e.occHiHz = binToHz(static_cast<double>(k) + 0.5);
      break;
    }
  }
}

// The track that follows wide signal `id`: its own; or that of one gone
// from the air that was the same (kind, period, band): a radar that works a
// few seconds a minute, back again; a serial modem's, the one that followed
// it before the finder was sure of it. -1: none.
int Detector::wideTrack(uint64_t id) {
  for (std::size_t t = 0; t < tracks_.size(); ++t)
    if (tracks_[t].e.wide.id == id) return static_cast<int>(t);
  const WideSignal* s = nullptr;
  double from = 0;
  auto listed = [&](uint64_t k) {
    for (const WideBand& w : wide_)
      if (w.s.id == k) return true;
    return false;
  };
  for (const WideBand& w : wide_)
    if (w.s.id == id) s = &w.s, from = w.partsFrom();
  if (!s || s->kind == WideSignal::Kind::Unknown) return -1;
  for (std::size_t t = 0; t < tracks_.size(); ++t) {
    const WideSignal& o = tracks_[t].e.wide;
    if (!o.id || o.kind != s->kind || std::fabs(o.periodMs - s->periodMs) > 0.005 * s->periodMs || listed(o.id)) continue;
    const double both = std::min(o.hiHz, s->hiHz) - std::max(o.loHz, s->loHz);
    if (both > 0.6 * std::min(o.hiHz - o.loHz, s->hiHz - s->loHz)) {
      tracks_[t].e.wide = *s;
      return static_cast<int>(t);
    }
  }
  if (s->channel()) {
    const double width = s->hiHz - s->loHz;
    double best = 0.6 * width;
    int at = -1;
    for (std::size_t t = 0; t < tracks_.size(); ++t) {
      const Emission& e = tracks_[t].e;
      // (A strong telegraph's keying sidebands are seen with it.)
      const double most = 1.6 * width + (s->kind == WideSignal::Kind::Telegraph ? 400.0 : 0.0);
      if (e.wide.id || e.carrierHz > 0 || e.bandwidthHz() > most || e.startUtc < from) continue;
      const double both = std::min(e.hiHz, s->hiHz) - std::max(e.loHz, s->loHz);
      if (both >= best) best = both, at = static_cast<int>(t);
    }
    if (at >= 0) tracks_[static_cast<std::size_t>(at)].e.wide = *s;
    return at;
  }
  return -1;
}

// The track that follows the keyed line of segment `g`: its own; or the
// narrow one already at its frequency (the station was seen in pieces before
// the line was found, or is one found again after a long pause). -1: none.
int Detector::lineTrack(const Segment& g) const {
  for (std::size_t t = 0; t < tracks_.size(); ++t)
    if (tracks_[t].line == g.line) return static_cast<int>(t);
  const double hz = binToHz(g.centreBin);
  double best = 60.0;
  int at = -1;
  for (std::size_t t = 0; t < tracks_.size(); ++t) {
    const Track& x = tracks_[t];
    if (x.e.wide.id || x.e.carrierHz > 0 || x.e.bandwidthHz() > kLineMaxHz) continue;
    bool other = false;
    for (const KeyedLine& l : lines_) other = other || (x.line && l.id == x.line);
    const double off = std::fabs(x.e.centreHz - hz);
    if (!other && off < best) best = off, at = static_cast<int>(t);
  }
  return at;
}

void Detector::track(double utc) {
  const double bin = binHz();
  const double margin = 2 * bin;
  std::vector<int> owner(segments_.size(), -1);
  // A keyed station held through a pause (unseen for longer than the usual
  // hold) takes back only its own keying: nothing much wider than itself,
  // and it is merged with nothing (a burst across the band would otherwise
  // carry it, and every station held near it, into one wide emission).
  auto dormant = [&](const Track& tr) { return tr.e.confirmed && utc - tr.lastSeen > cfg_.holdSeconds; };
  // A band this wide over an emission on the air for a while is a burst
  // over it (a 3G ALE burst over a Morse station), not the emission grown:
  // its own emission, so that its decoders run and the station's go on.
  auto burstOver = [&](double width, const Track& tr) {
    return cfg_.burstSeconds > 0 && tr.e.confirmed && utc - tr.e.startUtc >= cfg_.burstAfterSeconds &&
           width >= cfg_.burstMinHz &&
           width >= cfg_.burstRatio * (tr.e.occupiedHz() > 0 ? std::min(tr.e.occupiedHz(), tr.e.bandwidthHz()) : tr.e.bandwidthHz());
  };
  // Whether a wide signal's own segment is in this frame. (A serial modem's
  // emission without it, in a fade or lost to the finder, goes on with what
  // is seen of it, if that is a good part of its band; not with a line in
  // it, which may be anyone's.)
  auto followed = [&](uint64_t id) {
    for (const Segment& g : segments_)
      if (g.wide == id) return true;
    return false;
  };
  // Each segment goes to the track it overlaps most. Only tracks that can
  // overlap it are tried (found by their lower edges, sorted), in the order
  // of tracks_ (so that ties go as they always did): on a busy band there
  // are a thousand of each, and trying every pair took most of the
  // detector's time.
  {
    std::vector<std::pair<double, int>> byLo(tracks_.size());
    double maxWidth = 0;
    for (std::size_t t = 0; t < tracks_.size(); ++t) {
      byLo[t] = {tracks_[t].e.loHz - margin, static_cast<int>(t)};
      maxWidth = std::max(maxWidth, tracks_[t].e.hiHz - tracks_[t].e.loHz + 2 * margin);
    }
    std::sort(byLo.begin(), byLo.end());
    std::vector<int> near;
    for (std::size_t s = 0; s < segments_.size(); ++s) {
      const double lo = binToHz(static_cast<double>(segments_[s].lo) - 0.5);
      const double hi = binToHz(static_cast<double>(segments_[s].hi) + 0.5);
      if (segments_[s].wide) {
        owner[s] = wideTrack(segments_[s].wide);
        continue;
      }
      if (segments_[s].line) {
        owner[s] = lineTrack(segments_[s]);
        if (owner[s] >= 0) {
          tracks_[static_cast<std::size_t>(owner[s])].line = segments_[s].line;
          tracks_[static_cast<std::size_t>(owner[s])].e.overlaid = true;
        }
        continue;
      }
      // An overlap needs the track's lower edge below `hi` and its upper
      // edge, at most maxWidth above its lower one, above `lo`.
      auto first = std::upper_bound(byLo.begin(), byLo.end(), std::make_pair(lo - maxWidth, -1));
      near.clear();
      for (auto it = first; it != byLo.end() && it->first < hi; ++it) near.push_back(it->second);
      std::sort(near.begin(), near.end());
      double best = 0, bestYoung = 0;
      int young = -1;
      for (int t : near) {
        const Track& cand = tracks_[static_cast<std::size_t>(t)];
        if (cand.e.wide.id) {
          const WideSignal& m = cand.e.wide;
          const double width = m.hiHz - m.loHz, both = std::min(hi, m.hiHz) - std::max(lo, m.loHz);
          if (m.broad() || followed(m.id) || hi - lo > 2.0 * width || both < std::max(0.4 * width, 0.5 * (hi - lo))) continue;
        }
        if (cand.line && hi - lo > kLineMaxHz) continue;  // (the modem, not the station on it)
        if (dormant(cand) && hi - lo > std::max(2.0 * cand.e.bandwidthHz(), cfg_.keyedMaxHz)) continue;
        if (!segments_[s].region && burstOver(hi - lo, cand)) continue;
        const double ov = std::min(hi, tracks_[static_cast<std::size_t>(t)].e.hiHz + margin) -
                          std::max(lo, tracks_[static_cast<std::size_t>(t)].e.loHz - margin);
        if (ov <= 0) continue;
        // A young wide emission (a burst, perhaps) takes a much narrower
        // segment only if nothing else does: after a burst over a station,
        // the station's keying is the station's.
        if (cfg_.burstSeconds > 0 && !cand.region && cand.lastSeen - cand.e.startUtc < cfg_.burstSeconds &&
            cand.e.bandwidthHz() >= cfg_.burstMinHz && (hi - lo) * cfg_.burstRatio <= cand.e.bandwidthHz()) {
          if (ov > bestYoung) bestYoung = ov, young = t;
          continue;
        }
        if (ov > best) {
          best = ov;
          owner[s] = t;
        }
      }
      if (owner[s] < 0) owner[s] = young;
    }
  }
  // Each track's segments, in their order.
  std::vector<std::vector<std::size_t>> segmentsOf(tracks_.size());
  for (std::size_t s = 0; s < segments_.size(); ++s)
    if (owner[s] >= 0) segmentsOf[static_cast<std::size_t>(owner[s])].push_back(s);
  std::vector<bool> absorbed(tracks_.size(), false);
  auto endAsPartOf = [&](std::size_t t, Emission& whole, double since) {
    Track& x = tracks_[t];
    absorbed[t] = true;
    whole.startUtc = std::min(whole.startUtc, std::max(x.e.startUtc, since));
    if (!x.e.confirmed) return;
    x.e.ended = true;
    x.e.endUtc = x.lastSeen;
    x.e.mergedInto = whole.id;
    if (ended_) ended_(x.e);
  };
  // What began with a wide signal before that was found, and still stands
  // out of it: a station in it, if it is what it was; else it was a piece of
  // the signal till now (which ends), and the station begins.
  for (const WideBand& w : wide_) {
    if (!w.present || w.channel()) continue;
    const double lo = binToHz(static_cast<double>(w.lo)), hi = binToHz(static_cast<double>(w.hi));
    if (w.presentSince == utc) {
      for (Track& x : tracks_)
        if (!x.e.wide.id && x.e.centreHz >= lo && x.e.centreHz <= hi && x.e.startUtc >= w.partsFrom()) x.pieceOf = w.s.id;
      continue;
    }
    const int k = wideTrack(w.s.id);
    if (k < 0 || !tracks_[static_cast<std::size_t>(k)].e.confirmed) continue;
    for (std::size_t t = 0; t < tracks_.size(); ++t) {
      Track& x = tracks_[t];
      if (x.pieceOf != w.s.id || segmentsOf[t].empty()) continue;
      x.pieceOf = 0;
      double a = 1e300, b = -1e300;
      for (std::size_t s : segmentsOf[t]) {
        a = std::min(a, binToHz(static_cast<double>(segments_[s].lo) - 0.5));
        b = std::max(b, binToHz(static_cast<double>(segments_[s].hi) + 0.5));
      }
      if (x.e.occupiedHz() <= 1.5 * (b - a) + 100.0 && std::fabs(x.e.centreHz - 0.5 * (a + b)) <= 0.5 * (b - a) + 50.0) continue;
      for (std::size_t s : segmentsOf[t]) owner[s] = -1;
      segmentsOf[t].clear();
      endAsPartOf(t, tracks_[static_cast<std::size_t>(k)].e, w.partsFrom());
    }
  }
  // Combine the segments of each track (an FSK signal can show as several).
  for (std::size_t t = 0; t < tracks_.size(); ++t) {
    double lo = 1e300, hi = -1e300, wsum = 0, wf = 0;
    float peak = -1e9f, snrLin = 0;
    for (std::size_t s : segmentsOf[t]) {
      const Segment& g = segments_[s];
      tracks_[t].region = tracks_[t].region || g.region;
      if (g.carrierBin >= 0) tracks_[t].e.carrierHz = binToHz(g.carrierBin);
      for (const WideBand& w : wide_)
        if (g.wide && w.s.id == g.wide) tracks_[t].e.wide = w.s;  // (as known now: a block named since)
      lo = std::min(lo, binToHz(static_cast<double>(g.lo) - 0.5));
      hi = std::max(hi, binToHz(static_cast<double>(g.hi) + 0.5));
      addPower(tracks_[t], g);
      const double w = fromDb(g.snrDb) * static_cast<double>(g.hi - g.lo + 1);
      wsum += w;
      wf += w * binToHz(g.centreBin);
      peak = std::max(peak, g.peakDb);
      snrLin += static_cast<float>(fromDb(g.snrDb));
    }
    if (wsum <= 0) continue;
    Track& tr = tracks_[t];
    const double centre = wf / wsum;
    const double a = 0.25;
    tr.e.loHz += a * (lo - tr.e.loHz);
    tr.e.hiHz += a * (hi - tr.e.hiHz);
    updateOccupied(tr);
    tr.e.centreHz += a * (centre - tr.e.centreHz);
    tr.e.peakSnrDb = std::max(tr.e.peakSnrDb, peak);
    tr.snrSum += 10.0 * std::log10(snrLin + 1e-30);
    ++tr.e.framesSeen;
    tr.lastSeen = utc;
    tr.aliveWhenSeen = tr.framesAlive + 1;
    const double x = utc - tr.e.startUtc, y = centre - tr.f0;
    tr.st += x;
    tr.sf += y;
    tr.stt += x * x;
    tr.stf += x * y;
    tr.n += 1;
  }
  // Tracks that are one emission are merged; the older (or the reported
  // one) absorbs the younger, which ends if it had been reported:
  //  - tracks that have grown over each other (a wide signal first seen as
  //    separate tones);
  //  - tracks that started together, close in frequency and level (the
  //    tones of an FSK or MFSK signal, the carriers of a multi-carrier
  //    modem), unless one of them has been reported for longer than the
  //    onset window or they lie in a no-group range.
  auto inNoGroup = [&](double hz) {
    for (const auto& r : noGroup_)
      if (hz >= r.first && hz <= r.second) return true;
    return false;
  };
  auto belongTogether = [&](const Track& x, const Track& y) {
    if (x.e.wide.id || y.e.wide.id) return false;  // (below)
    // A keyed line's and the modem's under it never.
    if ((x.line || y.line) && (x.e.bandwidthHz() > kLineMaxHz || y.e.bandwidthHz() > kLineMaxHz)) return false;
    if (dormant(x) || dormant(y)) return false;
    // A burst over an emission stays apart while it has been seen for less
    // than burstSeconds (and for good if it ends sooner).
    auto young = [&](const Track& wide, const Track& narrow) {
      return !wide.region && wide.lastSeen - wide.e.startUtc < cfg_.burstSeconds &&
             wide.e.startUtc - narrow.e.startUtc >= cfg_.burstAfterSeconds &&
             burstOver(wide.e.bandwidthHz(), narrow);
    };
    if (young(x, y) || young(y, x)) return false;
    const Emission& a = x.e;
    const Emission& b = y.e;
    const double ov = std::min(a.hiHz, b.hiHz) - std::max(a.loHz, b.loHz);
    if (ov > 0.5 * std::min(a.bandwidthHz(), b.bandwidthHz())) return true;
    if (a.confirmed && b.confirmed) return false;
    if (std::fabs(a.startUtc - b.startUtc) > cfg_.groupOnsetSeconds) return false;
    if (-ov > cfg_.groupGapHz) return false;  // the gap between them
    const double snrA = x.snrSum / std::max<uint32_t>(1, a.framesSeen);
    const double snrB = y.snrSum / std::max<uint32_t>(1, b.framesSeen);
    if (std::fabs(snrA - snrB) > cfg_.groupMaxSnrDiffDb) return false;
    return !inNoGroup(a.centreHz) && !inNoGroup(b.centreHz);
  };
  for (std::size_t t = 0; t < tracks_.size(); ++t) {
    if (absorbed[t]) continue;
    for (std::size_t u = t + 1; u < tracks_.size(); ++u) {
      if (absorbed[u] || absorbed[t]) continue;
      if (!belongTogether(tracks_[t], tracks_[u])) continue;
      const Emission& a = tracks_[t].e;
      const Emission& b = tracks_[u].e;
      // The reported one survives; else the older.
      const bool keepT = a.confirmed != b.confirmed ? a.confirmed : a.startUtc <= b.startUtc;
      Track& keep = keepT ? tracks_[t] : tracks_[u];
      Track& gone = keepT ? tracks_[u] : tracks_[t];
      const bool grew = gone.e.loHz < keep.e.loHz || gone.e.hiHz > keep.e.hiHz;
      keep.e.loHz = std::min(keep.e.loHz, gone.e.loHz);
      keep.e.hiHz = std::max(keep.e.hiHz, gone.e.hiHz);
      for (const auto& [k, v] : gone.power) keep.power[k] += v;
      updateOccupied(keep);
      keep.e.peakSnrDb = std::max(keep.e.peakSnrDb, gone.e.peakSnrDb);
      if (keep.e.carrierHz <= 0) keep.e.carrierHz = gone.e.carrierHz;
      keep.lastSeen = std::max(keep.lastSeen, gone.lastSeen);
      keep.e.startUtc = std::min(keep.e.startUtc, gone.e.startUtc);
      if (grew) {
        // The centre moved: it is the band's middle now, and the drift
        // measurement starts again from it.
        keep.e.centreHz = 0.5 * (keep.e.occLoHz + keep.e.occHiHz);
        keep.f0 = keep.e.centreHz;
        keep.st = keep.sf = keep.stt = keep.stf = keep.n = 0;
      }
      if (gone.e.confirmed) {
        gone.e.ended = true;
        gone.e.endUtc = gone.lastSeen;
        gone.e.mergedInto = keep.e.id;  // (the reported one survives: keep is reported too)
        if (ended_) ended_(gone.e);
      }
      absorbed[keepT ? u : t] = true;
    }
  }
  // What began as pieces of a wide signal before it was found (it takes the
  // finder a second or two), or while it had faded, and has not stood out of
  // it since, ends as part of it. (A station on top of it does: a Morse
  // station is keyed again within two seconds.)
  for (const WideBand& w : wide_) {
    if (!w.present || utc < w.presentSince + 2.0) continue;
    const int k = wideTrack(w.s.id);
    if (k < 0 || !tracks_[static_cast<std::size_t>(k)].e.confirmed) continue;
    Emission& whole = tracks_[static_cast<std::size_t>(k)].e;
    const double lo = binToHz(static_cast<double>(w.lo)), hi = binToHz(static_cast<double>(w.hi));
    for (std::size_t t = 0; t < tracks_.size(); ++t) {
      Track& x = tracks_[t];
      if (absorbed[t] || x.e.wide.id || x.line || x.lastSeen > w.presentSince + 0.5) continue;
      if (x.e.startUtc < w.partsFrom()) continue;
      if (std::min(x.e.hiHz, hi) - std::max(x.e.loHz, lo) <= 0.5 * x.e.bandwidthHz()) continue;
      endAsPartOf(t, whole, w.partsFrom());
    }
  }
  for (std::size_t t = tracks_.size(); t-- > 0;)
    if (absorbed[t]) tracks_.erase(tracks_.begin() + static_cast<std::ptrdiff_t>(t));
  // New tracks for segments nobody owns.
  for (std::size_t s = 0; s < segments_.size(); ++s) {
    if (owner[s] >= 0) continue;
    const Segment& g = segments_[s];
    Track tr;
    tr.e.loHz = binToHz(static_cast<double>(g.lo) - 0.5);
    tr.e.hiHz = binToHz(static_cast<double>(g.hi) + 0.5);
    tr.region = g.region;
    if (g.carrierBin >= 0) tr.e.carrierHz = binToHz(g.carrierBin);
    for (const WideBand& w : wide_)
      if (g.wide && w.s.id == g.wide) tr.e.wide = w.s;
    addPower(tr, g);
    updateOccupied(tr);
    tr.e.centreHz = binToHz(g.centreBin);
    tr.f0 = tr.e.centreHz;
    tr.e.startUtc = tr.e.wide.id ? std::clamp(tr.e.wide.sinceUtc, utc - 6.0, utc) : utc;
    if (g.line) {
      tr.line = g.line;
      tr.e.overlaid = true;
      for (const KeyedLine& l : lines_)
        if (l.id == g.line) tr.e.startUtc = std::clamp(l.sinceUtc, utc - cfg_.lineSeconds, utc);
    }
    tr.e.peakSnrDb = g.peakDb;
    tr.e.framesSeen = 1;
    tr.snrSum = g.snrDb;
    tr.lastSeen = utc;
    tr.framesAlive = 0;
    tracks_.push_back(tr);
  }
  // Confirm, report, end.
  std::vector<Track> keep;
  active_.clear();
  for (std::size_t t = 0; t < tracks_.size(); ++t) {
    Track& tr = tracks_[t];
    ++tr.framesAlive;
    Emission& e = tr.e;
    // Taken for an ALE call by its eight tones, and it goes on without them: a
    // wide signal's fading looked so for a moment. It is what it was.
    if (e.wide.id && e.wide.kind == WideSignal::Kind::Ale) {
      const bool listed = std::any_of(wide_.begin(), wide_.end(), [&](const WideBand& w) { return w.s.id == e.wide.id; });
      if (listed || tr.callUtc == 0) tr.callUtc = utc;
      else if (tr.lastSeen > tr.callUtc + 4.0) e.wide = WideSignal{};
    }
    const double last = std::max(tr.lastSeen, std::min(tr.heard, utc));
    e.endUtc = last;
    e.seenUtc = tr.lastSeen;
    e.meanSnrDb = static_cast<float>(tr.snrSum / std::max<uint32_t>(1, e.framesSeen));
    // Over the time it was present: up to its last frame.
    e.duty = static_cast<double>(e.framesSeen) / std::max<uint32_t>(1, std::max(tr.aliveWhenSeen, e.framesSeen));
    const double den = tr.n * tr.stt - tr.st * tr.st;
    e.driftHzPerSecond = tr.n >= 5 && den > 1e-9 && !e.wide.broad() ? (tr.n * tr.stf - tr.st * tr.sf) / den : 0.0;
    const double missing = utc - last;
    // (Unseen, but read: the decoder is some seconds behind.)
    const bool read = tr.heard > tr.lastSeen;
    if (!e.confirmed) {
      if (missing > 0.5 + cfg_.frameSeconds) continue;  // never confirmed: forget it
      if (static_cast<int>(e.framesSeen) >= cfg_.confirmFrames || e.wide.id) {  // (a wide one: the finder is sure of it)
        e.confirmed = true;
        e.id = nextId_++;
        tr.lastReport = utc;
        if (started_) started_(e);
      }
    } else if (tr.line && missing > (read ? cfg_.keyedHoldSeconds : 2.0) && std::none_of(lines_.begin(), lines_.end(), [&](const KeyedLine& l) { return l.id == tr.line; })) {
      // (Its line was given up, or the modem under it has gone and nothing
      // is heard here since.)
      e.ended = true;
      if (ended_) ended_(e);
      continue;
    } else if (missing > (e.wide.id && e.wide.kind == WideSignal::Kind::Radar ? cfg_.wideHoldSeconds
                          : e.wide.id && e.wide.kind == WideSignal::Kind::Voice ? std::max(20.0, cfg_.holdSeconds)
                          : e.wide.id                            ? std::max(10.0, cfg_.holdSeconds)
                                                                 : cfg_.holdSeconds) &&
               !(!e.wide.id && cfg_.keyedHoldSeconds > cfg_.holdSeconds && missing <= cfg_.keyedHoldSeconds &&
                 (tr.line || read || (e.occupiedHz() <= cfg_.keyedMaxHz && e.duty <= cfg_.keyedMaxDuty)) &&
                 last - e.startUtc >= cfg_.keyedMinSeconds && !inNoGroup(e.centreHz))) {
      e.ended = true;
      if (ended_) ended_(e);
      continue;
    } else if (utc - tr.lastReport >= 1.0) {
      tr.lastReport = utc;
      if (updated_) updated_(e);
    }
    if (e.confirmed) active_.push_back(e);
    keep.push_back(tr);
  }
  tracks_.swap(keep);
}

void Detector::endAll(double utc) {
  for (auto& tr : tracks_) {
    if (!tr.e.confirmed) continue;
    tr.e.ended = true;
    tr.e.endUtc = std::min(utc, std::max(tr.lastSeen, tr.heard));
    if (ended_) ended_(tr.e);
  }
  tracks_.clear();
  active_.clear();
}

}  // namespace hfc
