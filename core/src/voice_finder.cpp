#include "hfc/voice_finder.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <deque>

namespace hfc {

namespace {

constexpr double kMomentSeconds = 0.0655;   // one spectrum in this is worked on
constexpr double kAudioLo = 250.0, kAudioHi = 2750.0;  // where a voice's harmonics are looked for
constexpr float kNoiseLog = 0.596f;         // the mean of ln(1 + x) for noise (x exponential, mean 1)
constexpr float kHit = 1.5f;                // a dial stands out of those beside it by this: a hit
constexpr double kBesideIn = 45.0, kBesideOut = 260.0;  // "beside it"
constexpr std::size_t kBlock = 32;          // bins looked at or not together
constexpr double kLoud = 0.07;              // the level over the noise (logarithm, averaged) worth looking at
constexpr double kSameDialHz = 35.0;
constexpr double kMinSpread = 0.04;         // a voice's pitch moves by this at least (standard deviation of its logarithm)
constexpr double kMostSteady = 0.52;        // ... and is the same in at most this share of its hits
constexpr double kLeastLead = 0.38;         // the two dials most hit have this share of all hits about them
constexpr double kForgetSeconds = 60.0;     // hits count less as they grow old
constexpr double kRememberSeconds = 900.0;  // a station that was told of is known again for so long
constexpr int kCells = 50;                  // of 100 Hz, a station's spectrum outward from its dial

// Dials are round numbers, but for what the receiver's own scale is off by
// (`offHz`): of two that fit nearly as well, the round one.
double roundness(double hz, double offHz) {
  auto from = [&](double step) { return std::fabs(std::remainder(hz - offHz, step)); };
  return from(1000.0) <= 30.0 ? 1.25 : from(500.0) <= 30.0 ? 1.1 : 1.0;
}

}  // namespace

const char* VoiceStation::designator() const {
  if (side == Side::Both) return "A3E";
  return carrierDb > -9.0 ? "H3E" : carrierDb > -32.0 ? "R3E" : "J3E";
}

const char* VoiceStation::mode() const { return side == Side::Both ? "AM" : side == Side::Upper ? "USB" : "LSB"; }

struct VoiceFinder::Impl {
  struct Kernel {
    std::vector<int> on, off;  // bins from the dial: the harmonics, and halfway to the next
    float weight = 0, logPitch = 0;
  };
  // A dial that hits have added up at; published once they are enough.
  struct Trial {
    int side = 0;
    double hz = 0;
    double hits = 0;        // fading with time (kForgetSeconds)
    int all = 0, seconds = 0;
    double p1 = 0, p2 = 0, pn = 0;  // the pitches' logarithms: sums
    double firstUtc = 0, lastUtc = 0;
    std::vector<float> pitches;     // how often each pitch, of late
    double mine = 0, mirrored = 0;  // its hits, and those with the other side fitting at the same moment
    // Beside a stronger one: its hits, and those at the moments of the other's.
    // (What is left of the other's sounds, and its splatter, speak only when
    // it does; a station of its own when it likes.)
    uint64_t self = 0, lead = 0;
    double beside = 0, withLead = 0;
    bool rivalled = false;          // another dial fits the same sounds nearly as well
    double lone = 1;                // the share of the two dials most hit of all the hits about it
    // As a station (once believed).
    uint64_t id = 0;
    bool both = false;
    bool known = false;  // a station since once: kept for kRememberSeconds
    std::vector<double> voiced = std::vector<double>(2 * kCells, 0.0);  // the spectrum while it speaks (upper, lower side)
    double voicedCount = 0;
    double line = 0, lineBeside = 0, lineCount = 0;
    std::deque<double> peaks;  // the band's power in the latest voiced moments
    double pitch() const { return pn > 0 ? std::exp(p1 / pn) : 0.0; }
    // The share of its hits at its most frequent pitch and those beside it
    // (3 % either side): a hum's or a comb's are all there, a voice's a third.
    double steady() const {
      float sum = 0, most = 0;
      for (std::size_t i = 0; i < pitches.size(); ++i) {
        sum += pitches[i];
        most = std::max(most, pitches[i] + (i ? pitches[i - 1] : 0.0f) + (i + 1 < pitches.size() ? pitches[i + 1] : 0.0f));
      }
      return sum >= 4 ? most / sum : 0.0;
    }
    // Its sounds' level at 250 to 1000 Hz of audio less that at 1800 to
    // 2600 Hz (logarithms): speech is stronger low down. The same sounds
    // taken for the other sideband are upside down.
    double tilt() const {
      if (voicedCount < 1) return 0.0;
      const double* cell = voiced.data() + side * kCells;
      double low = 0, high = 0;
      for (int q = 3; q < 10; ++q) low += cell[q] / 7.0;
      for (int q = 18; q < 26; ++q) high += cell[q] / 8.0;
      return (low - high) / voicedCount;
    }
    double spread() const { return pn > 1 ? std::sqrt(std::max(0.0, p2 / pn - (p1 / pn) * (p1 / pn))) : 0.0; }
  };

