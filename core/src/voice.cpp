#include "hfc/voice.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <vector>

#include "hfc/dsp.hpp"

namespace hfc {

namespace {

// The smallest size of factors 2, 3 and 5 at or above n.
int smoothAtLeast(int n) {
  while (!isSmooth235(n)) ++n;
  return n;
}

double percentile(std::vector<double> v, double p) {
  if (v.empty()) return 0;
  const auto k = static_cast<std::size_t>(std::clamp(p, 0.0, 1.0) * static_cast<double>(v.size() - 1));
  std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k), v.end());
  return v[k];
}

}  // namespace

struct VoiceDetector::Impl {
  double rate, centre, width;
  int n;                      // frame length (32 ms)
  int nLong;                  // averaged-spectrum length (4 frames)
  int lo, hi;                 // the band's bins in a frame
  int kc;                     // the centre's bin
  int lagLo, lagHi;           // 300 Hz .. 80 Hz
  std::vector<float> win, winLong;
  std::shared_ptr<const Fft> fwd, inv, fwdLong;
  std::vector<cfloat> buf, spec, acIn, acOut, bufLong, specLong;
  std::vector<float> frame, frameLong;
  std::size_t fill = 0, fillLong = 0;
  int framesPerWindow;

  // The current window's frames.
  std::vector<double> energy, peak;
  std::vector<int> top;
  std::vector<double> flux;
  std::vector<double> prevNorm;
  std::vector<double> longPower;
  int longCount = 0;
  std::vector<double> voicePower;  // the averaged spectrum of the voice windows
  int voiceWindows = 0;

  VoiceMeasures last;
  bool found = false;
  std::string side;
  int windows = 0;

  Impl(double r, double c, double w) : rate(r), centre(c), width(w) {
    n = smoothAtLeast(static_cast<int>(std::lround(0.032 * r)));
    nLong = 4 * n;
    const double df = r / n;
    lo = std::max(1, static_cast<int>(std::ceil((c - w / 2) / df)));
    hi = std::min(n / 2 - 1, static_cast<int>(std::floor((c + w / 2) / df)));
    kc = static_cast<int>(std::lround(c / df));
    lagLo = static_cast<int>(r / 300.0);
    lagHi = static_cast<int>(r / 80.0);
    win.resize(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) win[static_cast<std::size_t>(i)] = static_cast<float>(0.5 - 0.5 * std::cos(2 * kPi * i / n));
    winLong.resize(static_cast<std::size_t>(nLong));
    for (int i = 0; i < nLong; ++i)
      winLong[static_cast<std::size_t>(i)] = static_cast<float>(0.5 - 0.5 * std::cos(2 * kPi * i / nLong));
    fwd = sharedFft(n, false);
    inv = sharedFft(n, true);
    fwdLong = sharedFft(nLong, false);
    buf.resize(static_cast<std::size_t>(n));
    spec.resize(static_cast<std::size_t>(n));
    acIn.resize(static_cast<std::size_t>(n));
    acOut.resize(static_cast<std::size_t>(n));
    bufLong.resize(static_cast<std::size_t>(nLong));
    specLong.resize(static_cast<std::size_t>(nLong));
    frame.resize(static_cast<std::size_t>(n));
    frameLong.resize(static_cast<std::size_t>(nLong));
    longPower.assign(static_cast<std::size_t>(nLong / 2), 0.0);
    voicePower.assign(static_cast<std::size_t>(nLong / 2), 0.0);
    framesPerWindow = static_cast<int>(kWindowSeconds * r / n);
  }

  void onFrame() {
    for (int i = 0; i < n; ++i) buf[static_cast<std::size_t>(i)] = cfloat(frame[static_cast<std::size_t>(i)] * win[static_cast<std::size_t>(i)], 0.0f);
    fwd->run(buf.data(), spec.data());
    if (hi <= lo) return;
    double e = 0, best = -1;
    int arg = 0;
    std::vector<double> p(static_cast<std::size_t>(hi - lo + 1));
    std::fill(acIn.begin(), acIn.end(), cfloat(0, 0));
    for (int k = lo; k <= hi; ++k) {
      const double v = std::norm(spec[static_cast<std::size_t>(k)]);
      p[static_cast<std::size_t>(k - lo)] = v;
      e += v;
      if (v > best) {
        best = v;
        arg = k;
      }
      // The band shifted to 0 Hz, as the complex baseband it is.
      acIn[static_cast<std::size_t>(((k - kc) % n + n) % n)] = cfloat(static_cast<float>(v), 0.0f);
    }
    inv->run(acIn.data(), acOut.data());
    const double r0 = acOut[0].real();
    double pk = 0;
    if (r0 > 0)
      for (int lag = lagLo; lag < lagHi && lag < n; ++lag) pk = std::max(pk, acOut[static_cast<std::size_t>(lag)].real() / r0);
    energy.push_back(e);
    peak.push_back(pk);
    top.push_back(arg);
    if (e > 0) {
      for (double& v : p) v /= e;
      if (!prevNorm.empty()) {
        double d = 0;
        for (std::size_t i = 0; i < p.size(); ++i) d += std::fabs(p[i] - prevNorm[i]);
        flux.push_back(d);
      }
      prevNorm = p;
    }
    if (static_cast<int>(energy.size()) >= framesPerWindow) onWindow();
  }

