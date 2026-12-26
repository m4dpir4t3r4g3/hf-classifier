#include "hfc/stanag4285.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <random>

#include "hfc/dsp.hpp"

namespace hfc {

namespace {

using cf = std::complex<float>;
constexpr int kFrame = 256, kSync = 80;
// The channel's taps, from kL0 to kL1 symbols about the timing (-1.25 to
// +2.5 ms); the equaliser's window, kM symbols either side; and the symbols
// taken either side of a frame for it.
constexpr int kL0 = -3, kL1 = 6, kM = 7, kPad = kM + 1;

// Solves A x = b (n x n, row by row; A is overwritten, b becomes x) by
// Gaussian elimination with partial pivoting; false when A is singular.
bool solveLinear(std::vector<std::complex<double>>& A, std::vector<std::complex<double>>& b, int n) {
  const auto at = [n](int r, int c) { return static_cast<std::size_t>(r * n + c); };
  for (int c = 0; c < n; ++c) {
    int piv = c;
    double top = std::abs(A[at(c, c)]);
    for (int r = c + 1; r < n; ++r)
      if (std::abs(A[at(r, c)]) > top) top = std::abs(A[at(r, c)]), piv = r;
    if (!(top > 1e-12)) return false;
    if (piv != c) {
      for (int k = 0; k < n; ++k) std::swap(A[at(c, k)], A[at(piv, k)]);
      std::swap(b[static_cast<std::size_t>(c)], b[static_cast<std::size_t>(piv)]);
    }
    for (int r = c + 1; r < n; ++r) {
      const std::complex<double> f = A[at(r, c)] / A[at(c, c)];
      if (f == 0.0) continue;
      for (int k = c; k < n; ++k) A[at(r, k)] -= f * A[at(c, k)];
      b[static_cast<std::size_t>(r)] -= f * b[static_cast<std::size_t>(c)];
    }
  }
  for (int r = n - 1; r >= 0; --r) {
    std::complex<double> s = b[static_cast<std::size_t>(r)];
    for (int k = r + 1; k < n; ++k) s -= A[at(r, k)] * b[static_cast<std::size_t>(k)];
    b[static_cast<std::size_t>(r)] = s / A[at(r, r)];
  }
  return true;
}

// The 80 synchronisation symbols: a 5-cell register from 1 1 0 1 0, its
// cell 4 sent (0 as +1, 1 as -1), cells 2 and 4 fed back.
std::array<float, kSync> makeSync() {
  std::array<float, kSync> s{};
  int st[5] = {1, 1, 0, 1, 0};
  for (int i = 0; i < kSync; ++i) {
    s[static_cast<std::size_t>(i)] = st[4] ? -1.0f : 1.0f;
    const int b = st[2] ^ st[4];
    for (int j = 4; j > 0; --j) st[j] = st[j - 1];
    st[0] = b;
  }
  return s;
}

// The scrambler's 176 phase indices (x 45 degrees): 9 cells all 1, sampled
// as 4 x cell 6 + 2 x cell 7 + cell 8, then shifted 3 times (cells 4 and 8
// fed back).
std::array<int, kFrame - kSync> makeScrambler() {
  std::array<int, kFrame - kSync> s{};
  int st[9] = {1, 1, 1, 1, 1, 1, 1, 1, 1};
  for (int i = 0; i < kFrame - kSync; ++i) {
    s[static_cast<std::size_t>(i)] = 4 * st[6] + 2 * st[7] + st[8];
    for (int k = 0; k < 3; ++k) {
      const int b = st[4] ^ st[8];
      for (int j = 8; j > 0; --j) st[j] = st[j - 1];
      st[0] = b;
    }
  }
  return s;
}

struct Tables {
  std::array<float, kSync> sync = makeSync();
  std::array<int, kFrame - kSync> scr = makeScrambler();
  std::array<cf, kFrame> known{};   // 0 at data
  std::vector<int> knownAt, dataAt;
  Tables() {
    for (int i = 0; i < kFrame; ++i) {
      if (i < kSync) {
        known[static_cast<std::size_t>(i)] = cf(sync[static_cast<std::size_t>(i)], 0);
        knownAt.push_back(i);
      } else if ((i - kSync) % 48 >= 32) {
        known[static_cast<std::size_t>(i)] = std::polar(1.0f, static_cast<float>(kPi / 4 * scr[static_cast<std::size_t>(i - kSync)]));
        knownAt.push_back(i);
      } else {
        dataAt.push_back(i);
      }
    }
  }
};
const Tables& tables() {
  static const Tables t;
  return t;
}

// Gray maps: a data symbol's label (its bits, the first sent the highest)
// to its phase index.
const int kGray2[2] = {0, 1};
const int kGray4[4] = {0, 1, 3, 2};
const int kGray8[8] = {1, 0, 2, 3, 6, 7, 5, 4};
const int* grayOf(int bits) { return bits == 1 ? kGray2 : bits == 2 ? kGray4 : kGray8; }

int parity(unsigned v) {
  v ^= v >> 4;
  v ^= v >> 2;
  v ^= v >> 1;
  return static_cast<int>(v & 1u);
}

// The code: K = 7, generators 133 and 171 octal (bit reversed: 0x6d, 0x4f),
// the newest bit in bit 0 of the register.
void encodeBit(unsigned& state, int u, int out[2]) {
  const unsigned reg = ((state << 1) | static_cast<unsigned>(u)) & 0x7fu;
  out[0] = parity(reg & 0x6du);
  out[1] = parity(reg & 0x4fu);
  state = reg & 0x3fu;
}

// Soft Viterbi over pairs of soft bits (+ for 0, 0 for an erasure); the
// share of the received (non-erased) bits its code words agree with.
double viterbiAgreement(const std::vector<float>& soft) {
  const std::size_t steps = soft.size() / 2;
  if (steps < 16) return 0;
  static const auto out = [] {
    std::array<std::array<std::array<int, 2>, 2>, 64> o{};
    for (unsigned s = 0; s < 64; ++s)
      for (int u = 0; u < 2; ++u) {
        unsigned st = s;
        int b[2];
        encodeBit(st, u, b);
        o[s][static_cast<std::size_t>(u)] = {b[0], b[1]};
      }
    return o;
  }();
  std::vector<float> metric(64, 0.0f), next(64);
  std::vector<std::array<unsigned char, 64>> from(steps);
  for (std::size_t t = 0; t < steps; ++t) {
    const float a = soft[2 * t], b = soft[2 * t + 1];
    std::fill(next.begin(), next.end(), -1e30f);
    for (unsigned s = 0; s < 64; ++s)
      for (int u = 0; u < 2; ++u) {
        const auto& o = out[s][static_cast<std::size_t>(u)];
        const float m = metric[s] + (o[0] ? -a : a) + (o[1] ? -b : b);
        const unsigned ns = ((s << 1) | static_cast<unsigned>(u)) & 0x3fu;
        if (m > next[ns]) next[ns] = m, from[t][ns] = static_cast<unsigned char>(s);
      }
    const float top = *std::max_element(next.begin(), next.end());
    for (unsigned s = 0; s < 64; ++s) metric[s] = next[s] - top;
  }
  unsigned s = static_cast<unsigned>(std::max_element(metric.begin(), metric.end()) - metric.begin());
  std::vector<int> bits(steps);
  for (std::size_t t = steps; t-- > 0;) {
    bits[t] = static_cast<int>(s & 1u);
    s = from[t][s];
  }
  unsigned st = 0;
  std::size_t agree = 0, total = 0;
  for (std::size_t t = 0; t < steps; ++t) {
    int o[2];
    encodeBit(st, bits[t], o);
    for (int j = 0; j < 2; ++j) {
      const float v = soft[2 * t + static_cast<std::size_t>(j)];
      if (v == 0) continue;
      ++total;
      agree += ((v > 0) == (o[j] == 0)) ? 1 : 0;
    }
  }
  // (The first steps decode before the decoder has its state: left out of
  // nothing; 1500 steps make them negligible.)
  return total ? static_cast<double>(agree) / static_cast<double>(total) : 0;
}

// The receiver's deinterleaver: 32 delay lines, line i holding incr x (31 -
// i) values, output i read from line (9 i) mod 32; the first 31 x incr x 32
// values out are its filling, dropped.
std::vector<float> deinterleave(const std::vector<float>& in, int incr) {
  std::vector<std::vector<float>> line(32);
  std::vector<std::size_t> pos(32, 0);
  for (int i = 0; i < 32; ++i) line[static_cast<std::size_t>(i)].assign(static_cast<std::size_t>(incr * (31 - i)), 0.0f);
  std::vector<float> out;
  const std::size_t fill = static_cast<std::size_t>(31 * incr * 32);
  std::array<float, 32> got{};
  std::size_t produced = 0;
  for (std::size_t g = 0; g + 32 <= in.size(); g += 32) {
    for (std::size_t i = 0; i < 32; ++i) {
      auto& l = line[i];
      if (l.empty()) {
        got[i] = in[g + i];
      } else {
        got[i] = l[pos[i]];
        l[pos[i]] = in[g + i];
        pos[i] = (pos[i] + 1) % l.size();
      }
    }
    for (std::size_t i = 0; i < 32; ++i, ++produced)
      if (produced >= fill) out.push_back(got[(9 * i) & 31u]);
  }
  return out;
}

}  // namespace

std::string Stanag4285Mode::describe() const {
  char b[240];
  if (found())
    std::snprintf(b, sizeof b,
                  "%s, %s (its code words agree with %.0f %% of the bits received, %.0f points more than by chance; the "
                  "next mode, %.0f)",
                  rate.c_str(), interleave.c_str(), 100 * agreement, 100 * lead, 100 * next);
  else if (bitsPerSymbol > 0)
    std::snprintf(b, sizeof b, "%s data, no coded mode clear (%d frames)",
                  bitsPerSymbol == 1 ? "BPSK" : bitsPerSymbol == 2 ? "QPSK" : "8-PSK", frames);
  else
    std::snprintf(b, sizeof b, "no mode clear (%d frames)", frames);
  return b;
}

Stanag4285Demodulator::Stanag4285Demodulator(double rate, double carrierHz) : rate_(rate), carrier_(carrierHz) {
  const double sps = rate / 2400.0;
  if (std::fabs(sps - std::round(sps)) > 1e-6 || sps < 2) return;
  sps_ = static_cast<int>(std::lround(sps));
  step_ = -2 * kPi * carrierHz / rate;
  const int n = 63;
  const double fc = 1500.0 / rate;
  double sum = 0;
  for (int i = 0; i < n; ++i) {
    const double m = i - (n - 1) / 2.0;
    const double h = m == 0 ? 2 * fc : std::sin(2 * kPi * fc * m) / (kPi * m);
    const double w = 0.54 - 0.46 * std::cos(2 * kPi * i / (n - 1));
    taps_.push_back(static_cast<float>(h * w));
    sum += h * w;
  }
  for (auto& t : taps_) t = static_cast<float>(t / sum);
  hist_.assign(2 * taps_.size(), {0, 0});
  box_.assign(static_cast<std::size_t>(sps_), {0, 0});
}

void Stanag4285Demodulator::process(const float* audio, std::size_t n) {
  if (sps_ == 0) return;
  const std::size_t nt = taps_.size();
  for (std::size_t i = 0; i < n; ++i) {
    const cf z(static_cast<float>(audio[i] * std::cos(phase_)), static_cast<float>(audio[i] * std::sin(phase_)));
    phase_ += step_;
    if (phase_ < -kPi) phase_ += 2 * kPi;
    histPos_ = (histPos_ + 1) % nt;
    hist_[histPos_] = hist_[histPos_ + nt] = z;
    cf y(0, 0);
    const cf* h = &hist_[histPos_ + 1];
    for (std::size_t k = 0; k < nt; ++k) y += taps_[k] * h[k];
    // One symbol's boxcar (summed afresh: a running sum would drift over a
    // long transmission).
    box_[boxPos_] = y;
    boxPos_ = (boxPos_ + 1) % box_.size();
    cf sum(0, 0);
    for (const cf& v : box_) sum += v;
    s_.push_back(sum);
  }
  const auto frameSamples = static_cast<long long>(kFrame * sps_);
  if (!locked_ && static_cast<long long>(s_.size()) >= (kAcquireFrames + 1) * frameSamples) {
    acquire();
    while (frameStart_ - consumed_ < 1) frameStart_ += frameSamples;  // a sample before it is looked at
  }
  if (!locked_) return;
  // Each frame with kPad symbols and a sample to spare after it (the
  // equaliser's window, and the timing checked a sample either way).
  while (frameStart_ + frameSamples + (kPad + 1) * sps_ <= consumed_ + static_cast<long long>(s_.size())) {
    demodulate(static_cast<std::size_t>(frameStart_ - consumed_));
    frameStart_ += frameSamples;
  }
  // Drop what no frame needs any more.
  const long long keep = frameStart_ - (kPad + 2) * sps_;
  if (keep - consumed_ > 4 * frameSamples) {
    s_.erase(s_.begin(), s_.begin() + static_cast<std::ptrdiff_t>(keep - consumed_));
    consumed_ = keep;
  }
}

// The frames, from the synchronisation: at every timing phase, the
// differential symbols (each times the one before, conjugated: the carrier's
// phase drops out) correlated with the sync's at every place in a frame,
// summed over the first frames.
void Stanag4285Demodulator::acquire() {
  const auto& T = tables();
  double bestScore = -1;
  int bestP = 0, bestO = 0;
  std::complex<double> bestC;
  const std::size_t symbols = s_.size() / static_cast<std::size_t>(sps_);
  for (int p = 0; p < sps_; ++p) {
    std::vector<cf> d(symbols, cf(0, 0));
    for (std::size_t k = 1; k + 1 < symbols; ++k) {
      const cf x = s_[static_cast<std::size_t>(p) + k * static_cast<std::size_t>(sps_)] *
                   std::conj(s_[static_cast<std::size_t>(p) + (k - 1) * static_cast<std::size_t>(sps_)]);
      const float m = std::abs(x);
      if (m > 0) d[k] = x / m;
    }
    for (int o = 0; o < kFrame; ++o) {
      std::complex<double> c(0, 0);
      for (int f = 0; f < kAcquireFrames; ++f)
        for (int n = 1; n < kSync; ++n) {
          const std::size_t k = static_cast<std::size_t>(o + kFrame * f + n);
          if (k < symbols) c += std::complex<double>(d[k]) * static_cast<double>(T.sync[static_cast<std::size_t>(n)] * T.sync[static_cast<std::size_t>(n - 1)]);
        }
      if (std::abs(c) > bestScore) bestScore = std::abs(c), bestP = p, bestO = o, bestC = c;
    }
  }
  symbolTurn_ = std::arg(bestC);
  frameStart_ = bestP + static_cast<long long>(sps_) * bestO;
  locked_ = true;
}

void Stanag4285Demodulator::demodulate(std::size_t at) {
  const auto& T = tables();
  struct Fit {
    double gain = -1;
    cf a;
    float w = 0;
    int shift = 0;
  } best;
  std::array<cf, kFrame> r{};
  for (int shift = -1; shift <= 1; ++shift) {
    std::array<cf, kFrame> rr{};
    for (int k = 0; k < kFrame; ++k) {
      const long long idx = static_cast<long long>(at) + shift + static_cast<long long>(sps_) * k;
      // Undo the carrier's offset found at the start, symbol by symbol (by
      // the symbol's index from the start).
      const double K = static_cast<double>(frameStart_ + shift + static_cast<long long>(sps_) * k) / sps_;
      rr[static_cast<std::size_t>(k)] = s_[static_cast<std::size_t>(idx)] * std::polar(1.0f, static_cast<float>(-symbolTurn_ * K));
    }
    // A gain and a phase ramp fitted to the known symbols (the ramp's step
    // from -0.08 to 0.08 rad a symbol: a residual offset of +-30 Hz).
    for (int wi = -40; wi <= 40; ++wi) {
      const float w = 0.002f * static_cast<float>(wi);
      cf a(0, 0);
      for (int i : T.knownAt)
        a += rr[static_cast<std::size_t>(i)] * std::conj(T.known[static_cast<std::size_t>(i)]) * std::polar(1.0f, -w * static_cast<float>(i));
      a /= static_cast<float>(T.knownAt.size());
      if (std::abs(a) > best.gain) best.gain = std::abs(a), best.a = a, best.w = w, best.shift = shift, r = rr;
    }
  }
  // The timing follows the best shift (the transmitter's clock and ours).
  frameStart_ += best.shift;
  if (!(best.gain > 0)) return;
  double mag = 0;
  for (int i : T.knownAt) mag += std::abs(r[static_cast<std::size_t>(i)]);
  coherenceSum_ += best.gain / std::max(1e-12, mag / static_cast<double>(T.knownAt.size()));
  // The frame with kPad symbols either side (the next frame's first ones
  // too), the ramp's phase taken out: x[k + kPad] for k from -kPad.
  std::array<std::complex<double>, kFrame + 2 * kPad> x{};
  for (int k = -kPad; k < kFrame + kPad; ++k) {
    const long long idx = static_cast<long long>(at) + best.shift + static_cast<long long>(sps_) * k;
    const double K = static_cast<double>(frameStart_ + static_cast<long long>(sps_) * k) / sps_;  // (frameStart_ has the shift now)
    if (idx < 0 || idx >= static_cast<long long>(s_.size())) continue;
    x[static_cast<std::size_t>(k + kPad)] = std::complex<double>(s_[static_cast<std::size_t>(idx)]) *
                                            std::polar(1.0, -symbolTurn_ * K - static_cast<double>(best.w) * k);
  }
  const auto X = [&x](int k) { return x[static_cast<std::size_t>(k + kPad)]; };
  // The channel: taps from kL0 to kL1 symbols around the timing, by least
  // squares from the known symbols whose neighbours are all known (the sync
  // and the inside of each probe), and the noise left over.
  constexpr int kH = kL1 - kL0 + 1;
  std::vector<std::complex<double>> A(kH * kH, 0.0), h(kH, 0.0);
  std::vector<int> rows;
  for (int k = -kL0 + 0; k < kSync; ++k)
    if (k - kL1 >= 0 && k - kL0 < kSync) rows.push_back(k);
  for (int p : {112, 160, 208})
    for (int k = p + kL1; k <= p + 15 + kL0; ++k) rows.push_back(k);
  auto coef = [&T](int k, int i) { return std::complex<double>(T.known[static_cast<std::size_t>(k - (kL0 + i))]); };
  for (int k : rows)
    for (int i = 0; i < kH; ++i) {
      for (int j = 0; j < kH; ++j) A[static_cast<std::size_t>(i * kH + j)] += std::conj(coef(k, i)) * coef(k, j);
      h[static_cast<std::size_t>(i)] += std::conj(coef(k, i)) * X(k);
    }
  bool equalised = solveLinear(A, h, kH);
  double noise = 0;
  if (equalised) {
    for (int k : rows) {
      std::complex<double> e = X(k);
      for (int i = 0; i < kH; ++i) e -= h[static_cast<std::size_t>(i)] * coef(k, i);
      noise += std::norm(e);
    }
    noise /= static_cast<double>(std::max<std::size_t>(1, rows.size() - kH));
  }
  // The MMSE equaliser over 2 kM + 1 symbols: R w = p with R = G G^H +
  // noise I, G the channel's matrix over the window, p its column of the
  // symbol wanted; its output divided by w^H p (unbiased), whose SINR is
  // w^H p / (1 - w^H p).
  constexpr int kN = 2 * kM + 1;
  std::vector<std::complex<double>> w(kN, 0.0);
  double beta = 0;
  if (equalised) {
    auto tap = [&h](int l) { return l >= kL0 && l <= kL1 ? h[static_cast<std::size_t>(l - kL0)] : std::complex<double>(0, 0); };
    std::vector<std::complex<double>> R(kN * kN, 0.0);
    for (int m1 = -kM; m1 <= kM; ++m1)
      for (int m2 = -kM; m2 <= kM; ++m2) {
        std::complex<double> s(0, 0);
        for (int j = -kM - kL1; j <= kM - kL0; ++j) s += tap(m1 - j) * std::conj(tap(m2 - j));
        if (m1 == m2) s += std::max(noise, 1e-9);
        R[static_cast<std::size_t>((m1 + kM) * kN + (m2 + kM))] = s;
      }
    for (int m = -kM; m <= kM; ++m) w[static_cast<std::size_t>(m + kM)] = tap(m);
    const auto p = w;
    equalised = solveLinear(R, w, kN);
    if (equalised) {
      std::complex<double> b(0, 0);
      for (int m = 0; m < kN; ++m) b += std::conj(w[static_cast<std::size_t>(m)]) * p[static_cast<std::size_t>(m)];
      beta = b.real();
      equalised = beta > 1e-3 && beta < 1;
    }
  }
  for (int i : T.dataAt) {
    std::complex<double> s(0, 0);
    if (equalised) {
      for (int m = -kM; m <= kM; ++m) s += std::conj(w[static_cast<std::size_t>(m + kM)]) * X(i + m);
      s /= beta;
    } else {
      s = X(i) / std::complex<double>(best.a);
    }
    data_.push_back(cf(s * std::polar(1.0, -kPi / 4 * T.scr[static_cast<std::size_t>(i - kSync)])));
  }
  // Soft bits are scaled by the frame's SINR (1 where no equaliser could be
  // made: a channel the known symbols do not fix).
  weight_.push_back(static_cast<float>(equalised ? beta / (1 - beta) : 1.0));
}

Stanag4285Mode Stanag4285Demodulator::decide() const {
  Stanag4285Mode m;
  m.frames = frames();
  if (m.frames == 0) return m;
  m.coherence = coherenceSum_ / m.frames;
  // The constellation: the smallest power of the data symbols' phases that
  // lines them up (2: BPSK, 4: QPSK, 8: 8-PSK).
  double c[4] = {0, 0, 0, 0};
  for (int k = 1; k <= 3; ++k) {
    std::complex<double> sum(0, 0);
    for (const cf& z : data_) {
      const double a = std::arg(z) * static_cast<double>(1 << k);
      sum += std::complex<double>(std::cos(a), std::sin(a));
    }
    c[k] = std::abs(sum) / static_cast<double>(data_.size());
  }
  for (int k = 1; k <= 3 && m.bitsPerSymbol == 0; ++k)
    if (c[k] >= 0.15) m.bitsPerSymbol = k;
  if (m.frames < kMinFrames) return m;
  struct Tried {
    double lead, agree;  // its agreement over its chance's; its agreement
    int bits, rep;
    bool longIl;
  };
  std::vector<Tried> tried;
  for (int bits = 1; bits <= 3; ++bits) {
    const int* gray = grayOf(bits);
    const int labels = 1 << bits;
    const int slots = bits == 3 ? 4 : bits;  // 8-PSK: an erasure after its 3 bits
    std::vector<float> soft;
    soft.reserve(data_.size() * static_cast<std::size_t>(slots));
    for (std::size_t j = 0; j < data_.size(); ++j) {
      const float wgt = weight_[j / kDataPerFrame];
      float d[8];
      for (int l = 0; l < labels; ++l)
        d[l] = std::norm(data_[j] - std::polar(1.0f, static_cast<float>(2 * kPi / labels * gray[l])));
      for (int b = bits - 1; b >= 0; --b) {
        float d0 = 1e30f, d1 = 1e30f;
        for (int l = 0; l < labels; ++l) ((l >> b) & 1 ? d1 : d0) = std::min((l >> b) & 1 ? d1 : d0, d[l]);
        soft.push_back(0.5f * wgt * (d1 - d0));
      }
      if (bits == 3) soft.push_back(0.0f);
    }
    for (int il = 0; il < 2; ++il) {
      const bool longIl = il == 0;
      const int incr = (longIl ? 12 : 1) * slots;
      // Enough frames after the deinterleaver's filling: 93 (long) or 8.
      if (m.frames < (longIl ? 93 : 8) + 16) continue;
      const auto di = deinterleave(soft, incr);
      for (int rep : {1, 2, 4, 8}) {
        if (rep > 1 && bits != 1) break;
        std::vector<float> pairs;
        for (std::size_t g = 0; g + 2 * static_cast<std::size_t>(rep) <= di.size() && pairs.size() < 3000; g += 2 * static_cast<std::size_t>(rep)) {
          float a = 0, b = 0;
          for (int k = 0; k < rep; ++k) a += di[g + 2 * static_cast<std::size_t>(k)], b += di[g + 2 * static_cast<std::size_t>(k) + 1];
          pairs.push_back(a), pairs.push_back(b);
        }
        if (pairs.size() < 400) continue;
        // Its chance: the same soft bits decoded in a shuffled order (no
        // code word left in them). A Viterbi decoder fits random input to
        // 83 % of its bits, and 89 % where a quarter are erasures (8-PSK):
        // each mode is judged by how far it beats its own chance.
        std::vector<float> shuffled = pairs;
        std::mt19937 rng(7);
        std::shuffle(shuffled.begin(), shuffled.end(), rng);
        const double agree = viterbiAgreement(pairs);
        tried.push_back({agree - viterbiAgreement(shuffled), agree, bits, rep, longIl});
      }
    }
  }
  if (tried.size() < 3) return m;
  std::sort(tried.begin(), tried.end(), [](const Tried& a, const Tried& b) { return a.lead > b.lead; });
  std::vector<double> all;
  for (const auto& t : tried) all.push_back(t.lead);
  std::nth_element(all.begin(), all.begin() + static_cast<long>(all.size() / 2), all.end());
  m.median = all[all.size() / 2];
  m.agreement = tried[0].agree;
  m.lead = tried[0].lead;
  m.next = tried[1].lead;
  if (m.lead - std::max(0.0, m.median) >= kMinLead && m.lead - m.next >= kMinMargin) {
    static const char* bpsk[] = {"", "600 bps", "300 bps", "", "150 bps", "", "", "", "75 bps"};
    m.rate = tried[0].bits == 1 ? bpsk[tried[0].rep] : tried[0].bits == 2 ? "1200 bps" : "2400 bps";
    m.interleave = tried[0].longIl ? "long interleave" : "short interleave";
    m.bitsPerSymbol = tried[0].bits;
  }
  return m;
}

std::vector<std::complex<double>> stanag4285Symbols(int bitsPerSymbol, bool longInterleave, int repetition, int frames,
                                                    unsigned seed) {
  const auto& T = tables();
  std::mt19937 rng(seed);
  const int slots = bitsPerSymbol == 3 ? 4 : bitsPerSymbol;
  const int incr = (longInterleave ? 12 : 1) * slots;
  // Coded bits: random data, encoded; each pair repeated.
  const std::size_t need = static_cast<std::size_t>(frames) * 128 * static_cast<std::size_t>(slots) + 64;
  std::vector<int> coded;
  unsigned st = 0;
  while (coded.size() < need) {
    int o[2];
    encodeBit(st, static_cast<int>(rng() & 1u), o);
    for (int k = 0; k < repetition; ++k) coded.push_back(o[0]), coded.push_back(o[1]);
  }
  // The interleaver, the dual of the deinterleaver: value i of each 32 into
  // line (9 i) mod 32, line j delayed by incr x j.
  std::vector<std::vector<int>> line(32);
  std::vector<std::size_t> pos(32, 0);
  for (int j = 0; j < 32; ++j) line[static_cast<std::size_t>(j)].assign(static_cast<std::size_t>(incr * j), 0);
  std::vector<int> sent;
  for (std::size_t g = 0; g + 32 <= coded.size(); g += 32) {
    std::array<int, 32> in{};
    for (std::size_t i = 0; i < 32; ++i) in[(9 * i) & 31u] = coded[g + i];
    for (std::size_t j = 0; j < 32; ++j) {
      auto& l = line[j];
      if (l.empty()) {
        sent.push_back(in[j]);
      } else {
        sent.push_back(l[pos[j]]);
        l[pos[j]] = in[j];
        pos[j] = (pos[j] + 1) % l.size();
      }
    }
  }
  const int* gray = grayOf(bitsPerSymbol);
  std::vector<std::complex<double>> out;
  std::size_t c = 0;
  for (int f = 0; f < frames; ++f)
    for (int i = 0; i < kFrame; ++i) {
      if (T.known[static_cast<std::size_t>(i)] != cf(0, 0)) {
        out.push_back(std::complex<double>(T.known[static_cast<std::size_t>(i)]));
        continue;
      }
      int label = 0;
      for (int b = 0; b < bitsPerSymbol; ++b) label = (label << 1) | (c < sent.size() ? sent[c++] : 0);
      if (bitsPerSymbol == 3) ++c;  // the punctured slot
      out.push_back(std::polar(1.0, kPi / 4 * (gray[label] * (8 >> bitsPerSymbol) + T.scr[static_cast<std::size_t>(i - kSync)])));
    }
  return out;
}

}  // namespace hfc
