#include "hfc/telegraph.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <deque>
#include <vector>

#include "hfc/dsp.hpp"

namespace hfc {

namespace {

constexpr double kBase = 3000.0;           // samples a second, complex
constexpr int kSpectrum = 512;             // 5.9 Hz a bin
constexpr double kMinShift = 60, kMaxShift = 1000;
constexpr double kMinBaud = 33, kMaxBaud = 210;
constexpr double kLookSeconds = 2.0;       // looked at again this often
constexpr double kKeepSeconds = 12.0;      // the changes of so long

// The usual rates, which a measurement within 0.7 % is.
constexpr double kRates[] = {36.0, 40.0, 45.45, 48.0, 50.0, 56.88, 64.0, 72.0, 75.0, 81.0, 96.0, 100.0, 110.0, 120.0, 125.0, 144.0, 150.0, 192.0, 200.0};
bool isUsual(double b) {
  return std::any_of(std::begin(kRates), std::end(kRates), [b](double r) { return std::fabs(b - r) <= 0.007 * r; });
}
double usualRate(double b) {
  for (double r : kRates)
    if (std::fabs(b - r) <= 0.007 * r) return r;
  return std::round(b * 100) / 100;
}

// The usual shifts, within 4 % or 5 Hz.
double usualShift(double s) {
  double best = std::round(s), err = 1e9;
  for (double u : {85.0, 125.0, 170.0, 200.0, 250.0, 300.0, 400.0, 425.0, 450.0, 500.0, 600.0, 850.0, 1000.0}) {
    const double e = std::fabs(s - u);
    if (e <= std::max(5.0, 0.04 * u) && e < err) best = u, err = e;
  }
  return best;
}

}  // namespace

std::string Telegraph::text() const {
  char b[64];
  std::snprintf(b, sizeof b, "F1B %.4g Bd, shift %.0f Hz", baud, shiftHz);
  return b;
}

struct TelegraphMeter::Impl {
  double rate, centre, width;
  int down;
  Nco nco;
  std::vector<float> taps;
  std::vector<cfloat> line;   // the low-pass's delay line
  std::size_t at = 0;
  int phase = 0;
  std::vector<cfloat> x;      // baseband, the latest kKeepSeconds
  double time = 0;            // of x's end, seconds
  double lookAt = 3.0;
  std::shared_ptr<const Fft> fft;
  std::vector<float> window;
  Telegraph last;
  double sure = 0;
  int looks = 0;

  Impl(double r, double c, double w) : rate(r), centre(c), width(w) {
    down = std::max(1, static_cast<int>(std::lround(r / kBase)));
    nco.setStep(-2.0 * kPi * c / r);
    const int n = 12 * down + 1;
    taps.resize(static_cast<std::size_t>(n));
    double sum = 0;
    for (int i = 0; i < n; ++i) {
      const double t = i - (n - 1) / 2.0, f = 1150.0 / r;
      const double win = 0.5 - 0.5 * std::cos(2 * kPi * (i + 0.5) / n);
      taps[static_cast<std::size_t>(i)] = static_cast<float>(win * (t == 0 ? 2 * f : std::sin(2 * kPi * f * t) / (kPi * t)));
      sum += taps[static_cast<std::size_t>(i)];
    }
    for (float& t : taps) t = static_cast<float>(t / sum);
    line.assign(taps.size(), cfloat(0, 0));
    fft = sharedFft(kSpectrum, false);
    window.resize(kSpectrum);
    for (int i = 0; i < kSpectrum; ++i) window[static_cast<std::size_t>(i)] = static_cast<float>(0.5 - 0.5 * std::cos(2 * kPi * i / kSpectrum));
  }

  void push(float a) {
    line[at] = a * nco.next();
    at = (at + 1) % line.size();
    if (++phase < down) return;
    phase = 0;
    cfloat s(0, 0);
    std::size_t j = at;
    for (float t : taps) {
      s += t * line[j];
      j = j + 1 == line.size() ? 0 : j + 1;
    }
    x.push_back(s);
    time += 1.0 / (rate / down);
  }