  Config cfg;
  double rate, bin, hop;
  std::size_t n;
  double centre = 0;
  int stride, hopsIn = 0, perSlice, inSlice = 0, slices, slice = 0;
  std::vector<Kernel> kernels;
  int pad;
  std::vector<float> mean, over, level, c, ratio;
  std::vector<double> loud;         // per block
  std::vector<char> taken;          // per block
  std::vector<char> live[2];        // per block, for dials in it
  std::vector<std::pair<double, double>> takenHz, picturesHz;
  std::vector<VoiceFinder::Chosen> chosen;
  bool first = true;
  std::vector<float> best[2], out[2];
  std::vector<uint8_t> pick[2];
  std::vector<uint8_t> hits[2];     // slices x n
  std::vector<float> logs[2], squares[2], shifts[2];
  std::vector<double> cum;
  std::vector<Trial> trials;
  std::vector<VoiceStation> stations;
  uint64_t nextId = 1, lastSelf = 0;
  double scaleHz = 0;
  std::vector<float> floorLin;

  Impl(double r, std::size_t bins, double hopSeconds, const Config& config)
      : cfg(config), rate(r), bin(r / static_cast<double>(bins)), hop(hopSeconds), n(bins) {
    stride = std::max(1, static_cast<int>(std::lround(kMomentSeconds / hop)));
    perSlice = std::max(1, static_cast<int>(std::lround(1.0 / (stride * hop))));
    slices = std::max(2, static_cast<int>(std::lround(cfg.windowSeconds)));
    pad = static_cast<int>(std::ceil((kAudioHi + cfg.maxPitchHz) / bin)) + 4;
    for (double f = cfg.minPitchHz; f <= cfg.maxPitchHz; f *= 1.03) {
      Kernel k;
      for (int j = std::max(1, static_cast<int>(std::ceil(kAudioLo / f))); j * f <= kAudioHi; ++j) {
        k.on.push_back(static_cast<int>(std::lround(j * f / bin)));
        k.off.push_back(static_cast<int>(std::lround((j + 0.5) * f / bin)));
      }
      k.weight = static_cast<float>(1.0 / std::sqrt(2.0 * static_cast<double>(k.on.size())));
      k.logPitch = static_cast<float>(std::log(f));
      kernels.push_back(std::move(k));
    }
    mean.assign(n, 0.0f);
    level.assign(n, 0.0f);
    floorLin.assign(n, 0.0f);
    over.assign(n + 2 * static_cast<std::size_t>(pad), 0.0f);
    c.resize(kBlock * 16);
    loud.assign(n / kBlock + 1, 0.0);
    taken.assign(n / kBlock + 1, 0);
    markTaken();
    cum.resize(n + 1);
    for (int s = 0; s < 2; ++s) {
      live[s].assign(n / kBlock + 1, 0);
      best[s].assign(n, 0.0f);
      out[s].assign(n, 0.0f);
      pick[s].assign(n, 0);
      const std::size_t all = n * static_cast<std::size_t>(slices);
      hits[s].assign(all, 0);
      logs[s].assign(all, 0.0f);
      squares[s].assign(all, 0.0f);
      shifts[s].assign(all, 0.0f);
    }
  }

  double hzOf(double i) const { return centre + (i - static_cast<double>(n) / 2.0) * bin; }
  double binOf(double hz) const { return (hz - centre) / bin + static_cast<double>(n) / 2.0; }

  void reset() {
    first = true;
    hopsIn = inSlice = slice = 0;
    std::fill(loud.begin(), loud.end(), 0.0);
    for (int s = 0; s < 2; ++s) std::fill(hits[s].begin(), hits[s].end(), static_cast<uint8_t>(0));
    trials.clear();
    stations.clear();
    scaleHz = 0;
  }

  void markTaken() {
    // (The edges of the band, where the receiver's filter falls off, too.)
    const std::size_t edge = static_cast<std::size_t>(0.04 * static_cast<double>(n)) / kBlock;
    for (std::size_t b = 0; b < taken.size(); ++b) taken[b] = b < edge || b + edge + 1 >= taken.size();
    for (const auto* ranges : {&takenHz, &picturesHz})
      for (const auto& [lo, hi] : *ranges) {
        const long a = std::max(0L, static_cast<long>(binOf(lo)) / static_cast<long>(kBlock));
        const long b = std::min(static_cast<long>(taken.size()) - 1, static_cast<long>(binOf(hi)) / static_cast<long>(kBlock));
        for (long k = a; k <= b; ++k) taken[static_cast<std::size_t>(k)] = 1;
      }
  }

