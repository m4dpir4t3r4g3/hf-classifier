#include "hfc/wide_signal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <deque>

namespace hfc {

namespace {

constexpr double kSubHz = 2000.0;  // sub-bands and slices (every half of it)
constexpr double kSliceStepHz = 1000.0;
// The lags looked at, ms. A sounder's sweep comes back round the earth
// after 138 ms, in every sub-band: not further than this.
constexpr double kLagFrom = 8.5, kLagTo = 122.0;
constexpr double kLagLowest = 3.0;  // (for telling a period from its multiple)
constexpr double kCellHz = 125.0;
constexpr double kSliceSeconds = 3.2;
constexpr std::size_t kMaxSlices = 120;
constexpr std::size_t kMaxKeptBytes = 32u << 20;

// DRM's robustness modes (ES 201 980): useful symbol and whole symbol, ms.
struct DrmTiming {
  char mode;
  double usefulMs, symbolMs;
};
constexpr DrmTiming kDrm[] = {
    {'A', 24.0, 80.0 / 3.0}, {'B', 64.0 / 3.0, 80.0 / 3.0}, {'C', 44.0 / 3.0, 20.0}, {'D', 28.0 / 3.0, 50.0 / 3.0}};

// Frame lengths (ms) of signals no wider than 3 kHz: serial modems, several
// of one kind side by side repeating after the same time and by chance in
// step; SITOR's characters, the skirts of a strong station.
constexpr double kNarrowFrames[] = {200.0 / 3.0, 70.0, 280.0 / 3.0, 320.0 / 3.0, 120.0};

bool narrowFrame(double ms) {
  for (double f : kNarrowFrames)
    if (std::fabs(ms - f) <= 0.004 * f) return true;
  return false;
}

// Frames of serial modems followed by them, ms: 160 symbols of 2400 Bd (the
// scrambler of MIL-STD-188-110A), 224 (not identified; on several maritime
// frequencies), 256 (STANAG 4285), 287 (STANAG 4539, MIL-STD-188-110B) and
// 288 (the 3 kHz waveforms of MIL-STD-188-110D's Appendix D).
constexpr double kModemFrames[] = {200.0 / 3.0, 280.0 / 3.0, 320.0 / 3.0, 287.0 / 2.4, 120.0};
constexpr std::size_t kModems = sizeof(kModemFrames) / sizeof(kModemFrames[0]);
constexpr double kModemMinHz = 1000.0, kModemMaxHz = 3600.0;
constexpr float kSkirt = 200.0f;  // its edges: this far (23 dB) below its usual level

float medianInPlace(std::vector<float>& v) {
  if (v.empty()) return 0.0f;
  const auto mid = v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2);
  std::nth_element(v.begin(), mid, v.end());
  return *mid;
}

// Median, and the median distance from it scaled to a standard deviation.
void medianAndSpread(std::vector<float>& v, float& median, float& sd) {
  median = medianInPlace(v);
  for (float& x : v) x = std::fabs(x - median);
  sd = 1.4826f * medianInPlace(v);
}

double dB(double p) { return 10.0 * std::log10(p + 1e-30); }

}  // namespace

const char* WideSignal::label() const {
  switch (kind) {
    case Kind::Radar: return "Radar";
    case Kind::Drm: return "DRM";
    case Kind::Data: return "Wideband data";
    case Kind::Voice: return side == 'B' ? "AM" : "Voice";
    case Kind::Telegraph: return "F1B";
    case Kind::Ale: return "ALE 2G";
    case Kind::Unknown:
    case Kind::Modem: break;
  }
  return "";
}

std::string WideSignal::text(double widthHz) const {
  char b[240];
  const double khz = widthHz / 1000.0;
  if (kind == Kind::Radar) {
    const double perSecond = periodMs > 0 ? 1000.0 / periodMs : 0, sweepMs = std::fabs(sweepMsPerKhz) * khz;
    const char* way = sweepMsPerKhz > 0 ? "up" : "down";
    // A sweep that fills its period is a continuous one; else a pulse.
    if (sweepMs >= 0.6 * periodMs)
      std::snprintf(b, sizeof b, "over-the-horizon radar: sweeps %s through %.0f kHz, %.4g a second, without a pause", way, khz, perSecond);
    else
      std::snprintf(b, sizeof b, "over-the-horizon radar: pulses that sweep %s through %.0f kHz in %.1f ms, %.4g a second", way, khz, sweepMs,
                    perSecond);
    return b;
  }
  if (kind == Kind::Drm) {
    std::snprintf(b, sizeof b, "DRM robustness mode %c: OFDM digital broadcasting, %.0f kHz wide; the programme is not decoded",
                  drmMode, khz);
    return b;
  }
  if (kind == Kind::Data) {
    std::snprintf(b, sizeof b,
                  "wideband data modem, %.0f kHz wide: the same known symbols in every frame of %.2f ms; content not decoded", khz,
                  periodMs);
    return b;
  }
  if (kind == Kind::Ale) {
    std::snprintf(b, sizeof b, "2G ALE (MIL-STD-188-141A) by its eight tones 250 Hz apart, dial %.2f kHz USB; its words could not be read", dialHz / 1e3);
    return b;
  }
  if (kind == Kind::Voice) {
    const char* mode = side == 'B' ? "AM" : side == 'U' ? "USB" : "LSB";
    const std::string d = designator;
    if (side == 'B')
      std::snprintf(b, sizeof b, "Voice (AM): carrier at %.2f kHz, the voice on both sides of it (A3E); listen in AM", dialHz / 1e3);
    else
      std::snprintf(b, sizeof b, "Voice (%s): dial %.2f kHz, where its harmonics meet (%s%s); listen in %s", mode, dialHz / 1e3, d.c_str(),
                    d == "R3E"   ? ": a reduced carrier on the dial"
                    : d == "H3E" ? ": a full carrier on the dial"
                                 : "",
                    mode);
    return b;
  }
  return "";
}

struct WideSignalFinder::Impl {
  Config cfg;
  double rate, binHz, blockMs, hopMs, hopSeconds;
  std::size_t n;        // bins of a block
  double centre = 0;
  std::size_t hops;     // blocks back each one is compared with
  std::size_t nz;       // points of a sub-band's inverse transform
  std::size_t sub, step;
  std::size_t usedFrom, usedTo;  // bins (ascending frequency) inside the receiver's band
  std::size_t from = 0, len = 0;  // ... and of those, the part worked on now
  std::size_t parts = 1, part = 0;
  double lagStep;
  std::size_t lagFirst, lagCount, lagUse;  // lags[i] = (lagFirst + i) * lagStep; from lagUse on: kLagFrom and up
  struct LagAt {
    uint16_t d;
    uint16_t i;
    float weight;
  };
  std::vector<std::vector<LagAt>> lagsOf;  // per hop count
  std::vector<float> window;               // of a sub-band

  // Running sums, in quarters of the window.
  static constexpr std::size_t kQuarters = 4;
  std::size_t quarter = 0, filled = 0, inQuarter = 0, quarterBlocks;
  std::vector<std::vector<float>> power;   // [quarter][bin]
  std::vector<std::vector<cfloat>> cross;  // [quarter][(hop - 1) * len + bin]
  std::vector<std::vector<cfloat>> past;   // the last blocks, windowed
  std::size_t pastNext = 0, pastCount = 0;
  std::vector<cfloat> now;
  // Cells of kCellHz, frame by frame (0.128 s).
  std::size_t cellBins, cells, frameBlocks, inFrame = 0;
  std::vector<double> frameAcc;
  struct Frame {
    double utc;
    std::vector<float> p;
  };
  std::deque<Frame> frames;
  // The last blocks as they came, so that a band found now can be looked at
  // from before.
  struct Kept {
    std::vector<cfloat> x;
    uint64_t block;
  };
  std::deque<Kept> kept;
  std::size_t keptBlocks;

  // A slice's inverse transform.
  std::size_t sliceN;
  double sliceRate;
  std::vector<float> sliceWindow;
  std::unique_ptr<Fft> subIfft, sliceIfft;
  std::vector<cfloat> in, out, sliceIn, sliceOut;

  struct Band {
    double lo, hi, lag, strength, multiples;
  };
  struct Flat {
    double lo, hi, level, spread, steady, cell, edge, uneven;
    bool atBandEdge;
  };
  struct Track {
    WideSignal s;
    bool accepted = false, rejected = false;
    double lag = 0, strength = 0, multiples = 0;
    bool repeats = false;     // found by its repetition (else a flat block)
    int seen = 0, tries = 0;
    double lastSeen = 0, lastTry = 0, firstSeen = 0;
    int steadyEdges = 0;      // evaluations in a row a flat block passed with the same edges
    Measured best{};          // a faint one's first look that took it for something
    Flat flat{};
    // Its slices, every kSliceStepHz from firstHz.
    double firstHz = 0;
    std::vector<long> bins;   // each slice's centre, from the band's centre
    std::vector<std::vector<cfloat>> y;
  };
  std::vector<Track> tracks;
  // A serial modem, by its frame.
  struct FrameLag {
    std::size_t hop;                // blocks back
    float weight;
    std::vector<cfloat> turn;       // per bin: the rest of the lag
  };
  std::vector<FrameLag> frameLags;  // of kModemFrames
  struct ModemTrack {
    WideSignal s;
    std::size_t frame = 0;          // of kModemFrames
    int seen = 0;
    double lastSeen = 0;
    bool accepted = false;
    double lookedAt = -1e18;        // when last asked whether it is a stronger one's shadow
    int looked = 0;
  };
  std::vector<ModemTrack> modems;
  // Bands found to be a stronger signal's shadow (shadowOf): not looked at
  // again till then.
  struct Shadow {
    double lo, hi, until;
  };
  std::vector<Shadow> shadows;
  std::vector<float> powerSum;      // of the whole window, per bin
  std::vector<cfloat> crossSum;     // [(hop - 1) * len + bin]
  std::vector<WideSignal> list;
  uint64_t nextId = 1;
  std::function<void(const Measured&)> measuredFn;

  std::vector<float> rho;   // [sub-band][lag], the last evaluation's
  std::size_t subs = 0;