  // Two lines that hold most of the power; their frequencies.
  bool lines(double& low, double& high) const {
    std::vector<double> p(kSpectrum, 0.0);
    std::vector<cfloat> in(kSpectrum), out(kSpectrum);
    const std::size_t from = x.size() > static_cast<std::size_t>(6 * kBase) ? x.size() - static_cast<std::size_t>(6 * kBase) : 0;
    int count = 0;
    for (std::size_t i = from; i + kSpectrum <= x.size(); i += kSpectrum / 2, ++count) {
      for (int k = 0; k < kSpectrum; ++k) in[static_cast<std::size_t>(k)] = x[i + static_cast<std::size_t>(k)] * window[static_cast<std::size_t>(k)];
      fft->run(in.data(), out.data());
      for (int k = 0; k < kSpectrum; ++k) p[static_cast<std::size_t>((k + kSpectrum / 2) % kSpectrum)] += std::norm(out[static_cast<std::size_t>(k)]);
    }
    if (count < 4) return false;
    const double bin = kBase / kSpectrum;
    const int reach = std::min(kSpectrum / 2 - 4, static_cast<int>((std::min(width / 2, 1100.0)) / bin));
    const int a = kSpectrum / 2 - reach, b = kSpectrum / 2 + reach;
    std::vector<double> sorted(p.begin() + a, p.begin() + b + 1);
    std::nth_element(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() * 3 / 10), sorted.end());
    const double noise = 1.2 * sorted[sorted.size() * 3 / 10];
    // Peaks, smoothed over three bins (keying spreads a tone).
    auto at3 = [&](int k) { return p[static_cast<std::size_t>(k - 1)] + p[static_cast<std::size_t>(k)] + p[static_cast<std::size_t>(k + 1)]; };
    std::vector<int> peaks;
    for (int k = a + 2; k <= b - 2; ++k) {
      const double v = at3(k);
      if (v < 3 * 5.0 * noise) continue;
      bool top = true;
      for (int j = -4; j <= 4 && top; ++j)
        if (j && k + j > 0 && k + j < kSpectrum - 1) top = at3(k + j) < v || (at3(k + j) == v && j > 0);
      if (top) peaks.push_back(k);
    }
    if (peaks.size() < 2) return false;
    std::sort(peaks.begin(), peaks.end(), [&](int i, int j) { return at3(i) > at3(j); });
    auto exact = [&](int k) {
      double w = 0, sum = 0;
      for (int j = -2; j <= 2; ++j) {
        const double v = std::max(0.0, p[static_cast<std::size_t>(k + j)] - noise);
        w += v, sum += v * (k + j);
      }
      return ((w > 0 ? sum / w : k) - kSpectrum / 2) * bin;
    };
    // The strongest two that the emission is one of, or the middle of (what
    // else is in the channel may be stronger: a neighbour's).
    if (peaks.size() > 8) peaks.resize(8);
    double best = 0;
    for (std::size_t i = 0; i < peaks.size(); ++i)
      for (std::size_t j = i + 1; j < peaks.size(); ++j) {
        const double u = exact(std::min(peaks[i], peaks[j])), v = exact(std::max(peaks[i], peaks[j]));
        if (v - u < kMinShift - 3 || v - u > kMaxShift + 10) continue;
        if (std::min({std::fabs(u), std::fabs(v), std::fabs(0.5 * (u + v))}) > 70.0) continue;
        const double x1 = at3(peaks[i]), x2 = at3(peaks[j]);
        if (x2 < 0.04 * x1) continue;  // (14 dB: one of them in a fade)
        // Most of the power over the noise, between and about them, is theirs.
        double all = 0, theirs = 0;
        const double margin = std::max(45.0, 0.35 * (v - u));
        for (int k = a; k <= b; ++k) {
          const double f = (k - kSpectrum / 2) * bin, over = std::max(0.0, p[static_cast<std::size_t>(k)] - 1.5 * noise);
          if (f < u - margin || f > v + margin) continue;
          all += over;
          if (std::fabs(f - u) <= margin || std::fabs(f - v) <= margin) theirs += over;
        }
        if (theirs < 0.7 * all || x1 + x2 <= best) continue;
        best = x1 + x2, low = u, high = v;
      }
    return best > 0;
  }

