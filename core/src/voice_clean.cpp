#include "hfc/voice_clean.hpp"

#include <algorithm>
#include <cmath>

#include "hfc/dsp.hpp"

namespace hfc {

namespace {
constexpr int kN = 512;     // frame (at 16 kHz: 32 ms)
constexpr int kHop = 128;   // step (8 ms): 75 % overlap
constexpr int kBins = kN / 2 + 1;
constexpr double kRiseDbPerSecond = 2.0;
constexpr double kMinGain = 0.25;      // -12 dB
constexpr double kToneGain = 0.01;     // -40 dB
constexpr double kOutOfBandGain = 0.05;
constexpr double kToneRatio = 8.0;     // 9 dB over the noise around
constexpr double kNoiseBias = 1.5;     // the minimum of a smoothed power lies under its mean
}  // namespace

struct VoiceCleaner::Impl {
  double rate;
  double binHz;
  std::shared_ptr<const Fft> fwd, inv;
  std::vector<float> win;
  std::vector<float> in;      // the last kN input samples (a ring)
  int inPos = 0;
  std::vector<float> ola;     // overlap-add accumulator (kN)
  int fill = 0;               // input samples since the last frame
  std::vector<cfloat> buf, spec;
  std::vector<double> smooth, smoothNoise, noise, prevGain, prevPower;
  std::vector<char> tone;
  double rise;
  long frames = 0;

  explicit Impl(double r) : rate(r) {
    binHz = rate / kN;
    fwd = sharedFft(kN, false);
    inv = sharedFft(kN, true);
    win.resize(kN);
    for (int i = 0; i < kN; ++i) win[static_cast<std::size_t>(i)] = static_cast<float>(std::sqrt(0.5 - 0.5 * std::cos(2 * kPi * i / kN)));
    in.assign(kN, 0.0f);
    ola.assign(kN, 0.0f);
    buf.resize(kN);
    spec.resize(kN);
    smooth.assign(kBins, 0.0);
    smoothNoise.assign(kBins, 0.0);
    noise.assign(kBins, 0.0);
    prevGain.assign(kBins, 1.0);
    prevPower.assign(kBins, 0.0);
    tone.assign(kBins, 0);
    rise = std::pow(10.0, kRiseDbPerSecond * (kHop / rate) / 10.0);
  }