  void onLongFrame() {
    for (int i = 0; i < nLong; ++i)
      bufLong[static_cast<std::size_t>(i)] = cfloat(frameLong[static_cast<std::size_t>(i)] * winLong[static_cast<std::size_t>(i)], 0.0f);
    fwdLong->run(bufLong.data(), specLong.data());
    for (int k = 0; k < nLong / 2; ++k) longPower[static_cast<std::size_t>(k)] += std::norm(specLong[static_cast<std::size_t>(k)]);
    ++longCount;
  }

  // The steepest drop over 100 Hz going outward from inside the band's
  // outer 400 Hz, in dB; `sign` -1 at the lower edge, +1 at the upper.
  double edge(const std::vector<double>& power, int sign) const {
    const double df = rate / nLong;
    const double half = width / 2;
    const int step = std::max(1, static_cast<int>(std::lround(100.0 / df)));
    std::vector<double> db(power.size());
    for (std::size_t k = 0; k < db.size(); ++k) db[k] = 10.0 * std::log10(power[k] + 1e-20);
    double best = 0;
    for (int k = 0; k < static_cast<int>(db.size()); ++k) {
      const double f = k * df - centre;
      if (std::fabs(f) > half + 300 || std::fabs(f) < half - 400 || (f > 0) != (sign > 0)) continue;
      const int j = k + sign * step;
      if (j < 0 || j >= static_cast<int>(db.size())) continue;
      best = std::max(best, db[static_cast<std::size_t>(k)] - db[static_cast<std::size_t>(j)]);
    }
    return best;
  }

  void onWindow() {
    ++windows;
    VoiceMeasures m;
    const double p90 = percentile(energy, 0.9), p50 = percentile(energy, 0.5);
    int pauses = 0, voiced = 0;
    for (std::size_t i = 0; i < energy.size(); ++i) {
      if (energy[i] < p90 / 10) ++pauses;
      if (peak[i] > 0.45 && energy[i] > p50 / 4) ++voiced;
    }
    std::map<int, int> count;
    int most = 0;
    for (int t : top) most = std::max(most, ++count[t]);
    const double frames = static_cast<double>(energy.size());
    m.pauses = pauses / frames;
    m.voiced = voiced / frames;
    m.steady = most / frames;
    m.flux = percentile(flux, 0.5);
    m.voice = m.steady < 0.3 && m.flux >= 1.01 && m.flux <= 1.40 && (m.voiced >= 0.15 || m.pauses >= 0.10);
    m.lowerEdgeDb = edge(longPower, -1);
    m.upperEdgeDb = edge(longPower, +1);
    last = m;
    // Named after two voice windows, the sideband from their spectra added
    // (one window's edges are noisy).
    if (m.voice) {
      for (std::size_t k = 0; k < voicePower.size(); ++k) voicePower[k] += longPower[k];
      ++voiceWindows;
    }
    if (voiceWindows >= kVoiceWindows && !found) {
      found = true;
      const double lower = edge(voicePower, -1), upper = edge(voicePower, +1);
      side = upper > lower + 6 ? "LSB" : lower > upper + 6 ? "USB" : "";
      last.lowerEdgeDb = lower;
      last.upperEdgeDb = upper;
    }
    energy.clear();
    peak.clear();
    top.clear();
    flux.clear();
    prevNorm.clear();
    std::fill(longPower.begin(), longPower.end(), 0.0);
    longCount = 0;
  }
};

VoiceDetector::VoiceDetector(double rate, double centreHz, double widthHz)
    : impl_(std::make_unique<Impl>(rate, centreHz, widthHz)) {}

VoiceDetector::~VoiceDetector() = default;

void VoiceDetector::process(const float* audio, std::size_t count) {
  Impl& m = *impl_;
  for (std::size_t i = 0; i < count; ++i) {
    m.frame[m.fill++] = audio[i];
    m.frameLong[m.fillLong++] = audio[i];
    if (m.fillLong == m.frameLong.size()) {
      m.onLongFrame();
      m.fillLong = 0;
    }
    if (m.fill == m.frame.size()) {
      m.onFrame();
      m.fill = 0;
    }
  }
}

bool VoiceDetector::voice() const { return impl_->found; }
std::string VoiceDetector::sideband() const { return impl_->side; }
const VoiceMeasures& VoiceDetector::measures() const { return impl_->last; }
int VoiceDetector::windows() const { return impl_->windows; }

}  // namespace hfc