  // x, of it only what lies between the tones and a little beyond.
  std::vector<cfloat> between(double low, double high) const {
    int n = static_cast<int>(x.size());
    while (n > 1 && !isSmooth235(n)) --n;
    std::vector<cfloat> in(x.end() - n, x.end()), f(static_cast<std::size_t>(n));
    sharedFft(n, false)->run(in.data(), f.data());
    const double bin = kBase / n, edge = 60.0, a = low - 90.0, b = high + 90.0;
    for (int k = 0; k < n; ++k) {
      const double hz = (k <= n / 2 ? k : k - n) * bin;
      const double out = hz < a ? a - hz : hz > b ? hz - b : 0.0;
      const double g = out >= edge ? 0.0 : 0.5 + 0.5 * std::cos(kPi * out / edge);
      f[static_cast<std::size_t>(k)] *= static_cast<float>(g / n);
    }
    sharedFft(n, true)->run(f.data(), in.data());
    return in;
  }

  Telegraph look() const {
    double low = 0, high = 0;
    if (!lines(low, high)) return {};
    const double shift = high - low;
    // Each tone's power, over 8 ms (longer for close tones, so that one does
    // not leak into the other). Wide apart they may be keyed faster.
    Telegraph t = measure(low, high, std::clamp(1.0 / shift, 0.0075, 0.0125));
    if (!t.found() && shift >= 380.0) t = measure(low, high, 0.0037);
    return t;
  }