  void frame(std::vector<float>& out) {
    for (int i = 0; i < kN; ++i)
      buf[static_cast<std::size_t>(i)] = cfloat(in[static_cast<std::size_t>((inPos + i) % kN)] * win[static_cast<std::size_t>(i)], 0.0f);
    fwd->run(buf.data(), spec.data());
    ++frames;
    // Noise per bin.
    for (int k = 0; k < kBins; ++k) {
      const double p = std::norm(spec[static_cast<std::size_t>(k)]);
      smooth[static_cast<std::size_t>(k)] = frames == 1 ? p : 0.7 * smooth[static_cast<std::size_t>(k)] + 0.3 * p;
      smoothNoise[static_cast<std::size_t>(k)] = frames == 1 ? p : 0.9 * smoothNoise[static_cast<std::size_t>(k)] + 0.1 * p;
      double& nz = noise[static_cast<std::size_t>(k)];
      if (frames <= 4) nz = smoothNoise[static_cast<std::size_t>(k)];
      else if (smoothNoise[static_cast<std::size_t>(k)] < nz) nz = smoothNoise[static_cast<std::size_t>(k)];
      else nz *= rise;
    }
    // Steady tones: a bin's noise far above that of the bins around it.
    if (frames % 8 == 0) {
      std::fill(tone.begin(), tone.end(), static_cast<char>(0));
      std::vector<double> around;
      for (int k = 3; k < kBins - 3; ++k) {
        around.clear();
        for (int j = k - 8; j <= k + 8; ++j)
          if (j >= 1 && j < kBins - 1 && std::abs(j - k) >= 2) around.push_back(noise[static_cast<std::size_t>(j)]);
        std::nth_element(around.begin(), around.begin() + static_cast<long>(around.size() / 2), around.end());
        const double ref = around[around.size() / 2];
        const double here = noise[static_cast<std::size_t>(k)];
        if (frames > 60 && here > kToneRatio * ref && here >= noise[static_cast<std::size_t>(k - 1)] && here >= noise[static_cast<std::size_t>(k + 1)]) {
          // The tone and its spread into the bins either side (as far as
          // they stand 3 dB over the noise around, at most 4 bins).
          tone[static_cast<std::size_t>(k)] = 1;
          for (int d = 1; d <= 4; ++d) {
            const bool near = d == 1;
            if (k - d >= 0 && (near || noise[static_cast<std::size_t>(k - d)] > 2.0 * ref)) tone[static_cast<std::size_t>(k - d)] = 1;
            if (k + d < kBins && (near || noise[static_cast<std::size_t>(k + d)] > 2.0 * ref)) tone[static_cast<std::size_t>(k + d)] = 1;
          }
        }
      }
    }
    // Gains.
    for (int k = 0; k < kBins; ++k) {
      const double f = k * binHz;
      const double p = std::norm(spec[static_cast<std::size_t>(k)]);
      const double n = std::max(noise[static_cast<std::size_t>(k)] * kNoiseBias, 1e-20);
      const double post = p / n;
      const double prior = 0.96 * prevGain[static_cast<std::size_t>(k)] * prevGain[static_cast<std::size_t>(k)] * prevPower[static_cast<std::size_t>(k)] / n +
                           0.04 * std::max(post - 1.0, 0.0);
      double g = std::max(prior / (1.0 + prior), kMinGain);
      if (tone[static_cast<std::size_t>(k)]) g = kToneGain;
      if (f < 150.0 || f > 3800.0) g = kOutOfBandGain;
      prevGain[static_cast<std::size_t>(k)] = g;
      prevPower[static_cast<std::size_t>(k)] = p;
      spec[static_cast<std::size_t>(k)] *= static_cast<float>(g);
      if (k > 0 && k < kN / 2) spec[static_cast<std::size_t>(kN - k)] = std::conj(spec[static_cast<std::size_t>(k)]);
    }
    inv->run(spec.data(), buf.data());
    // Overlap-add (the synthesis window's sum at 75 % overlap is 2).
    const float scale = static_cast<float>(0.5 / kN);
    for (int i = 0; i < kN; ++i) ola[static_cast<std::size_t>(i)] += buf[static_cast<std::size_t>(i)].real() * win[static_cast<std::size_t>(i)] * scale;
    out.insert(out.end(), ola.begin(), ola.begin() + kHop);
    std::copy(ola.begin() + kHop, ola.end(), ola.begin());
    std::fill(ola.end() - kHop, ola.end(), 0.0f);
  }
};

VoiceCleaner::VoiceCleaner(double rate) : impl_(std::make_unique<Impl>(rate)) {}
VoiceCleaner::~VoiceCleaner() = default;

void VoiceCleaner::process(const float* x, std::size_t n, std::vector<float>& out) {
  Impl& m = *impl_;
  for (std::size_t i = 0; i < n; ++i) {
    m.in[static_cast<std::size_t>(m.inPos)] = x[i];
    m.inPos = (m.inPos + 1) % kN;
    if (++m.fill == kHop) {
      m.fill = 0;
      m.frame(out);
    }
  }
}

std::vector<double> VoiceCleaner::tones() const {
  const Impl& m = *impl_;
  std::vector<std::pair<double, double>> t;
  for (int k = 1; k < kBins - 1; ++k)
    if (m.tone[static_cast<std::size_t>(k)] && m.noise[static_cast<std::size_t>(k)] >= m.noise[static_cast<std::size_t>(k - 1)] &&
        m.noise[static_cast<std::size_t>(k)] >= m.noise[static_cast<std::size_t>(k + 1)])
      t.push_back({m.noise[static_cast<std::size_t>(k)], k * m.binHz});
  std::sort(t.rbegin(), t.rend());
  std::vector<double> hz;
  for (const auto& [p, f] : t) hz.push_back(f);
  return hz;
}

}  // namespace hfc
