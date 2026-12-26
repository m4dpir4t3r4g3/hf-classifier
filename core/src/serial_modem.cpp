#include "hfc/serial_modem.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "hfc/dsp.hpp"

namespace hfc {

namespace {

// MIL-STD-188-110A's preamble (Mil110aPreamble): a channel symbol's 8
// tribits (sent 4 times), the 32-tribit scrambler added to them, a
// segment's fixed start, and D1 and D2 for each data rate and interleaver
// (the standard's Table XI; none for 4800 bps with the long interleaver).
const int kChannelTribits[8][8] = {{0, 0, 0, 0, 0, 0, 0, 0}, {0, 4, 0, 4, 0, 4, 0, 4}, {0, 0, 4, 4, 0, 0, 4, 4},
                                   {0, 4, 4, 0, 0, 4, 4, 0}, {0, 0, 0, 0, 4, 4, 4, 4}, {0, 4, 0, 4, 4, 0, 4, 0},
                                   {0, 0, 4, 4, 4, 4, 0, 0}, {0, 4, 4, 0, 4, 0, 0, 4}};
const int kSyncScrambler[32] = {7, 4, 3, 0, 5, 1, 5, 0, 2, 2, 1, 1, 5, 7, 4, 3, 5, 0, 2, 6, 2, 1, 6, 2, 0, 0, 5, 0, 5, 2, 6, 6};
const int kSegmentStart[9] = {0, 1, 3, 0, 1, 3, 1, 2, 0};
struct PreambleRate {
  int d1, d2;
  const char* rate;
  bool longInterleave;
};
const PreambleRate kPreambleRates[] = {
    {7, 6, "4800 bps", false}, {6, 4, "2400 bps", false}, {4, 4, "2400 bps", true}, {6, 5, "1200 bps", false},
    {4, 5, "1200 bps", true},  {6, 6, "600 bps", false},  {4, 6, "600 bps", true},  {6, 7, "300 bps", false},
    {4, 7, "300 bps", true},   {7, 4, "150 bps", false},  {5, 4, "150 bps", true},  {7, 5, "75 bps", false},
    {5, 5, "75 bps", true},    {7, 7, "2400 bps digital voice", false}};
constexpr int kSegment = 480;              // symbols, 200 ms
constexpr double kMinPreambleScore = 30;   // |X|^2 / N of a segment (about exponential(1) without one)

int preambleTribit(int value, int i) { return (kChannelTribits[value][i % 8] + kSyncScrambler[i % 32]) % 8; }

// A segment's count, from its three count symbols (4 plus two bits each).
int countOf(const int* v) { return ((v[0] - 4) << 4) | ((v[1] - 4) << 2) | (v[2] - 4); }

// STANAG 4285's synchronisation: the 31-chip m-sequence of x^5 + x^2 + 1,
// extended to 80 symbols, a 0 sent at phase 0 and a 1 at phase pi. (At the
// phase that fitted the user's recordings best; a few chips off costs only
// the chips at the ends.)
std::vector<std::complex<double>> stanag4285() {
  std::vector<int> b = {1, 0, 0, 0, 0};
  while (b.size() < 36) b.push_back(b[b.size() - 5] ^ b[b.size() - 3]);
  std::vector<std::complex<double>> s(256, 0.0);
  for (int i = 0; i < 80; ++i) s[i] = b[(i + 5) % 31] == 0 ? 1.0 : -1.0;
  return s;
}

// STANAG 4529 (STANAG 4285 at 1200 Bd, its band 1240 Hz): the same 80-symbol
// synchronisation sequence at the start of every 256-symbol frame
// (213.3 ms). Checked on the Signal Identification Wiki's samples
// (2026-12-04): the m-sequence's 79 differential symbols agree with 99.7 %
// and 99.8 % of the folded ones on two of them and 89 % on a third; the
// other two do not fold at 1200 Bd at all.
std::vector<std::complex<double>> stanag4529() { return stanag4285(); }

// STANAG 4539 (MIL-STD-188-110 Appendix C): 256 data symbols and a 31-symbol
// mini-probe a frame (287 symbols, 119.6 ms, 2400 Bd); the probe the 16-symbol
// Frank sequence (phase 2 pi i j / 4, i and j 0 to 3) sent cyclically. Read
// from the Signal Identification Wiki's samples (2026-12-04): folded at 287
// symbols, two of them (8000 and 9600 bps, different stations) show the same
// 30 differential symbols, steps of 0, pi/2, pi and 3 pi/2 four at a time,
// which is that sequence (a 4-symbol shift of it is the same as a common
// rotation, so where in it the probe starts does not matter here).
std::vector<std::complex<double>> stanag4539() {
  std::vector<std::complex<double>> s(287, 0.0);
  for (int k = 0; k < 31; ++k) {
    const int i = (k % 16) / 4, j = k % 4;
    s[static_cast<std::size_t>(k)] = std::polar(1.0, kPi / 2 * ((i * j) % 4));
  }
  return s;
}

// MIL-STD-188-110A's data scrambler: 160 tribits.
std::vector<int> scrambler110a() {
  std::vector<int> out;
  unsigned st = 0xBAD;
  for (int i = 0; i < 160; ++i) {
    for (int k = 0; k < 8; ++k) {
      const unsigned leaving = (st >> 11) & 1u;
      st = (st << 1) & 0xFFFu;
      if (leaving) st ^= 0x053u;  // cells 0, 1, 4 and 6
    }
    out.push_back(static_cast<int>(st & 7u));
  }
  return out;
}

// Its probes over the period both the frame and the scrambler repeat in:
// known symbols (tribit 0, so the scrambler's own) after `unknown` data
// symbols in each frame.
std::vector<std::complex<double>> mil110a(int unknown, int known) {
  const int frame = unknown + known;
  int period = frame;
  while (period % 160 != 0) period += frame;
  const auto scr = scrambler110a();
  std::vector<std::complex<double>> s(static_cast<std::size_t>(period), 0.0);
  for (int k = 0; k < period; ++k)
    if (k % frame >= unknown) s[static_cast<std::size_t>(k)] = std::polar(1.0, kPi / 4 * scr[static_cast<std::size_t>(k % 160)]);
  return s;
}

}  // namespace

const std::vector<KnownSymbolPattern>& knownSymbolPatterns() {
  static const std::vector<KnownSymbolPattern> p = {
      {"STANAG 4285", "its 80-symbol synchronisation sequence, every 106.7 ms (2400 Bd)", 2400, stanag4285()},
      {"MIL-STD-188-110A", "its probes: 16 known symbols after every 32 data symbols (2400 Bd; 2400 or 4800 bps)", 2400,
       mil110a(32, 16)},
      {"MIL-STD-188-110A", "its probes: 20 known symbols after every 20 data symbols (2400 Bd; 150 to 1200 bps)", 2400,
       mil110a(20, 20)},
      {"STANAG 4529", "its 80-symbol synchronisation sequence, every 213.3 ms (1200 Bd)", 1200, stanag4529()},
      {"STANAG 4539", "its 31-symbol mini-probes, every 119.6 ms (2400 Bd)", 2400, stanag4539()},
  };
  return p;
}

std::vector<int> mil110aPreamble(int d1, int d2, int segments) {
  std::vector<int> out;
  for (int count = segments - 1; count >= 0; --count) {
    const int values[15] = {0, 1, 3, 0, 1, 3, 1, 2, 0, d1, d2, 4 | ((count >> 4) & 3), 4 | ((count >> 2) & 3), 4 | (count & 3), 0};
    for (int v : values)
      for (int i = 0; i < 32; ++i) out.push_back(preambleTribit(v & 7, i));
  }
  return out;
}

std::string Mil110aPreamble::describe() const {
  char b[200];
  std::snprintf(b, sizeof b, "%s, %s (D1 %d, D2 %d; %d segments, counted down %d to %d)", rate.c_str(), interleave.c_str(), d1,
                d2, segments, firstCount, lastCount);
  return b;
}

Mil110aPreamble readMil110aPreamble(const std::complex<float>* samples, std::size_t n, int sps, double centreHz) {
  Mil110aPreamble out;
  if (sps < 1 || n < static_cast<std::size_t>(sps) * 2 * kSegment) return out;
  // A segment's known symbols (its first 9 channel symbols and its last),
  // and the differential symbols of those in a row.
  std::vector<int> seg(kSegment, -1);
  for (int b = 0; b < 9; ++b)
    for (int i = 0; i < 32; ++i) seg[static_cast<std::size_t>(32 * b + i)] = preambleTribit(kSegmentStart[b], i);
  for (int i = 0; i < 32; ++i) seg[static_cast<std::size_t>(448 + i)] = preambleTribit(0, i);
  std::vector<long> at;
  std::vector<cfloat> expect;
  for (int k = 1; k < kSegment; ++k)
    if (seg[static_cast<std::size_t>(k)] >= 0 && seg[static_cast<std::size_t>(k - 1)] >= 0) {
      at.push_back(k);
      expect.push_back(std::polar(1.0f, static_cast<float>(kPi / 4 * (seg[static_cast<std::size_t>(k)] - seg[static_cast<std::size_t>(k - 1)]))));
    }
  // A D or count symbol's own differential symbols, for its values 4 to 7.
  cfloat block[4][32] = {};
  for (int v = 4; v < 8; ++v)
    for (int i = 1; i < 32; ++i)
      block[v - 4][i] = std::polar(1.0f, static_cast<float>(kPi / 4 * (preambleTribit(v, i) - preambleTribit(v, i - 1))));
  // Correlated with every alignment at once, by FFT.
  const long symbols = static_cast<long>(n / static_cast<std::size_t>(sps));
  long size = symbols + kSegment;
  while (!isSmooth235(size)) ++size;
  const auto fwd = sharedFft(static_cast<int>(size), false), inv = sharedFft(static_cast<int>(size), true);
  const auto sz = static_cast<std::size_t>(size);
  std::vector<cfloat> e(sz, cfloat(0, 0)), E(sz), d(sz), D(sz), c(sz);
  for (std::size_t i = 0; i < at.size(); ++i) e[static_cast<std::size_t>(at[i])] = expect[i];
  fwd->run(e.data(), E.data());
  const double pairs = static_cast<double>(at.size()), norm = 1.0 / static_cast<double>(size);
  struct Seg {
    long t;
    double score;
    int v[5];  // D1, D2 and the three count symbols
    cfloat rho;
  };
  for (int p = 0; p < sps; ++p) {
    std::fill(d.begin(), d.end(), cfloat(0, 0));
    long count = 0;
    cfloat prev(0, 0);
    for (std::size_t i = static_cast<std::size_t>(p); i < n && count < symbols; i += static_cast<std::size_t>(sps), ++count) {
      const cfloat s = samples[i];
      if (count > 0) {
        const cfloat x = s * std::conj(prev);
        const float m = std::abs(x);
        if (m > 0) d[static_cast<std::size_t>(count)] = x / m;
      }
      prev = s;
    }
    fwd->run(d.data(), D.data());
    for (std::size_t i = 0; i < sz; ++i) D[i] *= std::conj(E[i]);
    inv->run(D.data(), c.data());
    const long last = count - kSegment;  // the last alignment with a whole segment
    if (last < 0) continue;
    std::vector<double> score(static_cast<std::size_t>(last + 1));
    for (long t = 0; t <= last; ++t)
      score[static_cast<std::size_t>(t)] = std::norm(std::complex<double>(c[static_cast<std::size_t>(t)]) * norm) / pairs;
    std::vector<Seg> segs;
    for (long t = 0; t <= last; ++t) {
      const double st = score[static_cast<std::size_t>(t)];
      if (st < kMinPreambleScore) continue;
      // The best within half a segment.
      bool peak = true;
      for (long u = std::max(0L, t - kSegment / 2); u <= std::min(last, t + kSegment / 2) && peak; ++u)
        peak = u == t || score[static_cast<std::size_t>(u)] < st || (score[static_cast<std::size_t>(u)] == st && u > t);
      if (!peak) continue;
      Seg sg{t, st, {}, c[static_cast<std::size_t>(t)] / std::abs(c[static_cast<std::size_t>(t)])};
      for (int b = 0; b < 5; ++b) {
        const auto base = static_cast<std::size_t>(t + 32 * (9 + b));
        float top = -1e30f;
        for (int v = 0; v < 4; ++v) {
          cfloat sum(0, 0);
          for (std::size_t i = 1; i < 32; ++i) sum += d[base + i] * std::conj(block[v][i]);
          const float x = (sum * std::conj(sg.rho)).real();
          if (x > top) top = x, sg.v[b] = v + 4;
        }
      }
      segs.push_back(sg);
    }
    // The longest run of segments one after another: 480 symbols apart, the
    // same D1 and D2, the count one less each time.
    std::vector<int> len(segs.size(), 1), from(segs.size(), -1);
    for (std::size_t i = 0; i < segs.size(); ++i)
      for (std::size_t j = 0; j < i; ++j)
        if (std::labs(segs[i].t - segs[j].t - kSegment) <= 2 && segs[i].v[0] == segs[j].v[0] && segs[i].v[1] == segs[j].v[1] &&
            countOf(segs[i].v + 2) == countOf(segs[j].v + 2) - 1 && len[j] + 1 > len[i])
          len[i] = len[j] + 1, from[i] = static_cast<int>(j);
    for (std::size_t i = 0; i < segs.size(); ++i) {
      double top = 0;
      int first = static_cast<int>(i);
      for (int k = static_cast<int>(i); k >= 0; k = from[static_cast<std::size_t>(k)]) {
        top = std::max(top, segs[static_cast<std::size_t>(k)].score);
        first = k;
      }
      if (len[i] < out.segments || (len[i] == out.segments && top <= out.score)) continue;
      out.segments = len[i];
      out.score = top;
      out.d1 = segs[i].v[0], out.d2 = segs[i].v[1];
      out.firstCount = countOf(segs[static_cast<std::size_t>(first)].v + 2);
      out.lastCount = countOf(segs[i].v + 2);
      // Each differential symbol turned by 2 pi offset / baud.
      out.carrierHz = centreHz + std::arg(segs[i].rho) * 2400.0 / (2 * kPi);
    }
  }
  for (const auto& r : kPreambleRates)
    if (out.segments > 0 && r.d1 == out.d1 && r.d2 == out.d2) {
      out.rate = r.rate;
      out.interleave = r.longInterleave ? "long interleave" : "short interleave, or none";
    }
  return out;
}

bool SerialModemFinding::found() const {
  return byPreamble || (stable && seconds >= SerialModemDetector::kMinSeconds && score >= SerialModemDetector::kMinScore &&
                        ratio >= SerialModemDetector::kMinRatio && coherence >= minCoherence());
}

double SerialModemFinding::minCoherence() const {
  return pairs > 0 ? std::min(0.6, 3.0 / std::sqrt(static_cast<double>(pairs))) : 0.0;
}

SerialModemDetector::SerialModemDetector(double rate, double centreHz) : rate_(rate), centre_(centreHz) {
  const double sps = rate / 2400.0;
  if (std::fabs(sps - std::round(sps)) > 1e-6 || sps < 2) return;  // not usable: nothing is ever found
  sps_ = static_cast<int>(std::lround(sps));
  step_ = -2 * kPi * centreHz / rate;
  // Low-pass, 63 taps (Hamming), cut at 1500 Hz: the modem's +-1.2 kHz,
  // and not the image the real audio's mixing leaves at -2 x centre.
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
  auto streamFor = [&](double baud) -> std::size_t {
    for (std::size_t i = 0; i < streams_.size(); ++i)
      if (streams_[i].baud == baud) return i;
    Stream st;
    st.baud = baud;
    st.sps = static_cast<int>(std::lround(rate / baud));
    st.box.assign(static_cast<std::size_t>(st.sps), {0, 0});
    st.prev.assign(static_cast<std::size_t>(st.sps), 0.0);
    st.count.assign(static_cast<std::size_t>(st.sps), 0);
    streams_.push_back(std::move(st));
    return streams_.size() - 1;
  };
  streamFor(2400);
  for (const auto& p : knownSymbolPatterns()) {
    const double sp = rate / p.baud;
    if (std::fabs(sp - std::round(sp)) > 1e-6 || sp < 2) continue;  // not at this rate
    Fold f;
    f.pattern = &p;
    f.stream = streamFor(p.baud);
    const int period = static_cast<int>(p.symbols.size());
    for (int k = 1; k < period; ++k)
      if (p.symbols[static_cast<std::size_t>(k)] != 0.0 && p.symbols[static_cast<std::size_t>(k - 1)] != 0.0) {
        f.pairs.push_back(k);
        f.expect.push_back(p.symbols[static_cast<std::size_t>(k)] * std::conj(p.symbols[static_cast<std::size_t>(k - 1)]));
      }
    f.sums.assign(static_cast<std::size_t>(streams_[f.stream].sps), std::vector<std::complex<double>>(static_cast<std::size_t>(period), 0.0));
    folds_.push_back(std::move(f));
  }
  nextEval_ = static_cast<long long>(kMinSeconds * rate);
  start_.reserve(static_cast<std::size_t>(kPreambleSeconds * rate));
}

void SerialModemDetector::process(const float* audio, std::size_t n) {
  if (sps_ == 0) return;
  const std::size_t nt = taps_.size();
  for (std::size_t i = 0; i < n; ++i) {
    const std::complex<float> z(static_cast<float>(audio[i] * std::cos(phase_)), static_cast<float>(audio[i] * std::sin(phase_)));
    phase_ += step_;
    if (phase_ < -kPi) phase_ += 2 * kPi;
    histPos_ = (histPos_ + 1) % nt;
    hist_[histPos_] = hist_[histPos_ + nt] = z;
    std::complex<float> y(0, 0);
    const std::complex<float>* h = &hist_[histPos_ + 1];
    for (std::size_t k = 0; k < nt; ++k) y += taps_[k] * h[k];
    // Per baud: one symbol's boxcar, the matched filter of a symbol-long
    // pulse; its output at this sample is a symbol at this timing phase.
    for (std::size_t si = 0; si < streams_.size(); ++si) {
      Stream& st = streams_[si];
      st.box[st.boxPos] = y;
      st.boxPos = (st.boxPos + 1) % st.box.size();
      std::complex<double> s(0, 0);
      for (const auto& v : st.box) s += std::complex<double>(v);
      if (si == 0 && !preambleDone_ && static_cast<double>(start_.size()) < kPreambleSeconds * rate_) start_.emplace_back(s);
      const auto p = static_cast<std::size_t>(samples_ % st.sps);
      if (st.count[p] > 0) {
        std::complex<double> d = s * std::conj(st.prev[p]);
        const double m = std::abs(d);
        if (m > 0) {
          d /= m;
          for (auto& f : folds_) {
            if (f.stream != si) continue;
            auto& sums = f.sums[p];
            sums[static_cast<std::size_t>(st.count[p] % static_cast<long long>(sums.size()))] += d;
          }
        }
      }
      st.prev[p] = s;
      ++st.count[p];
    }
    ++samples_;
    if (samples_ >= nextEval_) {
      evaluate();
      nextEval_ = samples_ + static_cast<long long>(rate_);  // once a second
    }
  }
}

void SerialModemDetector::evaluate() {
  SerialModemFinding best;
  const double seconds = static_cast<double>(samples_) / rate_;
  for (auto& f : folds_) {
    const auto period = static_cast<long long>(f.pattern->symbols.size());
    const auto& count = streams_[f.stream].count;
    SerialModemFinding mine;
    for (std::size_t p = 0; p < f.sums.size(); ++p) {
      if (count[p] < 2 * period) continue;
      const double n = static_cast<double>(count[p] - 1) / static_cast<double>(period) * static_cast<double>(f.pairs.size());
      // Less what every position has in common (a bias in the differential
      // symbols: a residual tone, the data's own statistics), which every
      // alignment would otherwise correlate with.
      std::vector<std::complex<double>> sums = f.sums[p];
      std::complex<double> mean(0, 0);
      for (const auto& v : sums) mean += v;
      mean /= static_cast<double>(sums.size());
      for (auto& v : sums) v -= mean;
      std::vector<double> scores(static_cast<std::size_t>(period));
      double top = -1;
      std::complex<double> topX;
      long long topO = 0;
      for (long long o = 0; o < period; ++o) {
        std::complex<double> x(0, 0);
        for (std::size_t i = 0; i < f.pairs.size(); ++i)
          x += sums[static_cast<std::size_t>((o + f.pairs[i]) % period)] * std::conj(f.expect[i]);
        const double sc = std::norm(x) / n;
        scores[static_cast<std::size_t>(o)] = sc;
        if (sc > top) top = sc, topX = x, topO = o;
      }
      std::nth_element(scores.begin(), scores.begin() + static_cast<long>(scores.size() / 2), scores.end());
      const double median = std::max(scores[scores.size() / 2], 1e-9);
      if (top > mine.score) {
        mine.mode = f.pattern->mode;
        mine.detail = f.pattern->detail;
        mine.score = top;
        mine.ratio = top / median;
        // Each differential symbol turned by 2 pi offset / baud.
        mine.carrierHz = centre_ + std::arg(topX) * f.pattern->baud / (2 * kPi);
        mine.seconds = seconds;
        mine.offset = static_cast<int>(topO);
        double amp = 0;
        for (std::size_t i = 0; i < f.pairs.size(); ++i) amp += std::abs(sums[static_cast<std::size_t>((topO + f.pairs[i]) % period)]);
        mine.coherence = amp > 0 ? std::abs(topX) / amp : 0;
        mine.pairs = static_cast<int>(f.pairs.size());
      }
    }
    // A pattern that is there stays at its alignment; chance and other
    // modems' structure wander. (Within 2 symbols: the timing phase found
    // best may change.)
    if (mine.score > 0) {
      const long long d = std::llabs(static_cast<long long>(mine.offset) - f.lastOffset) % period;
      mine.stable = f.lastOffset >= 0 && std::min(d, period - d) <= 2;
      const bool passes = mine.score >= kMinScore && mine.ratio >= kMinRatio && mine.coherence >= mine.minCoherence() && seconds >= kMinSeconds;
      f.lastOffset = passes ? mine.offset : -1;
    }
    // Found ones first, and the clearer of two found; else the higher score.
    const bool better = (mine.found() && !best.found()) || (mine.found() == best.found() && (mine.found() ? mine.ratio > best.ratio : mine.score > best.score));
    if (mine.score > 0 && better) best = mine;
  }
  // MIL-STD-188-110A's preamble: looked for once, in the first
  // kPreambleSeconds, or in what there is when a pattern is found sooner. It
  // names the data rate and interleaver; and it finds 110A alone where the
  // probes cannot (none at 75 bps; at the start, before 2 s of data).
  if (!preambleDone_ && (best.found() || seconds >= kPreambleSeconds)) {
    preambleDone_ = true;
    preamble_ = readMil110aPreamble(start_.data(), start_.size(), sps_, centre_);
    std::vector<std::complex<float>>().swap(start_);
  }
  if (preamble_.found()) {
    if (best.found() && best.mode == "MIL-STD-188-110A") {
      best.preamble = preamble_.describe();
    } else if (!best.found()) {
      best = SerialModemFinding{};
      best.mode = "MIL-STD-188-110A";
      best.detail = "its synchronisation preamble";
      best.preamble = preamble_.describe();
      best.byPreamble = true;
      best.score = preamble_.score;
      best.carrierHz = preamble_.carrierHz;
      best.seconds = seconds;
      best.stable = true;
    }
  }
  best_ = best;
  if (!reported_ && best_.found()) {
    reported_ = true;
    pending_ = best_;
  }
}

std::optional<SerialModemFinding> SerialModemDetector::take() {
  auto out = pending_;
  pending_.reset();
  return out;
}

}  // namespace hfc