  Telegraph measure(double low, double high, double windowSeconds) const {
    Telegraph t;
    const std::vector<cfloat> band = between(low, high);  // (a neighbour's keying kept out)
    double shift = high - low;
    const int len = static_cast<int>(std::lround(kBase * windowSeconds));
    const std::size_t n = band.size();
    std::vector<float> one(n), two(n);
    for (int k = 0; k < 2; ++k) {
      Nco mix;
      mix.setStep(-2.0 * kPi * (k ? high : low) / kBase);
      std::vector<cfloat> y(n);
      for (std::size_t i = 0; i < n; ++i) y[i] = band[i] * mix.next();
      cfloat sum(0, 0);
      std::vector<float>& e = k ? two : one;
      for (std::size_t i = 0; i < n; ++i) {
        sum += y[i];
        if (i >= static_cast<std::size_t>(len)) sum -= y[i - static_cast<std::size_t>(len)];
        e[i] = std::norm(sum);
      }
    }
    // Their usual levels when on (a fade can take one tone more than the
    // other): each tone against its own 90th percentile about then (one of
    // them may be on for an eighth of the time only).
    const std::size_t block = static_cast<std::size_t>(kBase);
    std::vector<float> g1(n / block + 1, 1.0f), g2 = g1, tmp;
    auto level = [&](const std::vector<float>& e, std::size_t b) {
      const std::size_t from = b > 0 ? (b - 1) * block : 0, to = std::min(n, (b + 2) * block);
      tmp.assign(e.begin() + static_cast<std::ptrdiff_t>(from), e.begin() + static_cast<std::ptrdiff_t>(to));
      if (tmp.empty()) return 1.0f;
      const auto k = tmp.begin() + static_cast<std::ptrdiff_t>(tmp.size() * 9 / 10);
      std::nth_element(tmp.begin(), k, tmp.end());
      return std::max(*k, 1e-20f);
    };
    for (std::size_t b = 0; b < g1.size(); ++b) {
      const float p = level(one, b), q = level(two, b);
      // (One that has not been on for a second has no level: 14 dB below the
      // other, as far as a fade may take it.)
      g1[b] = std::max(p, 0.04f * q), g2[b] = std::max(q, 0.04f * p);
    }
    // Which is on; how often it is clear; the moments it changes.
    std::vector<double> changes;
    std::size_t clear = 0, high1 = 0, counted = 0;
    int state = 0;
    float before = 0;
    double crossed = 0;
    for (std::size_t i = static_cast<std::size_t>(len); i < n; ++i) {
      const std::size_t b = i / block;
      const float p = one[i] / g1[b], q = two[i] / g2[b];
      const float d = (p - q) / std::max(p + q, 1e-9f);
      ++counted;
      if (std::fabs(d) > 0.5f && p + q > 0.25f) ++clear;
      if ((d > 0) != (before > 0)) crossed = static_cast<double>(i) - (before != d ? d / (d - before) : 0.0f);
      const int now = d > 0.4f ? 1 : d < -0.4f ? -1 : state;
      if (now != state) {
        if (state != 0) changes.push_back(crossed / kBase);
        state = now;
      }
      if (state > 0) ++high1;
      before = d;
    }
    if (counted < static_cast<std::size_t>(2 * kBase) || changes.size() < 40) return t;
    // The tones' frequencies: how fast the phase turns in the middle of each
    // stretch. (The lines of one that idles are those of its rhythm.)
    cfloat turn1(0, 0), turn2(0, 0);
    constexpr std::size_t kStep = 6;
    for (std::size_t k = 1; k < changes.size(); ++k) {
      const auto from = static_cast<std::size_t>(changes[k - 1] * kBase), to = static_cast<std::size_t>(changes[k] * kBase);
      if (to < from + 12) continue;
      // (The tones' powers lag by half their window.)
      const std::size_t lag = static_cast<std::size_t>(len) / 2, third = (to - from) / 4;
      const std::size_t a = from + third >= lag ? from + third - lag : 0, b = to - third >= lag ? to - third - lag : 0;
      const std::size_t mid = (from + to) / 2;
      const std::size_t block2 = mid / block;
      const bool first = one[mid] / g1[block2] > two[mid] / g2[block2];
      for (std::size_t i = a; i + kStep <= b && i + kStep < n; ++i) (first ? turn1 : turn2) += std::conj(band[i]) * band[i + kStep];
    }
    if (std::abs(turn1) > 0 && std::abs(turn2) > 0) {
      const double f1 = std::arg(turn1) * kBase / (2 * kPi * kStep), f2 = std::arg(turn2) * kBase / (2 * kPi * kStep);
      if (std::fabs(f1 - low) < 60 && std::fabs(f2 - high) < 60 && f2 > f1) low = f1, high = f2, shift = high - low;
    }
    const double share = static_cast<double>(high1) / static_cast<double>(counted);
    if (clear < counted * 6 / 10 || share < 0.12 || share > 0.88) return t;
    // The rate: in pieces of 4 s (so that a break costs little), how well
    // the changes lie on a grid of 1 / rate.
    std::vector<std::pair<std::size_t, std::size_t>> pieces;
    for (std::size_t i = 0; i < changes.size();) {
      std::size_t j = i;
      while (j < changes.size() && changes[j] - changes[i] < 4.0) ++j;
      if (j - i >= 12) pieces.emplace_back(i, j);
      i = j;
    }
    if (pieces.empty()) return t;
    const double step = 0.08;
    const int steps = static_cast<int>((kMaxBaud - kMinBaud) / step) + 1;
    std::vector<double> r(static_cast<std::size_t>(steps), 0.0);
    double weight = 0;
    for (const auto& [i, j] : pieces) {
      const std::size_t m = j - i;
      std::vector<std::complex<double>> z(m), w(m);
      for (std::size_t k = 0; k < m; ++k) {
        const double at0 = changes[i + k] - changes[i];
        z[k] = std::polar(1.0, 2 * kPi * kMinBaud * at0);
        w[k] = std::polar(1.0, 2 * kPi * step * at0);
      }
      for (int q = 0; q < steps; ++q) {
        double re = 0, im = 0;
        for (std::size_t k = 0; k < m; ++k) {
          re += z[k].real(), im += z[k].imag();
          const double zr = z[k].real() * w[k].real() - z[k].imag() * w[k].imag();
          z[k] = {zr, z[k].real() * w[k].imag() + z[k].imag() * w[k].real()};
        }
        r[static_cast<std::size_t>(q)] += std::hypot(re, im);
      }
      weight += static_cast<double>(m);
    }
    for (double& v : r) v /= weight;
    const double best = *std::max_element(r.begin(), r.end());
    if (best < 0.55) return t;
    double baud = 0, agree = 0;
    for (std::size_t i = 1; i + 1 < r.size(); ++i)
      // (A rate's multiples fit no better than itself; others, as three
      // quarters of it when the same letter comes again and again, fit less.)
      if (r[i] >= 0.92 * best && r[i] >= r[i - 1] && r[i] >= r[i + 1]) {
        const double den = r[i - 1] - 2 * r[i] + r[i + 1];
        const double at = kMinBaud + step * (static_cast<double>(i) + (den < 0 ? 0.5 * (r[i - 1] - r[i + 1]) / den : 0.0));
        // The slowest; but one nobody uses gives way to a usual one that fits
        // as well (a letter sent again and again fits 46.7 Bd as well as 50).
        if (baud > 0 && (isUsual(baud) || !isUsual(at) || r[i] < agree)) continue;
        baud = at, agree = r[i];
      }
    if (baud <= 0) return t;
    // Its shortest stretches: one bit. (Twice as long: half the rate, with a
    // stop bit of one and a half.)
    std::vector<double> gaps;
    for (std::size_t i = 1; i < changes.size(); ++i) gaps.push_back(changes[i] - changes[i - 1]);
    std::vector<double> sorted = gaps;
    std::nth_element(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() / 5), sorted.end());
    const double shortest = sorted[sorted.size() / 5] * baud;
    // (SITOR's phasing, 100 Bd on 170 Hz, has none shorter than two either.)
    const bool sitor = std::fabs(baud - 100.0) < 1.0 && std::fabs(shift - 170.0) < 25.0;
    if (shortest > 1.6 && shortest < 2.5 && sitor) {
    } else if (shortest > 1.6 && shortest < 2.5 && baud / 2 >= kMinBaud) baud /= 2;
    else if (shortest > 1.6 || shortest < 0.6) return t;  // (slower than any: Morse by frequency shift)
    std::size_t single = 0;
    double length = 0;
    for (double g : gaps)
      if (std::fabs(g * baud - 1.0) < 0.3) ++single, length += g * baud;
    // (One letter sent again and again, as some idle, fits several rates: its
    // single bits are as long as they should be at one of them only.)
    if (single < 3 || std::fabs(length / static_cast<double>(single) - 1.0) > 0.055) return t;
    t.baud = usualRate(baud);
    t.shiftHz = usualShift(shift);
    t.centreHz = 0.5 * (low + high);
    t.idle = single * 100 >= gaps.size() * 92;
    t.agree = agree;
    return t;
  }
};