  // What was taken for a voice where a picture is being received: its dial
  // in the picture, or the middle of its sideband.
  void dropPictures() {
    auto in = [this](double hz) {
      return std::any_of(picturesHz.begin(), picturesHz.end(), [&](const auto& r) { return hz >= r.first && hz <= r.second; });
    };
    trials.erase(std::remove_if(trials.begin(), trials.end(), [&](const Trial& t) { return in(t.hz) || in(t.hz + (t.side == 0 ? 1450.0 : -1450.0)); }), trials.end());
    stations.erase(std::remove_if(stations.begin(), stations.end(), [&](const VoiceStation& v) { return in(v.dialHz) || in(0.5 * (v.loHz + v.hiHz)); }), stations.end());
  }

  // Which dials are worth looking at: those with something over the noise
  // where their voice would be, the loudest first if there are too many.
  void choose() {
    const std::size_t blocks = loud.size();
    const int reach = std::max(1, static_cast<int>(std::lround(kAudioHi / (bin * static_cast<double>(kBlock)))));
    struct At {
      double loud;
      int side;
      std::size_t block;
    };
    std::vector<At> all;
    for (int s = 0; s < 2; ++s) {
      std::fill(live[s].begin(), live[s].end(), static_cast<char>(0));
      for (std::size_t b = 0; b < blocks; ++b) {
        double sum = 0;
        int count = 0, gone = 0;
        for (int j = 0; j <= reach; ++j) {
          const long k = static_cast<long>(b) + (s == 0 ? j : -j);
          if (k < 0 || k >= static_cast<long>(blocks)) continue;
          ++count;
          if (taken[static_cast<std::size_t>(k)]) ++gone;
          else sum += loud[static_cast<std::size_t>(k)];
        }
        if (count < reach || 3 * gone > count) continue;
        const double l = sum / std::max(1, count - gone);
        if (l > kLoud) all.push_back({l, s, b});
      }
    }
    const std::size_t most = 2 * cfg.maxBins / kBlock;
    if (all.size() > most) {
      std::nth_element(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(most), all.end(), [](const At& x, const At& y) { return x.loud > y.loud; });
      all.resize(most);
    }
    for (const At& a : all) live[a.side][a.block] = 1;
  }

  // One moment.
  void moment(const float* power, const std::vector<float>& floorDb) {
    for (std::size_t i = 0; i < n; ++i) floorLin[i] = std::pow(10.0f, 0.1f * floorDb[i]);
    // The receiver's gain may have moved since the floor was measured: the
    // usual bin tells by how much.
    ratio.clear();
    for (std::size_t i = n / 16; i + n / 16 < n; i += 5) ratio.push_back(power[i] / std::max(floorLin[i], 1e-30f));
    std::nth_element(ratio.begin(), ratio.begin() + static_cast<std::ptrdiff_t>(ratio.size() / 2), ratio.end());
    const float gain = std::clamp(ratio[ratio.size() / 2] / 0.8f, 0.1f, 1000.0f);
    const double dt = stride * hop;
    const float a = first ? 1.0f : static_cast<float>(dt / 5.0);
    float* e = over.data() + pad;
    for (std::size_t i = 0; i < n; ++i) {
      const float d = std::log(1.0f + power[i] / (std::max(floorLin[i], 1e-30f) * gain));
      mean[i] += a * (d - mean[i]);
      level[i] = d;
      e[i] = std::clamp(d - mean[i], -2.5f, 5.0f);
    }
    const double al = first ? 1.0 : dt / 3.0;
    for (std::size_t b = 0; b < loud.size(); ++b) {
      const std::size_t from = b * kBlock, to = std::min(n, from + kBlock);
      if (from >= to) continue;
      double sum = 0;
      for (std::size_t i = from; i < to; ++i) sum += std::min(level[i], 3.0f) - kNoiseLog;
      loud[b] += al * (sum / static_cast<double>(to - from) - loud[b]);
    }
    first = false;
    for (int s = 0; s < 2; ++s) look(s);
    follow(power, gain);
  }