  Impl(double sampleRate, std::size_t fftSize, const Config& config) : cfg(config), rate(sampleRate), n(fftSize) {
    binHz = rate / static_cast<double>(n);
    blockMs = 1000.0 / binHz;
    hopMs = 0.5 * blockMs;
    hopSeconds = hopMs / 1000.0;
    nz = blockMs > 45.0 ? 256 : 128;
    lagStep = blockMs / static_cast<double>(nz);
    hops = static_cast<std::size_t>(std::ceil((kLagTo - 0.5 * hopMs) / hopMs));
    sub = std::max<std::size_t>(8, static_cast<std::size_t>(std::lround(kSubHz / binHz)) & ~std::size_t(1));
    sub = std::min(sub, nz);
    step = sub / 2;
    window.resize(sub);
    for (std::size_t i = 0; i < sub; ++i)
      window[i] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i + 1) / static_cast<double>(sub + 1)));
    // Which hop count and which output of the inverse transform gives each
    // lag: the hop count nearest to it, so that the two blocks share most of
    // it; what they share less (the overlap of their windows) made up for.
    lagFirst = static_cast<std::size_t>(std::ceil(kLagLowest / lagStep));
    const std::size_t lagLast = static_cast<std::size_t>(std::floor(kLagTo / lagStep));
    lagCount = lagLast - lagFirst + 1;
    lagUse = static_cast<std::size_t>(std::ceil(kLagFrom / lagStep)) - lagFirst;
    lagsOf.resize(hops + 1);
    const std::size_t hopSteps = nz / 2;
    std::vector<double> h(2048);
    double hh = 0;
    for (std::size_t i = 0; i < h.size(); ++i) {
      h[i] = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / 2048.0);
      hh += h[i] * h[i];
    }
    for (std::size_t i = 0; i < lagCount; ++i) {
      const std::size_t l = lagFirst + i;
      const std::size_t m = std::min(hops, (l + hopSteps / 2) / hopSteps);
      const long off = static_cast<long>(l) - static_cast<long>(m * hopSteps);
      const std::size_t apart = static_cast<std::size_t>(std::labs(off)) * 2048 / nz;
      double shared = 0;
      for (std::size_t k = apart; k < h.size(); ++k) shared += h[k] * h[k - apart];
      lagsOf[m].push_back({static_cast<uint16_t>(off >= 0 ? off : off + static_cast<long>(nz)), static_cast<uint16_t>(i),
                           static_cast<float>(hh / std::max(shared, 0.1 * hh))});
    }
    for (double t : kModemFrames) {
      FrameLag f;
      f.hop = std::min(hops, static_cast<std::size_t>(std::max(1L, std::lround(t / hopMs))));
      const double off = t - static_cast<double>(f.hop) * hopMs;
      const std::size_t apart = static_cast<std::size_t>(std::fabs(off) / blockMs * 2048.0);
      double shared = 0;
      for (std::size_t k = apart; k < h.size(); ++k) shared += h[k] * h[k - apart];
      f.weight = static_cast<float>(hh / std::max(shared, 0.1 * hh));
      f.turn.resize(2 * nz);
      for (std::size_t i = 0; i < f.turn.size(); ++i) f.turn[i] = cfloat(std::polar(1.0, 2.0 * kPi * std::fmod(static_cast<double>(i) * off / blockMs, 1.0)));
      frameLags.push_back(std::move(f));
    }
    subIfft = std::make_unique<Fft>(static_cast<int>(nz), true);
    in.resize(nz);
    out.resize(nz);

    const std::size_t guard = static_cast<std::size_t>(0.03 * static_cast<double>(n));
    usedFrom = guard;
    usedTo = n - guard;
    const std::size_t total = usedTo - usedFrom;
    len = std::min(total, cfg.maxBins);
    if (len < total) {
      // Parts that overlap by 100 kHz, so that no signal falls between two.
      const std::size_t lap = std::min(len / 2, static_cast<std::size_t>(100e3 / binHz));
      parts = 1 + (total - len + (len - lap) - 1) / (len - lap);
    }
    quarterBlocks = std::max<std::size_t>(4, static_cast<std::size_t>(std::lround(cfg.windowSeconds / static_cast<double>(kQuarters) / hopSeconds)));
    cellBins = std::max<std::size_t>(1, static_cast<std::size_t>(std::lround(kCellHz / binHz)));
    frameBlocks = std::max<std::size_t>(1, static_cast<std::size_t>(std::lround(0.128 / hopSeconds)));
    keptBlocks = std::min(static_cast<std::size_t>(std::lround(2.0 / hopSeconds)), kMaxKeptBytes / (n * sizeof(cfloat)));

    // Slices: the bins of +-2 kHz, weighted by a raised cosine (2 kHz wide
    // at half of its height).
    sliceN = static_cast<std::size_t>(std::lround(2.0 * kSubHz / binHz));
    sliceN = (sliceN + 2) / 4 * 4;
    while (!isSmooth235(static_cast<long>(sliceN))) sliceN += 4;
    sliceRate = static_cast<double>(sliceN) * binHz;
    sliceWindow.resize(sliceN);
    for (std::size_t i = 0; i < sliceN; ++i) {
      const double f = (static_cast<double>(i) - static_cast<double>(sliceN / 2)) * binHz;
      sliceWindow[i] = std::fabs(f) >= kSubHz ? 0.0f : static_cast<float>(0.5 + 0.5 * std::cos(kPi * f / kSubHz));
    }
    sliceIfft = std::make_unique<Fft>(static_cast<int>(sliceN), true);
    sliceIn.resize(sliceN);
    sliceOut.resize(sliceN);
    startPart(0);
  }

  // --- The running sums ------------------------------------------------------

  void startPart(std::size_t p) {
    part = p;
    const std::size_t total = usedTo - usedFrom;
    from = usedFrom + (parts > 1 ? (total - len) * p / (parts - 1) : 0);
    cells = len / cellBins;
    power.assign(kQuarters, std::vector<float>(len, 0.0f));
    cross.assign(kQuarters, std::vector<cfloat>(hops * len, cfloat(0, 0)));
    past.assign(hops, std::vector<cfloat>(len, cfloat(0, 0)));
    now.assign(len, cfloat(0, 0));
    frameAcc.assign(cells, 0.0);
    pastNext = pastCount = quarter = filled = inQuarter = inFrame = 0;
    frames.clear();
  }

  double binToHz(double ascending) const { return centre + (ascending - static_cast<double>(n) / 2.0) * binHz; }

  void add(const cfloat* x, double utc) {
    // This part of the block, Hann-windowed (by its neighbours), in
    // ascending frequency.
    const std::size_t half = n / 2;
    for (std::size_t i = 0; i < len; ++i) {
      const std::size_t k = (from + i + n - half) % n;
      const cfloat& a = x[k];
      const cfloat& b = x[k == 0 ? n - 1 : k - 1];
      const cfloat& c = x[k + 1 == n ? 0 : k + 1];
      now[i] = cfloat(0.5f * a.real() - 0.25f * (b.real() + c.real()), 0.5f * a.imag() - 0.25f * (b.imag() + c.imag()));
    }
    float* pw = power[quarter].data();
    for (std::size_t i = 0; i < len; ++i) {
      const float p = now[i].real() * now[i].real() + now[i].imag() * now[i].imag();
      pw[i] += p;
      const std::size_t c = i / cellBins;
      if (c < cells) frameAcc[c] += p;
    }
    for (std::size_t m = 1; m <= pastCount; ++m) {
      const cfloat* b = past[(pastNext + hops - m) % hops].data();
      cfloat* acc = cross[quarter].data() + (m - 1) * len;
      const cfloat* a = now.data();
      for (std::size_t i = 0; i < len; ++i) {
        const float ar = a[i].real(), ai = a[i].imag(), br = b[i].real(), bi = b[i].imag();
        acc[i] = cfloat(acc[i].real() + ar * br + ai * bi, acc[i].imag() + ai * br - ar * bi);
      }
    }
    std::copy(now.begin(), now.end(), past[pastNext].begin());
    pastNext = (pastNext + 1) % hops;
    pastCount = std::min(pastCount + 1, hops);
    if (++inFrame >= frameBlocks) {
      Frame f;
      f.utc = utc;
      f.p.resize(cells);
      for (std::size_t c = 0; c < cells; ++c) f.p[c] = static_cast<float>(frameAcc[c] / static_cast<double>(frameBlocks * cellBins));
      frames.push_back(std::move(f));
      if (frames.size() > 24) frames.pop_front();
      std::fill(frameAcc.begin(), frameAcc.end(), 0.0);
      inFrame = 0;
    }
  }

  // --- What repeats ----------------------------------------------------------

  void correlate() {
    std::vector<float>& p = powerSum;
    std::vector<cfloat>& c = crossSum;
    p.assign(len, 0.0f);
    c.assign(hops * len, cfloat(0, 0));
    for (std::size_t q = 0; q < kQuarters; ++q) {
      for (std::size_t i = 0; i < len; ++i) p[i] += power[q][i];
      for (std::size_t i = 0; i < c.size(); ++i) c[i] += cross[q][i];
    }
    subs = len >= sub ? (len - sub) / step + 1 : 0;
    rho.assign(subs * lagCount, 0.0f);
    std::vector<float> tmp, gain(sub);
    for (std::size_t s = 0; s < subs; ++s) {
      const std::size_t at = s * step;
      tmp.assign(p.begin() + static_cast<std::ptrdiff_t>(at), p.begin() + static_cast<std::ptrdiff_t>(at + sub));
      const float med = medianInPlace(tmp) + 1e-30f;
      // A carrier or a Morse station in the sub-band correlates with itself
      // at every lag: no bin counts more than four times the usual one.
      double total = 0;
      for (std::size_t i = 0; i < sub; ++i) {
        gain[i] = window[i] * std::min(1.0f, 4.0f * med / std::max(p[at + i], 1e-30f));
        total += static_cast<double>(p[at + i]) * gain[i];
      }
      if (total <= 0) continue;
      const float norm = static_cast<float>(1.0 / total);
      float* r = rho.data() + s * lagCount;
      for (std::size_t m = 0; m <= hops; ++m) {
        if (lagsOf[m].empty()) continue;
        std::fill(in.begin(), in.end(), cfloat(0, 0));
        if (m == 0)
          for (std::size_t i = 0; i < sub; ++i) in[i] = cfloat(p[at + i] * gain[i], 0);
        else
          for (std::size_t i = 0; i < sub; ++i) in[i] = c[(m - 1) * len + at + i] * gain[i];
        subIfft->run(in.data(), out.data());
        for (const LagAt& l : lagsOf[m]) r[l.i] = std::abs(out[l.d]) * l.weight * norm;
      }
    }
  }

  double lagOf(std::size_t i) const { return static_cast<double>(lagFirst + i) * lagStep; }
  double subCentre(std::size_t s) const { return binToHz(static_cast<double>(from + s * step) + 0.5 * static_cast<double>(sub)); }

  // The strongest correlation of `row` within a quarter millisecond of `lag`.
  float nearLag(const float* row, double lag) const {
    const long c = std::lround(lag / lagStep) - static_cast<long>(lagFirst);
    float v = 0;
    for (long i = std::max(0L, c - 1); i <= c + 1 && i < static_cast<long>(lagCount); ++i) v = std::max(v, row[i]);
    return v;
  }

  // Bands whose neighbouring sub-bands repeat after the same time.
  std::vector<Band> repeatingBands() {
    std::vector<Band> found;
    correlate();
    if (subs < 4) return found;
    const std::size_t L = lagCount - lagUse;
    // The sub-bands averaged with two neighbours either side: what repeats
    // over a wide band stands out further, what is narrow less.
    std::vector<float> row(lagCount), tmp(L);
    std::vector<float> best(subs, 0.0f), own(subs), ownSd(subs);
    std::vector<uint16_t> bestLag(subs, 0);
    std::vector<char> leads(subs, 0);
    for (std::size_t s = 0; s < subs; ++s) {
      const std::size_t a = s >= 2 ? s - 2 : 0, b = std::min(subs - 1, s + 2);
      std::fill(row.begin(), row.end(), 0.0f);
      for (std::size_t k = a; k <= b; ++k) {
        const float* r = rho.data() + k * lagCount;
        for (std::size_t i = lagUse; i < lagCount; ++i) row[i] += r[i];
      }
      const float w = 1.0f / static_cast<float>(b - a + 1);
      for (std::size_t i = lagUse; i < lagCount; ++i) {
        row[i] *= w;
        if (row[i] > best[s]) best[s] = row[i], bestLag[s] = static_cast<uint16_t>(i);
      }
      float med = 0, sd = 0;
      tmp.assign(row.begin() + static_cast<std::ptrdiff_t>(lagUse), row.end());
      medianAndSpread(tmp, med, sd);
      leads[s] = best[s] >= 0.055f && best[s] >= med + 7.0f * (sd + 1e-4f) && best[s] >= 2.2f * med;
      const float* r = rho.data() + s * lagCount;
      tmp.assign(r + lagUse, r + lagCount);
      medianAndSpread(tmp, own[s], ownSd[s]);
    }
    std::vector<std::size_t> order;
    for (std::size_t s = 0; s < subs; ++s)
      if (leads[s]) order.push_back(s);
    std::sort(order.begin(), order.end(), [&](std::size_t x, std::size_t y) { return best[x] > best[y]; });
    std::vector<char> done(subs, 0);
    for (std::size_t s : order) {
      if (done[s]) continue;
      const double t = lagOf(bestLag[s]);
      // Its period here: the lag may be a multiple of it, and of another
      // signal's beside it.
      double all = 1;
      const double own_ = periodIn(average(s >= 2 ? s - 2 : 0, std::min(subs - 1, s + 2)), t, all);
      const bool periodic = all >= 0.5;
      // How far it reaches either side: as far as sub-bands repeat so, half
      // as strongly as here.
      auto above = [&](std::size_t k) {
        const float* r = rho.data() + k * lagCount;
        if (!periodic) return static_cast<double>(nearLag(r, t) - own[k]);
        double sum = 0;
        int m = 1;
        for (; own_ * m <= kLagTo - 0.5; ++m) sum += nearLag(r, own_ * m) - own[k];
        return sum / (m - 1);
      };
      const int multiplesIn = periodic ? std::max(1, static_cast<int>((kLagTo - 0.5) / own_)) : 1;
      double here = 0;
      const std::size_t s0 = s >= 1 ? s - 1 : 0, s1 = std::min(subs - 1, s + 1);
      for (std::size_t k = s0; k <= s1; ++k) here += above(k) / static_cast<double>(s1 - s0 + 1);
      const double need = std::max({0.5 * here, 2.0 * ownSd[s] / std::sqrt(static_cast<double>(std::min(multiplesIn, 4))), 0.02});
      // (Up to two sub-bands less: a notch of the path, or a station on top
      // of it that drowns it there.)
      std::size_t a = s, b = s;
      for (std::size_t k = s, gap = 0; k > 0 && gap <= 2;) {
        if (above(--k) >= need) a = k, gap = 0;
        else ++gap;
      }
      for (std::size_t k = s, gap = 0; k + 1 < subs && gap <= 2;) {
        if (above(++k) >= need) b = k, gap = 0;
        else ++gap;
      }
      for (std::size_t k = a; k <= b; ++k) {
        const double q = lagOf(bestLag[k]) / own_;
        if (periodic ? std::fabs(q - std::round(q)) * own_ <= 0.3 : std::fabs(lagOf(bestLag[k]) - t) <= 0.3) done[k] = 1;
      }
      done[s] = 1;
      if (subCentre(b) - subCentre(a) < cfg.minWidthHz) continue;
      std::vector<float> v;
      for (std::size_t k = a; k <= b; ++k) v.push_back(nearLag(rho.data() + k * lagCount, t));
      Band band{subCentre(a), subCentre(b), t, medianInPlace(v), 1.0};
      band.lag = refined(average(a, b), t, band.multiples);
      found.push_back(band);
    }
    // Where two overlap, the stronger and wider one.
    std::sort(found.begin(), found.end(), [](const Band& x, const Band& y) { return x.strength * (x.hi - x.lo) > y.strength * (y.hi - y.lo); });
    std::vector<Band> out_;
    for (const Band& x : found) {
      bool taken = false;
      for (const Band& y : out_)
        taken = taken || std::min(x.hi, y.hi) - std::max(x.lo, y.lo) > 0.5 * std::min(x.hi - x.lo, y.hi - y.lo);
      if (!taken) out_.push_back(x);
    }
    return out_;
  }

  // The mean correlation, lag by lag, of sub-bands a to b.
  std::vector<float> average(std::size_t a, std::size_t b) const {
    std::vector<float> m(lagCount, 0.0f);
    for (std::size_t s = a; s <= b; ++s)
      for (std::size_t i = 0; i < lagCount; ++i) m[i] += rho[s * lagCount + i] / static_cast<float>(b - a + 1);
    return m;
  }

  // The period in `m`, of which `t`, the lag that stands out most, may be a
  // multiple; and how strongly all its multiples repeat together, against
  // the strongest (a radar's: nearly as strongly; DRM's guard interval: not
  // at all).
  double periodIn(const std::vector<float>& m, double t, double& multiples, float* background = nullptr) const {
    std::vector<float> tmp(m.begin() + static_cast<std::ptrdiff_t>(lagUse), m.end());
    const float bg = medianInPlace(tmp);
    if (background) *background = bg;
    const double top = std::max(nearLag(m.data(), t) - bg, 1e-6f);
    // All the multiples of a period repeat; of half a period, every second
    // one. (Their mean: one of them alone is uncertain in a faint signal.)
    auto mean = [&](double x) {
      double sum = 0;
      int k = 1;
      for (; x * k <= kLagTo - 0.5; ++k) sum += std::max(0.0f, nearLag(m.data(), x * k) - bg);
      return k > 1 ? sum / (k - 1) : 0.0;
    };
    double best = t, whole = mean(t);
    for (int q = 2; q <= 12; ++q) whole = std::max(whole, t / q >= kLagLowest + 0.5 ? mean(t / q) : 0.0);
    for (int q = 12; q >= 1; --q)
      if (t / q >= kLagLowest + 0.5 && mean(t / q) >= 0.7 * whole) {
        best = t / q;
        break;
      }
    multiples = std::min(1.0, mean(best) / top);
    return best;
  }

  // The period to a few microseconds: between the lags computed, by a
  // parabola through the farthest multiple that repeats.
  double refined(const std::vector<float>& m, double t, double& multiples) const {
    float bg = 0;
    const double best = periodIn(m, t, multiples, &bg), top = nearLag(m.data(), t) - bg;
    int last = 1;
    for (int k = 1; best * k <= kLagTo - 0.5; ++k)
      if (nearLag(m.data(), best * k) - bg >= 0.5 * top) last = k;
    const long c = std::lround(best * last / lagStep) - static_cast<long>(lagFirst);
    long p = std::clamp(c, 1L, static_cast<long>(lagCount) - 2);
    for (long i = std::max(1L, c - 2); i <= std::min(static_cast<long>(lagCount) - 2, c + 2); ++i)
      if (m[static_cast<std::size_t>(i)] > m[static_cast<std::size_t>(p)]) p = i;
    const double y0 = m[static_cast<std::size_t>(p - 1)], y1 = m[static_cast<std::size_t>(p)], y2 = m[static_cast<std::size_t>(p + 1)];
    const double curve = y0 - 2 * y1 + y2;
    return (lagOf(static_cast<std::size_t>(p)) + (curve < 0 ? 0.5 * (y0 - y2) / curve * lagStep : 0.0)) / last;
  }

  // --- Flat blocks -----------------------------------------------------------

  // Blocks of energy at least minFlatHz wide, 3 dB and more above the level
  // either side.
  std::vector<Flat> flatBlocks() const {
    std::vector<Flat> found;
    constexpr std::size_t kWin = 8, kStep = 4;  // windows of 1 kHz, every 500 Hz
    if (frames.size() < 12 || cells < 64) return found;
    const std::size_t use = std::min<std::size_t>(16, frames.size()), first = frames.size() - use;
    std::vector<float> level(cells, 0.0f);
    for (std::size_t f = first; f < frames.size(); ++f)
      for (std::size_t c = 0; c < cells; ++c) level[c] += frames[f].p[c] / static_cast<float>(use);
    for (float& v : level) v = static_cast<float>(dB(v));
    const std::size_t nw = (cells - kWin) / kStep + 1;
    std::vector<float> mid(nw), spread(nw);
    std::vector<float> w(kWin);
    for (std::size_t i = 0; i < nw; ++i) {
      std::copy_n(level.begin() + static_cast<std::ptrdiff_t>(i * kStep), kWin, w.begin());
      std::sort(w.begin(), w.end());
      mid[i] = 0.5f * (w[3] + w[4]);
      spread[i] = w[6] - w[1];
    }
    // The level either side: what is left when every hump narrower than
    // `reach` is cut off (the lowest within reach, then the highest of
    // those). The slopes of a receiver's passband stay as they are.
    const double usable = static_cast<double>(cells) * kCellHz;
    const long reach = std::max(8L, std::lround(std::min(64e3, 0.7 * usable) / (kStep * kCellHz) / 2.0));
    auto extreme = [&](const std::vector<float>& v, bool lowest) {
      // Over +-reach: a deque of candidates, in one pass.
      std::vector<float> o(v.size());
      std::deque<std::size_t> q;
      auto better = [&](float x, float y) { return lowest ? x <= y : x >= y; };
      std::size_t next = 0;
      for (std::size_t i = 0; i < v.size(); ++i) {
        while (next < v.size() && next <= i + static_cast<std::size_t>(reach)) {
          while (!q.empty() && better(v[next], v[q.back()])) q.pop_back();
          q.push_back(next++);
        }
        while (q.front() + static_cast<std::size_t>(reach) < i) q.pop_front();
        o[i] = v[q.front()];
      }
      return o;
    };
    const std::vector<float> base = extreme(extreme(mid, true), false);
    auto up = [&](std::size_t i) { return mid[i] - base[i] >= 3.0f; };
    for (std::size_t i = 0; i < nw; ++i) {
      if (!up(i)) continue;
      const std::size_t a = i;
      while (i + 1 < nw && (up(i + 1) || (i + 2 < nw && up(i + 2)))) ++i;
      const std::size_t b = i;
      if (static_cast<double>(b - a + 1) * kStep * kCellHz < cfg.minFlatHz) continue;
      Flat r{};
      const std::size_t c0 = a * kStep, c1 = b * kStep + kWin;
      const double cellHz = static_cast<double>(cellBins) * binHz;
      r.lo = binToHz(static_cast<double>(from)) + static_cast<double>(c0) * cellHz + 250.0;
      r.hi = binToHz(static_cast<double>(from)) + static_cast<double>(c1) * cellHz - 250.0;
      r.atBandEdge = a == 0 || b + 1 == nw;
      // In time: the block's power, and each cell's, from frame to frame.
      std::vector<float> steps, whole;
      float prev = 0;
      for (std::size_t f = first; f < frames.size(); ++f) {
        double p = 0;
        for (std::size_t c = c0; c < c1; ++c) p += frames[f].p[c];
        const float v = static_cast<float>(dB(p));
        if (f > first) {
          whole.push_back(std::fabs(v - prev));
          for (std::size_t c = c0; c < c1; ++c)
            steps.push_back(std::fabs(static_cast<float>(dB(frames[f].p[c]) - dB(frames[f - 1].p[c]))));
        }
        prev = v;
      }
      r.steady = medianInPlace(whole);
      r.cell = medianInPlace(steps);
      std::vector<float> v;
      double sum = 0, sum2 = 0;
      std::size_t k = 0;
      for (std::size_t j = a + 2; j + 2 <= b; ++j, ++k) {
        const double x = mid[j] - base[j];
        v.push_back(static_cast<float>(x));
        sum += x;
        sum2 += x * x;
      }
      r.level = medianInPlace(v);
      r.uneven = k > 1 ? std::sqrt(std::max(0.0, sum2 / static_cast<double>(k) - (sum / static_cast<double>(k)) * (sum / static_cast<double>(k)))) : 0.0;
      v.assign(spread.begin() + static_cast<std::ptrdiff_t>(a), spread.begin() + static_cast<std::ptrdiff_t>(b) + 1);
      r.spread = medianInPlace(v);
      const std::size_t l = a >= 3 ? a - 3 : 0, h = std::min(nw - 1, b + 3);
      r.edge = r.level - std::max(mid[l] - base[l], mid[h] - base[h]);
      found.push_back(r);
    }
    return found;
  }

  // Flat and steady as no crowd of stations is: noise-like cells (1.1 to 1.5
  // dB from frame to frame, up to 2 in a fading channel) or steadier; Morse
  // and speech change by 2 to 4 dB, an AM station's carrier makes the spread.
  static bool flatEnough(const Flat& f) {
    if (f.atBandEdge || f.level < 4.0 || f.edge < 3.5 || f.steady > 1.0 || f.spread > 4.5) return false;
    return f.cell <= 0.8 || (f.cell <= 1.7 && f.uneven <= 3.5);
  }

  // --- A band's slices ---------------------------------------------------------

  void openSlices(Track& t) {
    const double lowest = binToHz(static_cast<double>(usedFrom)) + kSubHz, highest = binToHz(static_cast<double>(usedTo)) - kSubHz;
    const double lo = std::max(lowest, t.s.loHz - 2000.0), hi = std::min(highest, t.s.hiHz + 2000.0);
    t.y.clear();
    t.bins.clear();
    t.firstHz = lo;
    for (double f = lo; f <= hi && t.bins.size() < kMaxSlices; f += kSliceStepHz) t.bins.push_back(std::lround((f - centre) / binHz));
    t.y.assign(t.bins.size(), {});
    for (const Kept& k : kept) addSlices(t, k.x.data(), k.block);
  }

  void addSlices(Track& t, const cfloat* x, uint64_t block) {
    const long nn = static_cast<long>(n), sn = static_cast<long>(sliceN);
    const std::size_t most = static_cast<std::size_t>(kSliceSeconds * sliceRate);
    for (std::size_t s = 0; s < t.bins.size(); ++s) {
      const long c = t.bins[s];
      for (long i = 0; i < sn; ++i) {
        const long rel = i < sn / 2 ? i : i - sn;
        long k = (c + rel) % nn;
        if (k < 0) k += nn;
        sliceIn[static_cast<std::size_t>(i)] = x[k] * sliceWindow[static_cast<std::size_t>(rel + sn / 2)];
      }
      sliceIfft->run(sliceIn.data(), sliceOut.data());
      // (As the Channelizer does it: the middle half of each block, its
      // sign by the block's and the bin's parity.)
      const float sign = ((c & 1) && (block & 1)) ? -1.0f : 1.0f;
      std::vector<cfloat>& y = t.y[s];
      for (std::size_t i = sliceN / 4; i < sliceN / 4 + sliceN / 2; ++i) y.push_back(sliceOut[i] * sign);
      if (y.size() > most + most / 4) y.erase(y.begin(), y.begin() + static_cast<std::ptrdiff_t>(y.size() - most));
    }
  }

  // The slices of a band folded over a period, in `cells` parts of it.
  struct Folded {
    double foldMs = 0;
    std::size_t cells = 0;
    // Per slice: what repeats at each moment, what does so all the time
    // taken off, its squares adding up to 1; the part of those that is
    // chance; and the power at each moment, over the usual one.
    std::vector<std::vector<double>> repeats, power;
    std::vector<double> chance;
    std::vector<double> own;  // the repeating part's own power
  };

  bool fold(const Track& t, std::size_t first, std::size_t count, double lag, double foldMs, bool coherent, Folded& f) const {
    const std::size_t size = t.y[first].size();
    f.foldMs = foldMs;
    f.cells = static_cast<std::size_t>(std::clamp(std::lround(foldMs / 0.25), 24L, 200L));
    const std::size_t nb = f.cells;
    const std::size_t shift = coherent ? static_cast<std::size_t>(std::lround(lag * sliceRate / 1e3)) : 0;
    if (size <= shift + static_cast<std::size_t>(3.0 * foldMs * sliceRate / 1e3)) return false;
    const std::size_t m = size - shift;
    constexpr std::size_t kGroups = 6;
    std::vector<uint16_t> cell(m);
    std::vector<double> number(nb, 0.0), groupNumber(nb * kGroups, 0.0);
    for (std::size_t i = 0; i < m; ++i) {
      const double x = static_cast<double>(i) * 1e3 / sliceRate / foldMs;
      cell[i] = static_cast<uint16_t>(std::min(nb - 1, static_cast<std::size_t>((x - std::floor(x)) * static_cast<double>(nb))));
      number[cell[i]] += 1;
      groupNumber[i * kGroups / m * nb + cell[i]] += 1;
    }
    f.repeats.assign(count, std::vector<double>(nb, 0.0));
    f.power = f.repeats;
    f.chance.assign(count, 1.0);
    f.own.assign(count, 0.0);
    std::vector<std::complex<double>> z(nb);
    std::vector<double> g(nb * kGroups);
    std::vector<float> of(kGroups), all(nb);
    for (std::size_t s = 0; s < count; ++s) {
      const std::vector<cfloat>& y = t.y[first + s];
      std::vector<double>&q = f.repeats[s], &pw = f.power[s];
      std::fill(z.begin(), z.end(), std::complex<double>(0, 0));
      std::fill(g.begin(), g.end(), 0.0);
      double mean = 0;
      for (std::size_t i = 0; i < m; ++i) {
        const cfloat& u = y[i];
        const cfloat& v = y[i + shift];
        const double p = 0.5 * (std::norm(u) + std::norm(v));
        mean += p;
        g[i * kGroups / m * nb + cell[i]] += p;
        if (coherent) z[cell[i]] += std::complex<double>(v * std::conj(u));
      }
      mean = mean / static_cast<double>(m) + 1e-300;
      // The power over the period: in each cell the median of six parts of
      // the time, so that a crash of static does not count.
      for (std::size_t c = 0; c < nb; ++c) {
        for (std::size_t k = 0; k < kGroups; ++k) of[k] = static_cast<float>(g[k * nb + c] / std::max(1.0, groupNumber[k * nb + c]));
        all[c] = medianInPlace(of);
        pw[c] = all[c];
      }
      const double usual = std::max<double>(medianInPlace(all), 1e-30);
      for (double& v : pw) v = std::min(v / usual, 50.0);
      double chance = 0;
      if (coherent) {
        // What repeats has one phase all over the period (the slice's
        // frequency times the lag): turned to 0, chance is left in the
        // imaginary part.
        std::complex<double> sum;
        for (const auto& v : z) sum += v;
        const std::complex<double> turn = std::polar(1.0, -std::arg(sum));
        for (std::size_t c = 0; c < nb; ++c) {
          const std::complex<double> v = z[c] * turn / std::max(1.0, number[c]) / mean;
          q[c] = v.real();
          chance += v.imag() * v.imag();
        }
      } else {
        for (std::size_t c = 0; c < nb; ++c) q[c] = pw[c] - 1.0, all[c] = static_cast<float>(std::fabs(q[c]));
        const double sd = 1.4826 * medianInPlace(all);
        chance = sd * sd * static_cast<double>(nb);
      }
      // What repeats all through the period (a carrier, the lines of a
      // neighbour) says nothing about when: only what comes and goes
      // counts, and every slice alike, however strong.
      for (std::size_t c = 0; c < nb; ++c) all[c] = static_cast<float>(q[c]);
      const double always = medianInPlace(all);
      double squares = 1e-12;
      for (double& v : q) v -= always, squares += v * v;
      for (double& v : q) v /= std::sqrt(squares);
      f.chance[s] = std::min(chance / squares, 1.0);
      f.own[s] = mean * std::sqrt(std::max(squares - chance, 0.0) / static_cast<double>(nb));
    }
    return true;
  }

  // The mean of slices s0 to s1 (of `v`), each moved back by `slope` ms per
  // slice from the first one of the band.
  static std::vector<double> aligned(const Folded& f, const std::vector<std::vector<double>>& v, double slope, std::size_t first,
                                     std::size_t s0, std::size_t s1) {
    const std::size_t nb = f.cells;
    std::vector<double> p(nb, 0.0);
    for (std::size_t s = s0; s < s1; ++s) {
      double x = static_cast<double>(s - first) * slope / f.foldMs;
      x = (x - std::floor(x)) * static_cast<double>(nb);
      const std::size_t whole = static_cast<std::size_t>(x) % nb;
      const double part_ = x - std::floor(x), rest = 1.0 - part_;
      const double* w = v[s].data();
      std::size_t i = whole, j = whole + 1 == nb ? 0 : whole + 1;
      for (std::size_t c = 0; c < nb; ++c) {
        p[c] += rest * w[i] + part_ * w[j];
        if (++i == nb) i = 0;
        if (++j == nb) j = 0;
      }
    }
    for (double& x : p) x /= static_cast<double>(s1 - s0);
    return p;
  }
  static double energy(const std::vector<double>& p) {
    double e = 0;
    for (double x : p) e += x * x;
    return e;
  }
  static std::vector<double> smoothed(const std::vector<double>& v, std::size_t w) {
    const std::size_t nb = v.size();
    std::vector<double> o(nb, 0.0);
    for (std::size_t c = 0; c < nb; ++c)
      for (std::size_t k = 0; k < w; ++k) o[c] += v[(c + nb + k - w / 2) % nb] / static_cast<double>(w);
    return o;
  }

  // The slope (ms per kHz) along which slices a to b agree best: of their
  // mean, moved along it, the sum of squares is the largest (`best`; with
  // all of them at once, `atOnce`).
  double bestSlope(const Folded& f, std::size_t a, std::size_t b, double& best, double& atOnce) const {
    const std::size_t nb = f.cells, ns = b - a + 1;
    const double width = static_cast<double>(ns);
    // Up to a sweep over 7 kHz in the whole period.
    const double most = f.foldMs / 7.0;
    const double by = std::max(0.01, 0.5 * f.foldMs / static_cast<double>(nb) / width);
    atOnce = energy(aligned(f, f.repeats, 0.0, a, a, b + 1));
    best = atOnce;
    double slope = 0;
    // First every slope with the period in a quarter as many cells, then
    // finely about the best few.
    const std::size_t nc = std::max<std::size_t>(12, nb / 4);
    std::vector<float> rough(ns * nc, 0.0f), p(nc);
    for (std::size_t s = 0; s < ns; ++s)
      for (std::size_t c = 0; c < nb; ++c) rough[s * nc + c * nc / nb] += static_cast<float>(f.repeats[a + s][c]);
    const double wide = std::max(by, 0.5 * f.foldMs / static_cast<double>(nc) / width);
    std::vector<std::pair<double, double>> tried;
    for (double s = -most; s <= most; s += wide) {
      std::fill(p.begin(), p.end(), 0.0f);
      for (std::size_t k = 0; k < ns; ++k) {
        double x = static_cast<double>(k) * s / f.foldMs;
        x -= std::floor(x);
        std::size_t at = std::min(nc - 1, static_cast<std::size_t>(x * static_cast<double>(nc)));
        const float* r = rough.data() + k * nc;
        for (std::size_t c = 0; c < nc; ++c) {
          p[c] += r[at];
          if (++at == nc) at = 0;
        }
      }
      double v = 0;
      for (float x : p) v += static_cast<double>(x) * x;
      tried.emplace_back(v, s);
    }
    const std::size_t top = std::min<std::size_t>(4, tried.size());
    std::partial_sort(tried.begin(), tried.begin() + static_cast<std::ptrdiff_t>(top), tried.end(),
                      [](const auto& x, const auto& y) { return x.first > y.first; });
    for (std::size_t k = 0; k < top; ++k)
      for (double s = tried[k].second - wide; s <= tried[k].second + wide; s += by) {
        const double v = energy(aligned(f, f.repeats, s, a, a, b + 1));
        if (v > best) best = v, slope = s;
      }
    if (atOnce >= 0.93 * best) best = atOnce, slope = 0;
    return slope;
  }

  // Folds the band's slices over the period and decides what it is.
  // `coherent`: what repeats is the signal itself; else only its power (a
  // radar whose pulses change phase).
  Measured analyse(const Track& t, double lag, double multiples, bool coherent, double utc) const {
    Measured r;
    r.utc = utc;
    r.loHz = t.s.loHz;
    r.hiHz = t.s.hiHz;
    r.lagMs = lag;
    r.strength = t.strength;
    r.multiples = multiples;
    std::size_t first = 0, count = 0;
    for (std::size_t s = 0; s < t.y.size(); ++s) {
      const double f = t.firstHz + static_cast<double>(s) * kSliceStepHz;
      if (f < t.s.loHz - 600) ++first;
      else if (f <= t.s.hiHz + 600) ++count;
    }
    if (count < 4 || t.y[first].empty() || lag <= 0) return r;
    // DRM: the guard interval comes back after the useful symbol, once in
    // every whole one.
    double period = lag;
    if (coherent && multiples < 0.6)
      for (const DrmTiming& d : kDrm)
        if (std::fabs(lag - d.usefulMs) <= 0.2) {
          r.drmMode = d.mode;
          lag = d.usefulMs;
          period = d.symbolMs;
        }
    r.foldMs = period;
    Folded f;
    if (!fold(t, first, count, lag, period, coherent, f)) return r;
    // The slices the signal is in: something comes and goes there beyond
    // chance, within 12 dB of most (not the skirts of a strong signal, the
    // noise or a neighbour beside it).
    std::vector<float> own(f.own.begin(), f.own.end());
    std::nth_element(own.begin(), own.begin() + static_cast<std::ptrdiff_t>(count * 4 / 5), own.end());
    const double least = 0.063 * own[count * 4 / 5];
    auto in_ = [&](std::size_t s) { return s < count && f.chance[s] <= 0.7 && f.own[s] >= least; };
    std::size_t a = 0, b = count - 1;
    while (a + 3 < b && !(in_(a) && (in_(a + 1) || in_(a + 2)))) ++a;
    while (b > a + 3 && !(in_(b) && (in_(b - 1) || in_(b - 2)))) --b;
    const std::size_t ns = b - a + 1, nb = f.cells;
    r.widthKhz = static_cast<double>(ns) * kSliceStepHz / 1e3;
    double noise = 0;
    for (std::size_t s = a; s <= b; ++s) noise += f.chance[s] / static_cast<double>(ns);

    double best = 0, atOnce = 0;
    r.slope = bestSlope(f, a, b, best, atOnce);
    r.gain = best / std::max(atOnce, 1e-9);
    const std::vector<double> mean = aligned(f, f.repeats, r.slope, a, a, b + 1);
    r.together = (best - noise / static_cast<double>(ns)) / std::max(1.0 - noise, 0.02);
    r.snr = *std::max_element(mean.begin(), mean.end()) / std::sqrt(std::max(noise, 1e-9) / static_cast<double>(ns * nb));

    // At each moment of the period the usual slice: stations on top of some
    // of the slices do not sway it, as they do the mean.
    std::vector<std::vector<double>> each(ns);
    std::vector<float> peaks(ns), column(ns);
    for (std::size_t s = 0; s < ns; ++s) {
      each[s] = smoothed(aligned(f, f.repeats, r.slope, a, a + s, a + s + 1), nb >= 80 ? 5 : 3);
      peaks[s] = static_cast<float>(*std::max_element(each[s].begin(), each[s].end()));
    }
    std::vector<double> usual(nb);
    for (std::size_t c = 0; c < nb; ++c) {
      for (std::size_t s = 0; s < ns; ++s) column[s] = static_cast<float>(each[s][c]);
      usual[c] = medianInPlace(column);
    }
    const auto highest = std::max_element(usual.begin(), usual.end());
    r.agree = *highest / std::max<double>(medianInPlace(peaks), 1e-9);
    std::size_t within = 0;
    for (double v : usual) within += v >= 0.5 * *highest;
    r.share = static_cast<double>(within) / static_cast<double>(nb);
    // Several pulses alike, evenly spaced: the period is as much shorter (a
    // faint radar's was taken for a multiple of itself, or for the common
    // multiple of two neighbours').
    if (!r.drmMode) {
      const std::size_t top = static_cast<std::size_t>(highest - usual.begin());
      for (std::size_t k = 12; k >= 2 && r.parts == 1; --k) {
        if (period / static_cast<double>(k) < 4.0) continue;
        bool all = true;
        for (std::size_t j = 1; j < k && all; ++j) {
          double v = 0;
          const std::size_t at = top + (2 * j * nb + k) / (2 * k);
          for (std::size_t d = 0; d <= 4; ++d) v = std::max(v, usual[(at + nb + d - 2) % nb]);
          all = v >= 0.5 * *highest;
        }
        // (Not one broad stretch: between two pulses it is gone.)
        if (all && usual[(top + nb / (2 * k)) % nb] < 0.5 * *highest) r.parts = static_cast<int>(k);
      }
    }
    const std::vector<double> power = aligned(f, f.power, r.slope, a, a, b + 1), ps = smoothed(power, 3);
    std::vector<float> pm(power.begin(), power.end());
    r.contrast = *std::max_element(ps.begin(), ps.end()) / std::max<double>(medianInPlace(pm), 1e-3);

    // The lower slices against the upper ones, split at every place.
    r.split = r.together;
    if (ns >= 6) {
      const std::size_t w = std::max<std::size_t>(3, nb / 24) | 1;
      r.split = 1.0;
      for (std::size_t k = a + 3; k + 3 <= b + 1; ++k) {
        const std::vector<double> x = smoothed(aligned(f, f.repeats, r.slope, a, a, k), w),
                                  y = smoothed(aligned(f, f.repeats, r.slope, a, k, b + 1), w);
        double mx = 0, my = 0, xy = 0, xx = 0, yy = 0;
        for (std::size_t c = 0; c < nb; ++c) mx += x[c] / static_cast<double>(nb), my += y[c] / static_cast<double>(nb);
        for (std::size_t c = 0; c < nb; ++c) {
          xy += (x[c] - mx) * (y[c] - my);
          xx += (x[c] - mx) * (x[c] - mx);
          yy += (y[c] - my) * (y[c] - my);
        }
        r.split = std::min(r.split, xy / std::sqrt(xx * yy + 1e-30));
      }
    }
    decide(r, coherent);
    return r;
  }

  static void decide(Measured& r, bool coherent) {
    if (r.snr < 8 || r.widthKhz < 5 || r.parts > 1) return;
    if (r.drmMode) {
      if (r.widthKhz >= 6 && r.together >= 0.6 && r.split >= 0.6 && r.slope == 0 && r.share >= 0.1)
        r.kind = WideSignal::Kind::Drm, r.accepted = true;
      return;
    }
    if (r.multiples < 0.5) return;
    const bool narrow = narrowFrame(r.lagMs);
    // The mains, 50 times a second or 100: switching noise, at every
    // frequency at once, or nearly (a filter delays its edges a little).
    const bool mains = std::fabs(r.lagMs - 20.0) <= 0.1 || std::fabs(r.lagMs - 10.0) <= 0.05;
    const double sweep = std::fabs(r.slope) * r.widthKhz;
    // A sweep: in most slices one narrow pulse, a little later in each, so
    // that they line up along a slope better than all at once; and the power
    // follows it. It takes all of the period (a continuous sweep, 8 kHz and
    // wider) or a small part of it (a pulse). Over-the-horizon radars work
    // at HF.
    const bool sure = r.split >= 0.8 && r.agree >= 0.8;
    // (Less than 10 kHz of it: its lower and upper slices alike. Two signals
    // side by side that come back after the same time, a DSC call's 100 Bd
    // beside the 300 Hz start tone of a radiofax, line up along some slope
    // too: 0.1 at most, where the narrow radars recorded have 0.7 and more.
    // A wide one can be split by the path, and is let through.)
    const bool whole = r.widthKhz >= 10 || r.split >= 0.4;
    const bool continuous = whole && sweep >= 0.5 * r.foldMs && std::fabs(r.slope) * 7.9 <= r.foldMs && r.share <= 0.35 && r.gain >= 1.3 &&
                            r.agree >= 0.4 && (r.widthKhz >= 6 || (sure && r.snr >= 60)) && r.contrast >= (sure && r.gain >= 2 ? 1.15 : 1.3);
    const bool pulsed = sweep >= 0.6 && sweep <= 0.26 * r.foldMs && r.share <= 0.15 && r.snr >= 12 && r.widthKhz >= 6 && r.contrast >= 1.3 &&
                        (r.agree >= 0.75 || r.contrast >= 10) && (r.gain >= 1.3 || (r.gain >= 1.08 && r.contrast >= 8 && sure)) &&
                        !(mains && sweep < 1.5 && r.contrast < 10);
    if (r.slope != 0 && r.loHz >= 1.8e6 && (continuous || pulsed) && !(narrow && r.contrast < 5) && !(!coherent && r.contrast < 2.5)) {
      r.kind = WideSignal::Kind::Radar;
      r.accepted = true;
      return;
    }
    // (Pulses at every frequency at once are no signal: motors, an electric
    // fence, the mains.)
    // Known symbols: at one moment in every slice, for a good part of the
    // frame, the power the same all through it. (In it each slice has a
    // pattern of its own: they agree about the moment, not in detail.)
    if (coherent && !narrow && !mains && r.slope == 0 && r.snr >= 12 && r.contrast < 2.0 && r.share >= 0.14 && r.share <= 0.7 &&
        r.together >= 0.42 && r.split >= 0.6 && r.widthKhz >= 8) {
      r.kind = WideSignal::Kind::Data;
      r.accepted = true;
    }
  }

  // The time after which the slices' power repeats (0: none): a strong radar
  // whose pulses change phase from one to the next.
  double powerPeriod(const Track& t, double& multiples) const {
    multiples = 0;
    if (t.y.empty() || t.y[0].size() < static_cast<std::size_t>(sliceRate)) return 0;
    const std::size_t size = t.y[0].size();
    std::size_t nf = 2 * size;
    while (!isSmooth235(static_cast<long>(nf))) ++nf;
    auto fwd = sharedFft(static_cast<int>(nf), false), inv = sharedFft(static_cast<int>(nf), true);
    std::vector<cfloat> x(nf), f(nf);
    std::vector<double> acc(nf, 0.0);
    std::vector<float> p(size), tmp;
    for (const auto& y : t.y) {
      for (std::size_t i = 0; i < size; ++i) p[i] = std::norm(y[i]);
      tmp = p;
      const float usual = medianInPlace(tmp) + 1e-30f;
      double mean = 0;
      for (float& v : p) v = std::min(v / usual, 20.0f), mean += v / static_cast<double>(size);
      std::fill(x.begin(), x.end(), cfloat(0, 0));
      for (std::size_t i = 0; i < size; ++i) x[i] = cfloat(p[i] - static_cast<float>(mean), 0);
      fwd->run(x.data(), f.data());
      double total = 0;
      for (const cfloat& v : f) total += std::norm(v);
      for (std::size_t i = 0; i < nf; ++i) acc[i] += std::norm(f[i]) / (total + 1e-30);
    }
    for (std::size_t i = 0; i < nf; ++i) x[i] = cfloat(static_cast<float>(acc[i]), 0);
    inv->run(x.data(), f.data());
    const double ms = 1e3 / sliceRate, r0 = f[0].real();
    auto at = [&](double lag) {
      const long c = std::lround(lag / ms);
      float v = -1;
      for (long i = std::max(1L, c - 1); i <= c + 1; ++i) v = std::max(v, f[static_cast<std::size_t>(i)].real());
      return v / r0;
    };
    double best = 0, top = 0.12;
    for (double lag = kLagFrom; lag <= kLagTo; lag += ms)
      if (at(lag) > top) top = at(lag), best = lag;
    if (best <= 0) return 0;
    auto mean = [&](double v) {
      double sum = 0;
      int k = 1;
      for (; v * k <= kLagTo; ++k) sum += std::max(0.0f, static_cast<float>(at(v * k)));
      return k > 1 ? sum / (k - 1) : 0.0;
    };
    const double found = best;
    double whole = 0;
    for (int q = 1; q <= 12; ++q) whole = std::max(whole, found / q >= 3.5 ? mean(found / q) : 0.0);
    for (int q = 12; q >= 1; --q)
      if (found / q >= 3.5 && mean(found / q) >= 0.7 * whole) {
        best = found / q;
        break;
      }
    int last = 1;
    for (int k = 1; best * k <= kLagTo; ++k)
      if (at(best * k) >= 0.5 * top) last = k;
    multiples = std::min(1.0, mean(best) / top);
    const long c = std::lround(best * last / ms);
    double sum = 0, w = 0;
    for (long i = c - 2; i <= c + 2; ++i) {
      const double v = std::max(0.0f, f[static_cast<std::size_t>(i)].real());
      sum += v * static_cast<double>(i);
      w += v;
    }
    return w > 0 ? sum / w * ms / last : best;
  }

  // --- Serial modems, by their frames -------------------------------------------

  // Bins a to b (of this part), none counted more than the usual one, with
  // softened edges: their correlation with themselves at every lag, and at
  // each modem's frame.
  struct Within {
    std::vector<float> gain;
    float norm = 0;
  };
  Within within(std::size_t a, std::size_t b) const {
    Within w;
    const std::size_t m = b - a + 1;
    std::vector<float> tmp(powerSum.begin() + static_cast<std::ptrdiff_t>(a), powerSum.begin() + static_cast<std::ptrdiff_t>(b) + 1);
    const float med = medianInPlace(tmp) + 1e-30f;
    const double edge = std::max(2.0, 0.15 * static_cast<double>(m));
    w.gain.resize(m);
    double total = 0;
    for (std::size_t i = 0; i < m; ++i) {
      const double x = std::min(static_cast<double>(i) + 0.5, static_cast<double>(m - i) - 0.5) / edge;
      const double soft = x >= 1 ? 1.0 : 0.5 - 0.5 * std::cos(kPi * x);
      const float p = std::max(powerSum[a + i], 1e-30f);
      w.gain[i] = static_cast<float>(soft) * std::min(1.0f, med / p);
      total += static_cast<double>(p) * w.gain[i];
    }
    w.norm = total > 0 ? static_cast<float>(1.0 / total) : 0.0f;
    return w;
  }
  float atFrame(const Within& w, std::size_t a, std::size_t f) const {
    const FrameLag& l = frameLags[f];
    const cfloat* c = crossSum.data() + (l.hop - 1) * len + a;
    float re = 0, im = 0;
    for (std::size_t i = 0; i < std::min(w.gain.size(), l.turn.size()); ++i) {
      const cfloat& t = l.turn[i];
      re += w.gain[i] * (c[i].real() * t.real() - c[i].imag() * t.imag());
      im += w.gain[i] * (c[i].real() * t.imag() + c[i].imag() * t.real());
    }
    return std::sqrt(re * re + im * im) * l.weight * w.norm;
  }
  // The strongest at any other time (not at another modem's frame either: a
  // neighbour's).
  float elsewhere(const Within& w, std::size_t a, std::size_t f) {
    float most = 0;
    for (std::size_t m = 1; m <= hops; ++m) {
      if (lagsOf[m].empty()) continue;
      const cfloat* c = crossSum.data() + (m - 1) * len + a;
      std::fill(in.begin(), in.end(), cfloat(0, 0));
      for (std::size_t i = 0; i < w.gain.size(); ++i) in[i % nz] += c[i] * w.gain[i];
      subIfft->run(in.data(), out.data());
      for (const LagAt& l : lagsOf[m]) {
        const double lag = lagOf(l.i);
        if (lag < kLagFrom || std::fabs(lag - kModemFrames[f]) <= 1.6) continue;
        bool other = false;
        for (double t : kModemFrames) other = other || std::fabs(lag - t) <= 1.0;
        if (!other) most = std::max(most, std::abs(out[l.d]) * l.weight * w.norm);
      }
    }
    return most;
  }
  // How strongly `count` cells of kCellHz from bin `a0` repeat after frame f
  // (0 to 1), and with what phase: one for all of a modem, its carrier's
  // turns in a frame.
  std::vector<cfloat> cellsRepeat(long a0, std::size_t count, std::size_t f) const {
    const FrameLag& l = frameLags[f];
    const cfloat* c = crossSum.data() + (l.hop - 1) * len;
    const double off = (kModemFrames[f] - static_cast<double>(l.hop) * hopMs) / blockMs;
    std::vector<cfloat> r(count, cfloat(0, 0));
    for (std::size_t j = 0; j < count; ++j) {
      const long a = a0 + static_cast<long>(j * cellBins);
      if (a < 0 || a + static_cast<long>(cellBins) > static_cast<long>(len)) continue;
      cfloat sum(0, 0);
      float p = 0;
      for (std::size_t i = 0; i < cellBins; ++i) {
        sum += c[static_cast<std::size_t>(a) + i] * l.turn[i];
        p += powerSum[static_cast<std::size_t>(a) + i];
      }
      if (p <= 0) continue;
      const cfloat v = sum * cfloat(std::polar(1.0, 2.0 * kPi * std::fmod(static_cast<double>(a) * off, 1.0))) * (l.weight / p);
      r[j] = std::abs(v) > 1.0f ? v / std::abs(v) : v;
    }
    return r;
  }
  // The run of cells about cell `at` that repeat, half as strongly as the
  // usual one there (up to two in a row less: between an idle modem's lines).
  static bool runAbout(const std::vector<cfloat>& z, std::size_t at, std::size_t& lo, std::size_t& hi) {
    const std::size_t count = z.size();
    std::vector<float> c(count), s(count, 0.0f);
    for (std::size_t j = 0; j < count; ++j) c[j] = std::abs(z[j]);
    for (std::size_t j = 0; j < count; ++j) {
      const std::size_t x = j > 0 ? j - 1 : 0, y = std::min(count - 1, j + 1);
      for (std::size_t k = x; k <= y; ++k) s[j] += c[k] / static_cast<float>(y - x + 1);
    }
    std::vector<float> v(s.begin() + static_cast<std::ptrdiff_t>(at >= 5 ? at - 5 : 0),
                         s.begin() + static_cast<std::ptrdiff_t>(std::min(count, at + 6)));
    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(v.size() * 6 / 10), v.end());
    const float need = std::max(0.12f, 0.45f * v[v.size() * 6 / 10]);
    std::size_t start = count;
    for (std::size_t d = 0; d <= 4 && start == count; ++d) {
      if (at + d < count && s[at + d] >= need) start = at + d;
      else if (at >= d && s[at - d] >= need) start = at - d;
    }
    if (start == count) return false;
    lo = hi = start;
    for (std::size_t j = start, gap = 0; j > 0 && gap <= 2;) {
      if (s[--j] >= need) lo = j, gap = 0;
      else ++gap;
    }
    for (std::size_t j = start, gap = 0; j + 1 < count && gap <= 2;) {
      if (s[++j] >= need) hi = j, gap = 0;
      else ++gap;
    }
    // (The mean of three cells reaches one further than the signal.)
    if (hi - lo >= 4) {
      if (c[lo] < 0.6f * need) ++lo;
      if (c[hi] < 0.6f * need) --hi;
    }
    return true;
  }
  // How much more the two parts of a run add up to, cut where that is most,
  // than the whole: 1 for one signal, whose phase is the same all over.
  float apart(const std::vector<cfloat>& z, std::size_t lo, std::size_t hi) const {
    const std::size_t least = static_cast<std::size_t>(std::ceil(kModemMinHz / (static_cast<double>(cellBins) * binHz)));
    cfloat whole(0, 0), left(0, 0);
    for (std::size_t j = lo; j <= hi; ++j) whole += z[j];
    float best = 0;
    for (std::size_t j = lo; j < hi; ++j) {
      left += z[j];
      if (j - lo + 1 >= least && hi - j >= least) best = std::max(best, std::abs(left) + std::abs(whole - left));
    }
    return best / std::max(std::abs(whole), 1e-9f);
  }
  // Modems side by side with one frame, each with a phase of its own: the run
  // cut where its two parts add up to more than the whole, as long as that
  // is clearly so or it is too wide for one; what is left has `at` in it.
  void oneOf(const std::vector<cfloat>& z, std::size_t at, std::size_t& lo, std::size_t& hi) const {
    const double cellHz = static_cast<double>(cellBins) * binHz;
    const std::size_t least = static_cast<std::size_t>(std::ceil(kModemMinHz / cellHz)), most = static_cast<std::size_t>(kModemMaxHz / cellHz);
    for (int turn = 0; turn < 4 && hi - lo + 1 >= 2 * least; ++turn) {
      cfloat whole(0, 0), left(0, 0);
      for (std::size_t j = lo; j <= hi; ++j) whole += z[j];
      float best = 0;
      std::size_t cut = lo;
      for (std::size_t j = lo; j < hi; ++j) {
        left += z[j];
        if (j - lo + 1 < least || hi - j < least) continue;
        const float both = std::abs(left) + std::abs(whole - left);
        if (both > best) best = both, cut = j;
      }
      if (best <= 0 || (best < 1.25f * std::abs(whole) && hi - lo + 1 <= most)) return;
      if (at <= cut) hi = cut;
      else lo = cut + 1;
    }
  }

  // The modem about `hz` that repeats after frame f: its band.
  bool modemAbout(double hz, std::size_t f, double& loHz, double& hiHz) const {
    const double cellHz = static_cast<double>(cellBins) * binHz, first = binToHz(static_cast<double>(from));
    const std::size_t around = static_cast<std::size_t>(std::lround(2.5 * kModemMaxHz / cellHz)) | 1;
    const long a0 = std::lround((hz - first) / binHz - 0.5 * static_cast<double>(around * cellBins));
    std::vector<cfloat> z = cellsRepeat(a0, around, f);
    // (What repeats more strongly after another modem's frame is that one's:
    // two that overlap.)
    for (std::size_t g = 0; g < kModems; ++g) {
      if (std::fabs(kModemFrames[g] - kModemFrames[f]) < 5.0) continue;
      const std::vector<cfloat> o = cellsRepeat(a0, around, g);
      for (std::size_t j = 0; j < around; ++j)
        if (std::abs(o[j]) > 1.3f * std::abs(z[j]) + 0.05f) z[j] = 0;
    }
    std::size_t lo = 0, hi = 0;
    if (!runAbout(z, around / 2, lo, hi)) return false;
    // The skirts of a strong one repeat as it does, 30 dB and more below it:
    // neither a part of it nor a modem beside it.
    std::vector<float> level(around, 0.0f), v;
    for (std::size_t j = 0; j < around; ++j) {
      const long a = a0 + static_cast<long>(j * cellBins);
      if (a < 0 || a + static_cast<long>(cellBins) > static_cast<long>(len)) continue;
      for (std::size_t i = 0; i < cellBins; ++i) level[j] += powerSum[static_cast<std::size_t>(a) + i];
    }
    v.assign(level.begin() + static_cast<std::ptrdiff_t>(lo), level.begin() + static_cast<std::ptrdiff_t>(hi) + 1);
    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(v.size() * 8 / 10), v.end());
    const float usual = v[v.size() * 8 / 10];
    for (const float skirt : {kSkirt, 60.0f, 25.0f}) {
      for (std::size_t j = 0; j < around; ++j)
        if (level[j] < usual / skirt) z[j] = 0;
      if (!runAbout(z, around / 2, lo, hi)) return false;
      // Still too wide for one, and of one phase all over: one with its
      // skirts (50 dB over the noise they are 25 dB over it), not two side by
      // side; nearer to its body, then.
      if (static_cast<double>(hi - lo + 1) * cellHz <= kModemMaxHz || apart(z, lo, hi) >= 1.25f) break;
    }
    oneOf(z, around / 2, lo, hi);
    loHz = first + static_cast<double>(a0 + static_cast<long>(lo * cellBins)) * binHz;
    hiHz = first + static_cast<double>(a0 + static_cast<long>((hi + 1) * cellBins)) * binHz;
    return hiHz - loHz >= kModemMinHz && hiHz - loHz <= kModemMaxHz;
  }
  // How strongly the band repeats after frame f, and at most after any other
  // time (0, 0: not in this part).
  std::pair<float, float> repeatsAt(double loHz, double hiHz, std::size_t f) {
    const double first = binToHz(static_cast<double>(from));
    const long a = std::lround((loHz - first) / binHz), b = std::lround((hiHz - first) / binHz) - 1;
    if (a < 0 || b >= static_cast<long>(len) || b < a + 8) return {0.0f, 0.0f};
    const Within w = within(static_cast<std::size_t>(a), static_cast<std::size_t>(b));
    return {atFrame(w, static_cast<std::size_t>(a), f), elsewhere(w, static_cast<std::size_t>(a), f)};
  }

  // --- Shadows -------------------------------------------------------------------

  // A band's level: the mean power of a bin, the 80th percentile of its cells
  // (0: not in this part).
  float levelOf(double loHz, double hiHz) const {
    const double first = binToHz(static_cast<double>(from));
    const long a = std::max(0L, std::lround((loHz - first) / binHz)), b = std::min(static_cast<long>(powerSum.size()), std::lround((hiHz - first) / binHz));
    std::vector<float> v;
    for (long i = a; i + static_cast<long>(cellBins) <= b; i += static_cast<long>(cellBins)) {
      float p = 0;
      for (std::size_t k = 0; k < cellBins; ++k) p += powerSum[static_cast<std::size_t>(i) + k];
      v.push_back(p / static_cast<float>(cellBins));
    }
    if (v.empty()) return 0.0f;
    const auto k = v.begin() + static_cast<std::ptrdiff_t>(v.size() * 8 / 10);
    std::nth_element(v.begin(), k, v.end());
    return *k;
  }
  // The phase a band's signal has turned by after frame f.
  cfloat turnOf(double loHz, double hiHz, std::size_t f) const {
    const double first = binToHz(static_cast<double>(from));
    const long a = std::lround((loHz - first) / binHz);
    cfloat sum(0, 0);
    for (const cfloat& z : cellsRepeat(a, static_cast<std::size_t>(std::max(1L, std::lround((hiHz - loHz) / binHz / static_cast<double>(cellBins)))), f)) sum += z;
    return sum;
  }
  // Is what is in [lo, hi] a copy of what is in [strongLo, strongHi], moved in
  // frequency? Of the same blocks, its bins and those of the other, moved by
  // every possible amount: a copy agrees in phase over all its width, block
  // after block; two signals of one kind do not.
  bool copyOf(double lo, double hi, double strongLo, double strongHi) const {
    if (kept.size() < 20) return false;
    const long half = static_cast<long>(n) / 2;
    auto bin = [&](double hz) { return std::lround((hz - centre) / binHz) + half; };  // ascending
    long a = bin(lo), b = bin(hi);
    const long sa = bin(strongLo), sb = bin(strongHi);
    if (b - a > 256) a += (b - a - 256) / 2, b = a + 256;  // (its middle)
    if (b - a < 40 || sb - sa < 40) return false;
    const long from0 = std::min(sa - a, sb - b) - 24, to0 = std::max(sa - a, sb - b) + 24;
    if (to0 - from0 > 4000) return false;
    const std::size_t every = std::max<std::size_t>(1, kept.size() / 12);
    std::vector<cfloat> x(static_cast<std::size_t>(b - a)), y(static_cast<std::size_t>(b - a + to0 - from0));
    std::vector<float> agree(static_cast<std::size_t>(to0 - from0 + 1), 0.0f);
    int blocks = 0;
    auto at = [&](const Kept& k, long i) { return i < 0 || i >= static_cast<long>(n) ? cfloat(0, 0) : k.x[static_cast<std::size_t>((i + half) % static_cast<long>(n))]; };
    for (std::size_t q = 0; q < kept.size(); q += every, ++blocks) {
      float px = 0;
      for (std::size_t i = 0; i < x.size(); ++i) x[i] = at(kept[q], a + static_cast<long>(i)), px += std::norm(x[i]);
      for (std::size_t i = 0; i < y.size(); ++i) y[i] = at(kept[q], a + from0 + static_cast<long>(i));
      float py = 0;
      for (std::size_t i = 0; i < x.size(); ++i) py += std::norm(y[i]);
      for (std::size_t d = 0; d < agree.size(); ++d) {
        float re = 0, im = 0;
        for (std::size_t i = 0; i < x.size(); ++i) {
          const cfloat& u = x[i];
          const cfloat& v = y[i + d];
          re += u.real() * v.real() + u.imag() * v.imag();
          im += u.imag() * v.real() - u.real() * v.imag();
        }
        agree[d] += (re * re + im * im) / std::max(px * py, 1e-30f);
        if (d + x.size() < y.size()) py += std::norm(y[d + x.size()]) - std::norm(y[d]);
      }
    }
    const float most = *std::max_element(agree.begin(), agree.end()) / static_cast<float>(std::max(1, blocks));
    return most > std::max(0.045f, 5.0f / static_cast<float>(x.size()));
  }
  // Is a modem that repeats after frame f the shadow of one 23 dB and more
  // stronger: its skirt (beside it, turned by the same phase after a frame: the
  // receiver's products of one signal with itself), or a copy of it elsewhere
  // in the band (every 13.8 kHz either side of a very strong one, on a user's
  // receiver)? (`self`: not of itself.)
  bool shadowOf(double lo, double hi, std::size_t f, const ModemTrack* self) const {
    const float own = levelOf(lo, hi);
    if (own <= 0) return false;
    for (const ModemTrack& t : modems) {
      if (&t == self || std::fabs(kModemFrames[t.frame] - kModemFrames[f]) >= 5.0) continue;
      const float strong = levelOf(t.s.loHz, t.s.hiHz);
      if (strong < 16.0f * own) continue;
      // (Right beside it, 12 dB are enough: a part of it that its band, with
      // the fading of the path, did not take in.)
      const bool far = strong >= 200.0f * own;
      if (std::max(lo - t.s.hiHz, t.s.loHz - hi) < (far ? 4000.0 : 700.0)) {
        const cfloat x = turnOf(lo, hi, f), y = turnOf(t.s.loHz, t.s.hiHz, f);
        if (std::abs(x) > 0 && std::abs(y) > 0 && std::fabs(std::arg(x * std::conj(y))) < (far ? 0.5f : 0.35f)) return true;
      }
      if (strong >= 500.0f * own && copyOf(lo, hi, t.s.loHz, t.s.hiHz)) return true;
    }
    return false;
  }
  bool inShadow(double hz) const {
    return std::any_of(shadows.begin(), shadows.end(), [hz](const Shadow& s) { return hz > s.lo && hz < s.hi; });
  }

  void findModems(double utc) {
    if (powerSum.size() != len || len < sub) return;
    shadows.erase(std::remove_if(shadows.begin(), shadows.end(), [utc](const Shadow& s) { return s.until < utc; }), shadows.end());
    // Those followed: still there?
    for (ModemTrack& t : modems) {
      const auto [r, other] = repeatsAt(t.s.loHz, t.s.hiHz, t.frame);
      const bool good = t.accepted ? r >= 0.07f && r >= 1.3f * other : r >= 0.11f && r >= 2.0f * other;
      if (!good) continue;
      t.lastSeen = utc;
      ++t.seen;
      double lo = 0, hi = 0;
      if (modemAbout(0.5 * (t.s.loHz + t.s.hiHz), t.frame, lo, hi)) {
        // (Wider at once, narrower slowly: a notch of the path hides a part.
        // Not wider than one is: its neighbour's edge, then.)
        const bool one = std::max(hi, t.s.hiHz) - std::min(lo, t.s.loHz) <= kModemMaxHz;
        t.s.loHz += (!one || lo < t.s.loHz ? 0.5 : 0.1) * (lo - t.s.loHz);
        t.s.hiHz += (!one || hi > t.s.hiHz ? 0.5 : 0.1) * (hi - t.s.hiHz);
      }
      if (!t.accepted && t.seen >= (r >= 0.15f && r >= 2.5f * other ? 2 : 4)) {
        t.accepted = true;
        t.s.id = nextId++;
      }
    }
    // (Two that have grown over each other are one: the longer known.)
    for (std::size_t i = 0; i < modems.size(); ++i)
      for (std::size_t j = modems.size(); j-- > i + 1;)
        if (std::fabs(kModemFrames[modems[i].frame] - kModemFrames[modems[j].frame]) < 5.0 &&
            overlapShare(modems[i].s.loHz, modems[i].s.hiHz, modems[j].s.loHz, modems[j].s.hiHz) > 0.5) {
          if (modems[j].accepted && !modems[i].accepted) std::swap(modems[i], modems[j]);
          modems.erase(modems.begin() + static_cast<std::ptrdiff_t>(j));
        }
    // New ones: sub-bands that repeat after a frame, the strongest first.
    struct Look {
      float r;
      double hz;
      std::size_t f;
    };
    std::vector<Look> looks;
    for (std::size_t s = 0; s < subs; ++s) {
      const std::size_t a = s * step;
      const double mid = subCentre(s);
      const Within w = within(a, a + sub - 1);
      if (w.norm <= 0) continue;
      for (std::size_t f = 0; f < kModems; ++f) {
        const float r = atFrame(w, a, f);
        if (r < 0.08f) continue;
        bool known = false;
        for (const ModemTrack& t : modems) known = known || (t.frame == f && mid > t.s.loHz && mid < t.s.hiHz);
        if (!known && !inShadow(mid)) looks.push_back({r, mid, f});
      }
    }
    std::sort(looks.begin(), looks.end(), [](const Look& x, const Look& y) { return x.r > y.r; });
    for (const Look& k : looks) {
      double lo = 0, hi = 0;
      if (!modemAbout(k.hz, k.f, lo, hi)) continue;
      bool known = false;
      for (const ModemTrack& t : modems)
        known = known || overlapShare(lo, hi, t.s.loHz, t.s.hiHz) > (std::fabs(kModemFrames[t.frame] - kModemFrames[k.f]) < 5.0 ? 0.3 : 0.7);
      if (known || inShadow(0.5 * (lo + hi))) continue;
      const auto [r, other] = repeatsAt(lo, hi, k.f);
      const bool good = r >= 0.11f && r >= 2.0f * other;
      if (measuredFn) {
        Measured m;
        m.utc = utc, m.loHz = lo, m.hiHz = hi, m.lagMs = m.foldMs = kModemFrames[k.f], m.strength = r, m.gain = r / std::max(other, 1e-6f);
        m.kind = WideSignal::Kind::Modem, m.accepted = good;
        measuredFn(m);
      }
      if (!good) continue;
      ModemTrack x;
      x.frame = k.f;
      x.s.kind = WideSignal::Kind::Modem;
      x.s.periodMs = kModemFrames[k.f];
      x.s.loHz = lo;
      x.s.hiHz = hi;
      x.s.sinceUtc = since(lo, hi, utc);
      x.lastSeen = utc;
      x.seen = 1;
      if (r >= 0.2f && r >= 4.0f * other) {
        x.accepted = true;
        x.s.id = nextId++;
      }
      modems.push_back(x);
    }
    // Shadows of stronger ones: asked of each when it is new, and now and then
    // (the stronger one may be the later of the two).
    for (std::size_t i = 0; i < modems.size();) {
      ModemTrack& t = modems[i];
      if (t.lastSeen < utc || utc - t.lookedAt < (t.looked < 3 ? 0.9 : 10.0)) {
        ++i;
        continue;
      }
      t.lookedAt = utc;
      ++t.looked;
      if (shadowOf(t.s.loHz, t.s.hiHz, t.frame, &t)) {
        shadows.push_back({t.s.loHz - 300.0, t.s.hiHz + 300.0, utc + 15.0});
        modems.erase(modems.begin() + static_cast<std::ptrdiff_t>(i));
      } else {
        ++i;
      }
    }
    modems.erase(std::remove_if(modems.begin(), modems.end(),
                                [&](const ModemTrack& t) {
                                  const double hold = (t.accepted ? cfg.modemHoldSeconds : 1.1) +
                                                      (parts > 1 ? static_cast<double>(parts) * (cfg.windowSeconds + 1.0) : 0.0);
                                  const bool here = t.s.hiHz > binToHz(static_cast<double>(from)) && t.s.loHz < binToHz(static_cast<double>(from + len));
                                  return utc - t.lastSeen > hold && (parts == 1 || here);
                                }),
                 modems.end());
  }

  // --- Following them ----------------------------------------------------------

  static double overlapShare(double a0, double a1, double b0, double b1) {
    return (std::min(a1, b1) - std::max(a0, b0)) / std::max(1.0, std::min(a1 - a0, b1 - b0));
  }
  static bool samePeriod(double a, double b) {
    if (a <= 0 || b <= 0) return false;
    if (a < b) std::swap(a, b);
    const double q = std::round(a / b);
    return q <= 5 && std::fabs(a - q * b) <= 0.3 + 0.004 * a;
  }

  // Since when the band has held this much power: back from the newest frame
  // while it holds a quarter of what it has now (a signal far below the
  // noise: as far as the frames go).
  double since(double lo, double hi, double utc) const {
    const double cellHz = static_cast<double>(cellBins) * binHz, first = binToHz(static_cast<double>(from));
    const long c0 = std::max(0L, std::lround((lo - first) / cellHz)), c1 = std::min(static_cast<long>(cells), std::lround((hi - first) / cellHz));
    if (c1 <= c0 || frames.empty()) return utc;
    auto p = [&](const Frame& f) {
      double v = 0;
      for (long c = c0; c < c1; ++c) v += f.p[static_cast<std::size_t>(c)];
      return v;
    };
    double nowP = 0;
    const std::size_t k = std::min<std::size_t>(4, frames.size());
    for (std::size_t i = frames.size() - k; i < frames.size(); ++i) nowP += p(frames[i]) / static_cast<double>(k);
    double start = frames.back().utc;
    for (std::size_t i = frames.size(); i-- > 0;) {
      if (p(frames[i]) < 0.25 * nowP) break;
      start = frames[i].utc;
    }
    return start;
  }

  bool inPart(const Track& t) const {
    return t.s.hiHz > binToHz(static_cast<double>(from)) && t.s.loHz < binToHz(static_cast<double>(from + len));
  }

  void accept(Track& t, const Measured& m) {
    t.accepted = true;
    // (What was followed as a block without a name, or not decided yet, and
    // is mostly this.)
    for (Track& x : tracks)
      if (&x != &t && x.s.kind == WideSignal::Kind::Unknown && overlapShare(x.s.loHz, x.s.hiHz, t.s.loHz, t.s.hiHz) > 0.6) x.lastSeen = -1e18;
    t.lag = m.lagMs;
    t.s.kind = m.kind;
    t.s.periodMs = m.foldMs;
    t.s.sweepMsPerKhz = m.kind == WideSignal::Kind::Radar ? m.slope : 0;
    t.s.drmMode = m.drmMode;
    if (!t.s.id) t.s.id = nextId++;
    t.y.clear();
    t.bins.clear();
  }

  void evaluate(double utc) {
    const std::vector<Band> bands = repeatingBands();
    const std::vector<Flat> flats = flatBlocks();
    for (const Band& b : bands) {
      Track* t = nullptr;
      double best = 0.5;
      for (Track& x : tracks) {
        const double o = overlapShare(b.lo, b.hi, x.s.loHz, x.s.hiHz);
        if (o > best && (!x.repeats || samePeriod(x.lag, b.lag))) best = o, t = &x;
      }
      if (!t) {
        Track x;
        x.s.loHz = b.lo;
        x.s.hiHz = b.hi;
        x.s.sinceUtc = since(b.lo, b.hi, utc);
        x.firstSeen = utc;
        tracks.push_back(std::move(x));
        t = &tracks.back();
        openSlices(*t);
      } else if (!t->repeats) {
        // A flat block that turns out to repeat.
        t->tries = 0;
        t->rejected = false;
        if (t->s.kind == WideSignal::Kind::Unknown && t->y.empty()) openSlices(*t);
      }
      // (Its edges as seen so far: a fade shows less of it.)
      if (!t->accepted && (b.lo < t->s.loHz - 2500 || b.hi > t->s.hiHz + 2500)) {
        t->s.loHz = std::min(t->s.loHz, b.lo);
        t->s.hiHz = std::max(t->s.hiHz, b.hi);
        openSlices(*t);
      } else {
        const double w = t->accepted ? 0.2 : 0.5;
        t->s.loHz += w * (b.lo - t->s.loHz);
        t->s.hiHz += w * (b.hi - t->s.hiHz);
      }
      t->repeats = true;
      if (!t->accepted || t->s.kind == WideSignal::Kind::Unknown) t->lag = b.lag, t->multiples = b.multiples;
      t->strength = b.strength;
      t->lastSeen = utc;
      ++t->seen;
    }
    for (const Flat& f : flats) {
      Track* t = nullptr;
      double best = 0.5;
      for (Track& x : tracks) {
        // (One not decided yet only when it is the same band, not a modem
        // at its edge.)
        if (!x.accepted && (std::fabs(x.s.loHz - f.lo) > 2500 || std::fabs(x.s.hiHz - f.hi) > 2500)) continue;
        const double o = overlapShare(f.lo, f.hi, x.s.loHz, x.s.hiHz);
        if (o > best) best = o, t = &x;
      }
      bool good = flatEnough(f);
      // (Modems side by side, alike in level: their frames give them away.)
      for (const Band& b : bands)
        if (narrowFrame(b.lag) && overlapShare(b.lo, b.hi, f.lo, f.hi) > 0.5) good = false;
      if (measuredFn && (!t || !t->accepted)) {
        Measured m;
        m.utc = utc, m.loHz = f.lo, m.hiHz = f.hi;
        m.levelDb = f.level, m.spreadDb = f.spread, m.steadyDb = f.steady, m.cellDb = f.cell, m.edgeDb = f.edge, m.unevenDb = f.uneven;
        measuredFn(m);
      }
      if (t && t->accepted) {
        // (Energy where it was found: still there.)
        if (good || f.cell <= 0.8) t->lastSeen = utc;
        continue;
      }
      if (!good) continue;
      if (!t) {
        Track x;
        x.s.loHz = f.lo;
        x.s.hiHz = f.hi;
        x.s.sinceUtc = since(f.lo, f.hi, utc);
        x.firstSeen = utc;
        tracks.push_back(std::move(x));
        t = &tracks.back();
        openSlices(*t);
      }
      const bool same = std::fabs(f.lo - t->flat.lo) <= 1500 && std::fabs(f.hi - t->flat.hi) <= 1500;
      t->steadyEdges = same ? t->steadyEdges + 1 : 1;
      t->flat = f;
      if (!t->repeats) t->s.loHz = f.lo, t->s.hiHz = f.hi;
      t->lastSeen = utc;
    }
    for (Track& t : tracks) {
      if (t.lastSeen < utc || t.rejected) continue;
      const bool named = t.accepted && t.s.kind != WideSignal::Kind::Unknown;
      if (named) continue;
      const double have = t.y.empty() ? 0.0 : static_cast<double>(t.y[0].size()) / sliceRate;
      if (t.repeats && have >= 0.7 && utc > t.lastTry) {
        t.lastTry = utc;
        ++t.tries;
        Measured m = analyse(t, t.lag, t.multiples, true, utc);
        if (m.parts > 1) {
          const Measured x = analyse(t, t.lag / m.parts, 1.0, true, utc);
          if (x.accepted) m = x;
        }
        if (measuredFn) measuredFn(m);
        if (m.accepted) {
          // A faint one, or one only beginning, is looked at once more; the
          // clearer look counts.
          const bool clear = m.strength >= 0.3 && m.snr >= 60 && m.contrast >= 5;
          const bool twice = t.best.accepted && t.best.kind == m.kind && std::fabs(t.best.foldMs - m.foldMs) <= 0.004 * m.foldMs &&
                             std::fabs(t.best.slope - m.slope) <= std::max(0.1, 0.3 * std::fabs(m.slope));
          if (!clear && !twice) {
            t.best = m;
            continue;
          }
          if (twice && t.best.snr > m.snr) m = t.best;
          if (m.kind == WideSignal::Kind::Radar && m.contrast >= 4) {
            // (A radar whose pulses change phase repeats only now and then:
            // its power does every time.)
            double all = 0;
            const double p = powerPeriod(t, all);
            if (p > 0 && m.lagMs / p > 1.5 && samePeriod(m.lagMs, p)) {
              const Measured x = analyse(t, p, all, false, utc);
              if (measuredFn) measuredFn(x);
              if (x.accepted) m = x;
            }
          }
          accept(t, m);
          continue;
        }
      }
      if (!t.repeats && t.steadyEdges >= 3 && t.flat.cell <= 1.0 && have >= 1.0 && t.tries < 6) {
        ++t.tries;
        double multiples = 0;
        const double lag = powerPeriod(t, multiples);
        if (lag > 0) {
          const Measured m = analyse(t, lag, multiples, false, utc);
          if (measuredFn) measuredFn(m);
          if (m.accepted) {
            accept(t, m);
            continue;
          }
        }
      }
      if (!t.accepted && t.steadyEdges >= 4) {
        t.accepted = true;
        t.s.id = nextId++;
      }
      // Several modems side by side stay what they are.
      if (t.repeats && !t.accepted && t.tries >= 8) t.rejected = true, t.y.clear(), t.bins.clear();
    }
    tracks.erase(std::remove_if(tracks.begin(), tracks.end(),
                                [&](const Track& t) {
                                  const double hold = cfg.holdSeconds + (parts > 1 ? static_cast<double>(parts) * (cfg.windowSeconds + 1.0) : 0.0);
                                  return utc - t.lastSeen > hold && (parts == 1 || inPart(t));
                                }),
                 tracks.end());
    findModems(utc);
    list.clear();
    for (const Track& t : tracks)
      if (t.accepted) list.push_back(t.s);
    for (const ModemTrack& t : modems)
      if (t.accepted) list.push_back(t.s);
  }

  bool block(const cfloat* x, uint64_t number, double utc) {
    add(x, utc);
    if (keptBlocks > 0) {
      if (kept.size() >= keptBlocks) {
        Kept k = std::move(kept.front());
        kept.pop_front();
        k.x.assign(x, x + n);
        k.block = number;
        kept.push_back(std::move(k));
      } else {
        kept.push_back({std::vector<cfloat>(x, x + n), number});
      }
    }
    for (Track& t : tracks)
      if (!t.y.empty()) addSlices(t, x, number);
    if (++inQuarter < quarterBlocks) return false;
    inQuarter = 0;
    filled = std::min(filled + 1, kQuarters);
    if (filled >= 2) evaluate(utc);
    const bool looked = filled >= 2;
    if (parts > 1 && filled >= kQuarters) {
      startPart((part + 1) % parts);
      return looked;
    }
    quarter = (quarter + 1) % kQuarters;
    std::fill(power[quarter].begin(), power[quarter].end(), 0.0f);
    std::fill(cross[quarter].begin(), cross[quarter].end(), cfloat(0, 0));
    return looked;
  }

  void reset() {
    tracks.clear();
    modems.clear();
    shadows.clear();
    list.clear();
    kept.clear();
    startPart(0);
  }
};

WideSignalFinder::WideSignalFinder(double sampleRate, std::size_t fftSize) : WideSignalFinder(sampleRate, fftSize, Config()) {}
WideSignalFinder::WideSignalFinder(double sampleRate, std::size_t fftSize, const Config& config)
    : impl_(std::make_unique<Impl>(sampleRate, fftSize, config)) {}
WideSignalFinder::~WideSignalFinder() = default;

void WideSignalFinder::setCentre(double hz) {
  if (hz == impl_->centre) return;
  impl_->centre = hz;
  impl_->reset();
}

bool WideSignalFinder::addBlock(const cfloat* spectrum, uint64_t block, double utc) { return impl_->block(spectrum, block, utc); }

const std::vector<WideSignal>& WideSignalFinder::signals() const { return impl_->list; }

void WideSignalFinder::setMeasuredCallback(std::function<void(const Measured&)> fn) { impl_->measuredFn = std::move(fn); }

}  // namespace hfc