TelegraphMeter::TelegraphMeter(double rate, double audioCentre, double widthHz) : impl_(std::make_unique<Impl>(rate, audioCentre, widthHz)) {}
TelegraphMeter::~TelegraphMeter() = default;

void TelegraphMeter::process(const float* audio, std::size_t n) {
  Impl& m = *impl_;
  for (std::size_t i = 0; i < n; ++i) m.push(audio[i]);
  if (m.time < m.lookAt) return;
  const double next = m.sure >= 10.0 ? 2 * kLookSeconds : kLookSeconds;
  m.lookAt = m.time + next;
  const std::size_t most = static_cast<std::size_t>(kKeepSeconds * kBase);
  if (m.x.size() > most) m.x.erase(m.x.begin(), m.x.end() - static_cast<std::ptrdiff_t>(most));
  const Telegraph t = m.look();
  ++m.looks;
  const bool same = t.found() && m.last.found() && t.baud == m.last.baud && std::fabs(t.shiftHz - m.last.shiftHz) <= 12.0 && std::fabs(t.centreHz - m.last.centreHz) <= 25.0;
  m.sure = same ? m.sure + next : 0.0;
  m.last = t;
}

const Telegraph& TelegraphMeter::now() const { return impl_->last; }
double TelegraphMeter::sureSeconds() const { return impl_->sure; }
int TelegraphMeter::looks() const { return impl_->looks; }

}  // namespace hfc