  // The best pitch for every dial worth it, and where a dial stands out of
  // those beside it.
  void look(int s) {
    constexpr float kNone = 2.0f;  // (about what noise gives)
    std::fill(best[s].begin(), best[s].end(), kNone);
    const float* e = over.data() + pad;
    const std::size_t blocks = live[s].size();
    for (std::size_t b = 0; b < blocks;) {
      if (!live[s][b]) {
        ++b;
        continue;
      }
      // A run of blocks, some hundred bins at a time.
      std::size_t z = b + 1;
      while (z < blocks && z - b < 16 && live[s][z]) ++z;
      const std::size_t from = b * kBlock, to = std::min(n, z * kBlock);
      b = z;
      if (from >= to) continue;
      const std::size_t m = to - from;
      float* bb = best[s].data() + from;
      uint8_t* pp = pick[s].data() + from;
      std::fill(bb, bb + m, -1e9f);
      for (std::size_t q = 0; q < kernels.size(); ++q) {
        const Kernel& k = kernels[q];
        float* sum = c.data();
        std::fill(sum, sum + m, 0.0f);
        for (std::size_t j = 0; j < k.on.size(); ++j) {
          const float* x = e + static_cast<std::ptrdiff_t>(from) + (s == 0 ? k.on[j] : -k.on[j]);
          const float* y = e + static_cast<std::ptrdiff_t>(from) + (s == 0 ? k.off[j] : -k.off[j]);
          for (std::size_t i = 0; i < m; ++i) sum[i] += x[i] - y[i];
        }
        const float w = k.weight;
        for (std::size_t i = 0; i < m; ++i) {
          const float v = sum[i] * w;
          if (v > bb[i]) bb[i] = v, pp[i] = static_cast<uint8_t>(q);
        }
      }
    }
    const int in = static_cast<int>(kBesideIn / bin) + 1, far = static_cast<int>(kBesideOut / bin) + 1;
    cum[0] = 0;
    for (std::size_t i = 0; i < n; ++i) cum[i + 1] = cum[i] + best[s][i];
    std::vector<float>& o = out[s];
    const double beside = 2.0 * (far - in);
    for (std::size_t i = 0; i < n; ++i) {
      if (i < static_cast<std::size_t>(far) || i + static_cast<std::size_t>(far) + 1 > n || !live[s][i / kBlock]) {
        o[i] = 0.0f;
        continue;
      }
      const double near = cum[i + static_cast<std::size_t>(in) + 1] - cum[i - static_cast<std::size_t>(in)];
      const double all = cum[i + static_cast<std::size_t>(far) + 1] - cum[i - static_cast<std::size_t>(far)];
      o[i] = static_cast<float>(best[s][i] - (all - near) / beside);
    }
    uint8_t* h = hits[s].data() + static_cast<std::size_t>(slice) * n;
    float* l1 = logs[s].data() + static_cast<std::size_t>(slice) * n;
    float* l2 = squares[s].data() + static_cast<std::size_t>(slice) * n;
    float* sh = shifts[s].data() + static_cast<std::size_t>(slice) * n;
    for (std::size_t i = 2; i + 2 < n; ++i) {
      const float v = o[i];
      if (v < kHit || v < o[i - 1] || v <= o[i + 1] || v < o[i - 2] || v <= o[i + 2]) continue;
      if (h[i] < 255) ++h[i];
      const float p = kernels[pick[s][i]].logPitch;
      l1[i] += p;
      l2[i] += p * p;
      const float den = o[i - 1] - 2 * v + o[i + 1];
      sh[i] += den < 0 ? std::clamp(0.5f * (o[i - 1] - o[i + 1]) / den, -0.5f, 0.5f) : 0.0f;
    }
  }

  // What each station sounds like, and its carrier, while it speaks.
  void follow(const float* power, float gain) {
    for (Trial& t : trials) {
      const double at = binOf(t.hz);
      const long i = std::lround(at);
      if (i < 12 || i + 12 >= static_cast<long>(n)) continue;
      float v = 0, other = 0;
      long where = i;
      for (long k = i - 1; k <= i + 1; ++k) {
        const auto u = static_cast<std::size_t>(k);
        if (out[t.side][u] > v) v = out[t.side][u], where = k;
        other = std::max(other, out[1 - t.side][u]);
      }
      if (v < kHit) continue;
      const double keep = 0.99;
      if (t.pitches.empty()) t.pitches.assign(kernels.size(), 0.0f);
      for (float& p : t.pitches) p *= static_cast<float>(keep);
      t.pitches[pick[t.side][static_cast<std::size_t>(where)]] += 1.0f;
      t.mine = keep * t.mine + 1;
      t.mirrored = keep * t.mirrored + (other >= 1.0f ? 1 : 0);
      if (t.lead)
        for (const Trial& k : trials) {
          if (k.self != t.lead) continue;
          const long j = std::lround(binOf(k.hz));
          float w = 0;
          for (long q = std::max(0L, j - 1); q <= std::min(static_cast<long>(n) - 1, j + 1); ++q) w = std::max(w, out[k.side][static_cast<std::size_t>(q)]);
          t.beside = keep * t.beside + 1;
          t.withLead = keep * t.withLead + (w >= 1.0f ? 1 : 0);
        }
      t.voicedCount = keep * t.voicedCount + 1;
      for (int s = 0; s < 2; ++s)
        for (int q = 0; q < kCells; ++q) {
          const double from = at + (s == 0 ? q : -(q + 1)) * 100.0 / bin, to = from + 100.0 / bin;
          double sum = 0;
          int count = 0;
          for (long k = std::max(0L, std::lround(from)); k < std::min(static_cast<long>(n), std::lround(to)); ++k) sum += level[static_cast<std::size_t>(k)], ++count;
          double& cell = t.voiced[static_cast<std::size_t>(s * kCells + q)];
          cell = keep * cell + (count ? sum / count - kNoiseLog : 0.0);
        }
      double line = 0, beside = 0;
      int nb = 0;
      for (long k = i - 2; k <= i + 2; ++k) line += power[static_cast<std::size_t>(k)];
      for (long k = 5; k <= 10; ++k) beside += power[static_cast<std::size_t>(i - k)] + power[static_cast<std::size_t>(i + k)], nb += 2;
      t.lineCount = keep * t.lineCount + 1;
      t.line = keep * t.line + line / gain;
      t.lineBeside = keep * t.lineBeside + 5.0 * beside / nb / gain;
      // The voice's power now, over the noise.
      double band = 0;
      for (int s = 0; s < 2; ++s) {
        if (!t.both && s != t.side) continue;
        for (long k = std::lround(kAudioLo / bin); k <= std::lround(kAudioHi / bin); ++k) {
          const long j = i + (s == 0 ? k : -k);
          if (j >= 0 && j < static_cast<long>(n)) band += std::max(0.0, static_cast<double>(power[static_cast<std::size_t>(j)] / gain - floorLin[static_cast<std::size_t>(j)]));
        }
      }
      t.peaks.push_back(band);
      if (t.peaks.size() > 100) t.peaks.pop_front();
    }
  }

  // Once a second: the dials hits have added up at.
  void judge(double utc) {
    const double fade = std::exp(-1.0 / kForgetSeconds);
    for (Trial& t : trials) {
      // (Nobody speaks where nothing fits: a station keeps what it had while
      // it is silent, so that it is known when it speaks again.)
      if (t.known && utc - t.lastUtc > 5.0) continue;
      t.hits *= fade, t.p1 *= fade, t.p2 *= fade, t.pn *= fade;
    }
    std::vector<int> sum(n);
    for (int s = 0; s < 2; ++s) {
      std::fill(sum.begin(), sum.end(), 0);
      for (int q = 0; q < slices; ++q) {
        const uint8_t* h = hits[s].data() + static_cast<std::size_t>(q) * n;
        for (std::size_t i = 0; i < n; ++i) sum[i] += h[i];
      }
      auto three = [&](std::size_t i) { return sum[i - 1] + sum[i] + sum[i + 1]; };
      for (std::size_t i = 8; i + 8 < n; ++i) {
        if (!sum[i]) continue;
        const int v = three(i);
        if (v < std::max(3, cfg.minHits / 2)) continue;
        bool top = true;
        for (std::size_t k = i - 4; k <= i + 4 && top; ++k) top = k == i || three(k) < v || (three(k) == v && (sum[k] < sum[i] || (sum[k] == sum[i] && k > i)));
        if (!top) continue;
        // Its hits of the last second (or, the first time, of the window).
        double hz = 0, count = 0, p1 = 0, p2 = 0;
        auto add = [&](int q) {
          for (std::size_t k = i - 1; k <= i + 1; ++k) {
            const std::size_t at = static_cast<std::size_t>(q) * n + k;
            const double h = hits[s][at];
            if (h == 0) continue;
            count += h;
            hz += h * static_cast<double>(k) + shifts[s][at];
            p1 += logs[s][at];
            p2 += squares[s][at];
          }
        };
        add(slice);
        const double now = count;
        Trial* old = nullptr;
        const double here = hzOf(static_cast<double>(i));
        for (Trial& t : trials)
          if (t.side == s && std::fabs(t.hz - here) <= kSameDialHz && (!old || t.hits > old->hits)) old = &t;
        if (old) {
          if (now == 0) continue;
          const double at = hzOf(hz / count);
          const double w = std::min(1.0, count / std::max(old->hits + count, 1.0));
          old->hz += w * (at - old->hz);
          old->hits += count;
          old->all += static_cast<int>(count);
          ++old->seconds;
          old->p1 += p1, old->p2 += p2, old->pn += count;
          old->lastUtc = utc;
          if (old->firstUtc > utc) old->firstUtc = utc - 2.0;
          continue;
        }
        int secs = now > 0 ? 1 : 0;
        for (int q = 0; q < slices; ++q)
          if (q != slice) {
            const double before = count;
            add(q);
            if (count > before) ++secs;
          }
        Trial t;
        t.side = s;
        t.hz = hzOf(hz / count);
        t.hits = count;
        t.all = static_cast<int>(count);
        t.seconds = secs;
        t.p1 = p1, t.p2 = p2, t.pn = count;
        t.firstUtc = utc - cfg.windowSeconds;
        t.self = ++lastSelf;
        t.lastUtc = utc;
        trials.push_back(std::move(t));
      }
    }
    // The next second's counts start at nothing.
    slice = (slice + 1) % slices;
    for (int s = 0; s < 2; ++s) {
      const auto from = static_cast<std::ptrdiff_t>(static_cast<std::size_t>(slice) * n), to = from + static_cast<std::ptrdiff_t>(n);
      std::fill(hits[s].begin() + from, hits[s].begin() + to, static_cast<uint8_t>(0));
      std::fill(logs[s].begin() + from, logs[s].begin() + to, 0.0f);
      std::fill(squares[s].begin() + from, squares[s].begin() + to, 0.0f);
      std::fill(shifts[s].begin() + from, shifts[s].begin() + to, 0.0f);
    }
    settle(utc);
    choose();
  }

  // What the receiver's scale is off by: the fraction of a kilohertz that
  // three stations and more have in common (all on round kilohertz, as a
  // rule: on one of the user's evenings every one of twelve was 200 Hz off).
  void measureScale() {
    std::vector<const Trial*> told;
    for (const Trial& t : trials)
      if (t.id && t.hits >= cfg.minHits) told.push_back(&t);
    double most = 0, off = 0;
    for (const Trial* t : told) {
      double sum = 0, at = 0;
      int others = 0;
      for (const Trial* o : told) {
        const double d = std::remainder(o->hz - t->hz, 1000.0);
        if (std::fabs(d) > 20.0) continue;
        if (o != t && std::fabs(o->hz - t->hz) > 1500.0) ++others;
        sum += o->hits;
        at += o->hits * d;
      }
      if (others >= 2 && sum > most) most = sum, off = std::remainder(t->hz + at / sum, 1000.0);
    }
    if (most > 0) scaleHz = off;
  }

  // Which of the dials are stations: the strongest, and of the others those
  // that are not the same sounds fitted another way.
  void settle(double utc) {
    trials.erase(std::remove_if(trials.begin(), trials.end(), [&](const Trial& t) { return utc - t.lastUtc > (t.known ? kRememberSeconds : 30.0); }), trials.end());
    // Off the air: it gets a new number when it is back.
    for (Trial& t : trials)
      if (t.id && utc - t.lastUtc > cfg.holdSeconds) t.id = 0, t.firstUtc = 1e300;
    std::vector<Trial*> order;
    for (Trial& t : trials) order.push_back(&t);
    measureScale();
    auto score = [this](const Trial& t) {
      double wish = 1.0;
      const double middle = t.hz + (t.side == 0 ? 1450.0 : -1450.0);
      for (const VoiceFinder::Chosen& c : chosen)
        if (middle >= c.loHz && middle <= c.hiHz) wish = (c.side == VoiceStation::Side::Upper) == (t.side == 0) ? 2.0 : 0.2;
      // The right dial fits at every pitch; one a pitch beside it at that
      // pitch only.
      const double any = t.steady() > 0 ? std::clamp(1.0 + 0.8 * (0.45 - t.steady()), 0.75, 1.25) : 1.0;
      // (The one told of stays until another is clearly better.)
      return t.hits * roundness(t.hz, scaleHz) * std::clamp(1.0 + 0.25 * t.tilt(), 0.6, 1.3) * any * wish * (t.id ? 1.1 : 1.0);
    };
    // A voice's hits are at its dial, and some a pitch beside it; those of
    // something rough (a modem's bursts) are at any.
    for (Trial& t : trials) {
      double sum = 0, one = 0, two = 0;
      for (const Trial& o : trials) {
        if (o.side != t.side || std::fabs(o.hz - t.hz) > 700.0) continue;
        sum += o.hits;
        if (o.hits > one) two = one, one = o.hits;
        else if (o.hits > two) two = o.hits;
      }
      t.lone = sum > 0 ? (one + two) / sum : 1.0;
    }
    std::sort(order.begin(), order.end(), [&](const Trial* x, const Trial* y) { return score(*x) > score(*y); });
    auto overlap = [](const Trial& x, const Trial& y) {
      auto band = [](const Trial& t) {
        return t.side == 0 ? std::make_pair(t.hz + 250.0, t.hz + 2600.0) : std::make_pair(t.hz - 2600.0, t.hz - 250.0);
      };
      const auto a = band(x), b = band(y);
      return (std::min(a.second, b.second) - std::max(a.first, b.first)) / 2350.0;
    };
    std::vector<Trial*> kept;
    for (Trial* t : order) {
      t->rivalled = false;
      // The strongest first. The same sounds fitted another way, one pitch to
      // the side or at the other edge of the band as the other sideband, have
      // a fraction of its hits; a neighbour's voice, at most a little of it
      // over the same band, has its own.
      Trial* same = nullptr;
      Trial* mirror = nullptr;
      Trial* lead = nullptr;
      double share = 0;
      for (Trial* k : kept) {
        if (k->side != t->side && std::fabs(k->hz - t->hz) <= kSameDialHz) {
          mirror = k;
          continue;
        }
        const double part = score(*t) / std::max(score(*k), 1e-9);
        const double common = k->both && std::fabs(k->hz - t->hz) < 4500.0 ? 1.0 : overlap(*k, *t);
        // (Beside it: is it another's voice at all? Told by when it speaks.)
        if (std::fabs(k->hz - t->hz) < 5500.0 && !lead) lead = k;
        if (common <= 0.12 || (common <= 0.45 && part >= 0.35)) continue;
        if (!same) same = k;
        share = std::max(share, part);
      }
      if (same) {
        // (One already told of passes its number on: its dial was taken one
        // pitch off, or its side wrongly, at first.)
        if (t->id && !same->id) same->id = t->id, same->firstUtc = std::min(same->firstUtc, t->firstUtc);
        t->id = 0;
        t->both = false;
        if (share > 0.6 && t->side != same->side) same->rivalled = true;  // (which of the two it is shows with time)
        // (One or two pitches beside it, on the same side: it may yet be the
        // right one, and is remembered as long.)
        if (t->side == same->side && std::fabs(t->hz - same->hz) < 450.0) t->known = same->known;
        else if (share <= 0.6) t->hits = 0;
        continue;
      }
      if (mirror) {
        // Both sidebands, when they speak at the same moments (not two
        // stations with their dials together).
        const bool together = mirror->mine >= 8 && mirror->mirrored >= 0.4 * mirror->mine && t->mirrored >= 0.4 * t->mine;
        if (together) mirror->both = true;
        if (mirror->both || t->hits < 0.5 * mirror->hits) {
          t->id = 0;
          continue;
        }
      }
      if (t->lead != (lead ? lead->self : 0)) t->lead = lead ? lead->self : 0, t->beside = t->withLead = 0;
      if (lead && t->beside >= 6 && t->withLead >= (t->id ? 0.55 : 0.45) * t->beside && t->hits < 0.6 * lead->hits) {
        t->id = 0;
        t->both = false;
        continue;  // (looked at on, not taken for a station)
      }
      kept.push_back(t);
    }
    for (Trial* t : kept) {
      const bool sure = t->all >= cfg.minHits && t->seconds >= 3 && t->spread() >= kMinSpread && t->pitch() >= cfg.minPitchHz * 1.04 && t->mine >= 4 &&
                        t->steady() <= kMostSteady && t->lone >= kLeastLead && (!t->rivalled || t->hits >= 3.0 * cfg.minHits) && (!t->lead || t->beside >= 6);
      if (!t->id && sure && utc - t->lastUtc < 5.0) t->id = nextId++;
      if (t->id && t->hits >= 2.0 * cfg.minHits) t->known = true;
    }
    stations.clear();
    for (const Trial* t : kept)
      if (t->id) stations.push_back(describe(*t));
    trials.erase(std::remove_if(trials.begin(), trials.end(), [](const Trial& t) { return t.hits <= 0; }), trials.end());
    std::sort(stations.begin(), stations.end(), [](const VoiceStation& x, const VoiceStation& y) { return x.dialHz < y.dialHz; });
  }

  std::string report() const {
    char b[200];
    std::snprintf(b, sizeof b, "round dials: %+.0f Hz\n", scaleHz);
    std::string o = b;
    for (const Trial& t : trials) {
      if (t.hits < 5) continue;
      std::snprintf(b, sizeof b, "%s %10.3f hits %5.1f all %4d secs %3d pitch %3.0f spread %.2f steady %.2f tilt %+.2f mirrored %.2f with %.2f/%.0f lone %.2f id %d%s\n", t.side ? "LSB" : "USB",
                    t.hz / 1e3, t.hits, t.all, t.seconds, t.pitch(), t.spread(), t.steady(), t.tilt(), t.mine > 0 ? t.mirrored / t.mine : 0.0,
                    t.beside > 0 ? t.withLead / t.beside : 0.0, t.beside, t.lone,
                    static_cast<int>(t.id), t.rivalled ? " rivalled" : "");
      o += b;
    }
    return o;
  }

  VoiceStation describe(const Trial& t) const {
    VoiceStation v;
    v.id = t.id;
    v.side = t.both ? VoiceStation::Side::Both : t.side == 0 ? VoiceStation::Side::Upper : VoiceStation::Side::Lower;
    v.dialHz = t.hz;
    v.pitchHz = t.pitch();
    v.sinceUtc = t.firstUtc;
    v.lastUtc = t.lastUtc;
    v.hits = t.all;
    v.spread = t.spread(), v.steady = t.steady(), v.lone = t.lone, v.tilt = t.tilt();
    // How far its sounds reach: to the last 100 Hz with a third of the usual
    // level, 1.8 to 3.4 kHz (AM: to 4.8).
    auto reach = [&](int s) {
      if (t.voicedCount < 5) return t.both ? 3500.0 : 2700.0;
      const double* cell = t.voiced.data() + s * kCells;
      std::vector<double> in(cell + 3, cell + 20);
      std::nth_element(in.begin(), in.begin() + 8, in.end());
      const double need = std::max(0.12 * t.voicedCount, in[8] / 3.0);
      const int most = t.both ? 48 : 34;
      int last = 17, missing = 0;
      for (int q = 17; q < most && missing < 2; ++q) {
        if (cell[q] >= need) last = q, missing = 0;
        else ++missing;
      }
      return 100.0 * (last + 1);
    };
    const double up = reach(0), down = reach(1);
    v.loHz = t.both ? t.hz - down : t.side == 0 ? t.hz + 150.0 : t.hz - down;
    v.hiHz = t.both ? t.hz + up : t.side == 0 ? t.hz + up : t.hz - 150.0;
    // The carrier: a line on the dial, against the voice's peaks.
    if (t.lineCount >= 5 && t.peaks.size() >= 10) {
      std::vector<double> p(t.peaks.begin(), t.peaks.end());
      const auto at = p.begin() + static_cast<std::ptrdiff_t>(p.size() * 9 / 10);
      std::nth_element(p.begin(), at, p.end());
      const double line = t.line - t.lineBeside;
      if (line > 1.5 * t.lineBeside && *at > 0) v.carrierDb = 10.0 * std::log10(line / t.lineCount / *at);
    }
    // (Reduced or full, it is a part of the station's signal.)
    if (!t.both && v.carrierDb > -32.0) (t.side == 0 ? v.loHz : v.hiHz) = t.hz + (t.side == 0 ? -40.0 : 40.0);
    return v;
  }
};

VoiceFinder::VoiceFinder(double sampleRate, std::size_t bins, double hopSeconds) : VoiceFinder(sampleRate, bins, hopSeconds, Config()) {}
VoiceFinder::VoiceFinder(double sampleRate, std::size_t bins, double hopSeconds, const Config& config)
    : impl_(std::make_unique<Impl>(sampleRate, bins, hopSeconds, config)) {}
VoiceFinder::~VoiceFinder() = default;

void VoiceFinder::setCentre(double hz) {
  if (hz == impl_->centre) return;
  impl_->centre = hz;
  impl_->reset();
  impl_->markTaken();
}

void VoiceFinder::setTaken(std::vector<std::pair<double, double>> ranges) {
  impl_->takenHz = std::move(ranges);
  impl_->markTaken();
}

void VoiceFinder::setPictures(std::vector<std::pair<double, double>> ranges) {
  if (ranges == impl_->picturesHz) return;
  impl_->picturesHz = std::move(ranges);
  impl_->markTaken();
  impl_->dropPictures();
}

void VoiceFinder::setChosen(std::vector<Chosen> sides) { impl_->chosen = std::move(sides); }

bool VoiceFinder::addSpectrum(const float* power, const std::vector<float>& floorDb, double utc) {
  Impl& m = *impl_;
  if (floorDb.size() != m.n || ++m.hopsIn < m.stride) return false;
  m.hopsIn = 0;
  m.moment(power, floorDb);
  if (++m.inSlice < m.perSlice) return false;
  m.inSlice = 0;
  m.judge(utc);
  return true;
}

const std::vector<VoiceStation>& VoiceFinder::stations() const { return impl_->stations; }
std::string VoiceFinder::report() const { return impl_->report(); }

}  // namespace hfc
