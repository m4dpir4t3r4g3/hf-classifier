// 2G ALE calls found by their eight tones (AleFinder): a weak one with its
// dial, whole, though the detector sees its tones one by one; nothing like it
// in a radar's lines, a chord, a wide signal's fading fringes; and in the
// pipeline one emission that is read, or at least named.
#include <cmath>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include "hfc/ale_finder.hpp"
#include "hfc/channelizer.hpp"
#include "hfc/detector.hpp"
#include "hfc/pipeline.hpp"
#include "iq_scene.hpp"
#include "navtex/ale_synth.hpp"
#include "test_framework.hpp"

using namespace hfc;

namespace {

constexpr double kT0 = 1.7e9, kFs = 12000;

std::vector<AleCall> find(const testing::IqScene& sc, double centre) {
  const auto iq = sc.renderFloat();
  const double rate = sc.sampleRate();
  Channelizer ch(rate);
  Detector det(rate, ch.fftSize(), static_cast<double>(ch.hop()) / rate);
  det.setCentre(centre, kT0);
  AleFinder finder;
  std::vector<AleCall> seen;
  det.setFrameCallback([&](const std::vector<float>& db, const std::vector<float>& floorDb, double utc) {
    if (!finder.frame(db, floorDb, centre - rate / 2, det.binHz(), utc)) return;
    for (const AleCall& c : finder.calls()) {
      bool known = false;
      for (AleCall& s : seen)
        if (s.id == c.id) s = c, known = true;
      if (!known) seen.push_back(c);
    }
  });
  ch.setSpectrumCallback([&](const float* p, std::size_t n, uint64_t s) { det.addSpectrum(p, n, kT0 + static_cast<double>(s) / rate); });
  for (std::size_t i = 0; i < iq.size(); i += 4096) ch.process(iq.data() + i, std::min<std::size_t>(4096, iq.size() - i));
  return seen;
}

// A sounding of some seconds, its power 1; `weak`: one of its tones 8 dB under
// the others, as a fading path leaves it.
std::vector<float> sounding(const std::string& from, int repeats, int weak = -1) {
  navtex::ale::AleChannel ac;
  ac.sampleRate = kFs;
  ac.leadSeconds = ac.tailSeconds = 0.1;
  auto a = navtex::ale::synth2g(navtex::ale::ale2gSound(from, repeats), ac).samples;
  if (weak >= 0) {
    // (What is left of the tone after a narrow notch on it: a resonator's
    // output taken away.)
    const double w = 2 * kPi * (750.0 + 250.0 * weak) / kFs, r = std::exp(-kPi * 110.0 / kFs);
    double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    for (float& v : a) {
      const double y = v - 2 * std::cos(w) * x1 + x2 + 2 * r * std::cos(w) * y1 - r * r * y2;
      x2 = x1, x1 = v, y2 = y1, y1 = y;
      v = static_cast<float>(0.4 * v + 0.6 * y);
    }
  }
  const float g = static_cast<float>(1.0 / std::sqrt(testing::meanPower(a)));
  for (float& v : a) v *= g;
  return a;
}

}  // namespace

TEST(ale_finder_finds_weak_calls_by_their_dial) {
  // 1 dB over the noise in 3 kHz, one tone weaker; and 3 dB under it.
  testing::IqScene sc(62500, 40);
  const double sig = 0.002;
  const auto a = sounding("ABC", 12, 5), b = sounding("XYZ", 12);
  const double seconds = static_cast<double>(a.size()) / kFs;
  sc.addUsbAudio(a, kFs, -10000, 6.0, sig);
  sc.addUsbAudio(b, kFs, 12337, 15.0, sig * std::pow(10.0, -4.0 / 20));
  sc.addNoiseInBand(20 * std::log10(sig) - 1, 3000, 4);
  const auto calls = find(sc, 7.6e6);
  for (const AleCall& c : calls) std::printf("    %+.0f Hz, %.1f-%.1f s, %.1f dB\n", c.dialHz - 7.6e6, c.sinceUtc - kT0, c.lastUtc - kT0, c.contrastDb);
  std::printf("    sent at -10000 Hz, 6.0-%.1f s, and at +12337 Hz, 15.0-%.1f s\n", 6.0 + seconds, 15.0 + seconds);
  CHECK(calls.size() == 2);
  for (const AleCall& c : calls) {
    const bool first = c.dialHz < 7.6e6;
    CHECK(std::fabs(c.dialHz - 7.6e6 - (first ? -10000 : 12337)) < 12);
    const double from = first ? 6.0 : 15.0;
    CHECK(std::fabs(c.sinceUtc - kT0 - from) < 3 && std::fabs(c.lastUtc - kT0 - from - seconds) < 3);
  }
}

TEST(ale_finder_takes_nothing_else_for_a_call) {
  testing::IqScene sc(62500, 24);
  const double sig = 0.002;
  std::mt19937 rng(3);
  std::uniform_real_distribution<double> turn(0, 6.283185307);
  std::normal_distribution<double> g(0, 1);
  // A radar's lines, 250 Hz apart over 10 kHz; a chord of eight; noise of
  // 5 kHz that comes over two paths 4 ms apart.
  auto lines = [&](int count, double first) {
    std::vector<float> a(static_cast<std::size_t>(kFs * 20), 0.0f);
    for (int k = 0; k < count; ++k) {
      const double w = 6.283185307 * (first + 250.0 * k) / kFs, p = turn(rng);
      for (std::size_t i = 0; i < a.size(); ++i) a[i] += static_cast<float>(std::cos(w * static_cast<double>(i) + p));
    }
    return a;
  };
  sc.addUsbAudio(lines(20, 500), kFs, -24000, 2.0, sig);
  sc.addUsbAudio(lines(8, 750), kFs, -8000, 2.0, sig);
  std::vector<float> n(static_cast<std::size_t>(kFs * 20)), two = n;
  for (float& v : n) v = static_cast<float>(g(rng));
  for (std::size_t i = 48; i < n.size(); ++i) two[i] = n[i] + n[i - 48];
  sc.addUsbAudio(two, kFs, 8000, 2.0, 3 * sig);
  sc.addNoiseInBand(20 * std::log10(sig) - 10, 3000, 4);
  const auto calls = find(sc, 7.6e6);
  for (const AleCall& c : calls) std::printf("    %+.0f Hz, %.1f-%.1f s, %.1f dB\n", c.dialHz - 7.6e6, c.sinceUtc - kT0, c.lastUtc - kT0, c.contrastDb);
  CHECK(calls.empty());
}

TEST(detector_takes_back_a_call_that_was_none) {
  // A signal of 2 kHz that is there for 25 s, and that the finder took for a
  // call between 3 and 7 s: afterwards it is an emission like any other (the
  // same, or its successor).
  testing::IqScene sc(62500, 32);
  std::mt19937 rng(9);
  std::normal_distribution<double> g(0, 0.002);
  std::vector<float> n(static_cast<std::size_t>(kFs * 25));
  double y1 = 0, y2 = 0;
  for (float& v : n) {
    // (Noise about 1600 Hz.)
    const double r = 0.75, y = g(rng) + 2 * r * std::cos(6.283185307 * 1600 / kFs) * y1 - r * r * y2;
    y2 = y1, y1 = y;
    v = static_cast<float>(y);
  }
  sc.addUsbAudio(n, kFs, 0, 2.0);
  sc.addNoiseInBand(-85, 3000, 4);
  const auto iq = sc.renderFloat();
  Channelizer ch(62500);
  Detector det(62500, ch.fftSize(), static_cast<double>(ch.hop()) / 62500);
  det.setCentre(7.6e6, kT0);
  WideSignal call;
  call.id = 77;
  call.kind = WideSignal::Kind::Ale;
  call.loHz = 7.6e6 + 690, call.hiHz = 7.6e6 + 2560, call.dialHz = 7.6e6, call.sinceUtc = kT0 + 2;
  bool was = false, still = false, there = false;
  ch.setSpectrumCallback([&](const float* p, std::size_t k, uint64_t s) {
    const double t = static_cast<double>(s) / 62500;
    det.setWideSignals(t > 3 && t < 7 ? std::vector<WideSignal>{call} : std::vector<WideSignal>{});
    det.addSpectrum(p, k, kT0 + t);
    for (const Emission& e : det.active()) {
      if (e.bandwidthHz() < 800) continue;
      if (t > 4 && t < 7) was = was || e.wide.id == 77;
      if (t > 18 && t < 26) there = true, still = still || e.wide.id != 0;
    }
  });
  for (std::size_t i = 0; i < iq.size(); i += 4096) ch.process(iq.data() + i, std::min<std::size_t>(4096, iq.size() - i));
  std::printf("    taken for a call: %s; from 18 s on: %s, %s\n", was ? "yes" : "no", there ? "there" : "gone", still ? "still a call" : "no call");
  CHECK(was && there && !still);
}

TEST(pipeline_reads_a_weak_ale_call_whole) {
  testing::IqScene sc(62500, 40);
  const double sig = 0.002, dial = 7.6e6 - 10000, faint = 7.6e6 + 12000;
  sc.addUsbAudio(sounding("ABC", 14, 5), kFs, dial - 7.6e6, 6.0, sig);
  sc.addUsbAudio(sounding("XYZ", 14), kFs, faint - 7.6e6, 8.0, sig * std::pow(10.0, -7.0 / 20));
  sc.addNoiseInBand(20 * std::log10(sig) - 2, 3000, 4);
  const auto iq = sc.renderFloat();
  for (const bool on : {true, false}) {
    Pipeline::Config cfg;
    cfg.ale = on;
    Pipeline p(cfg);
    int whole = 0, pieces = 0;
    std::string read, named;
    EmissionFeatures told;
    p.setFeaturesCallback([&](uint64_t, const EmissionFeatures& f) {
      if (f.dialHz > 0) told = f;
    });
    p.setDecodeCallback([&](const DecodeEvent& d) { (std::fabs(d.freqHz - dial - 1625) < 800 ? read : named) += d.decoder + ": " + d.text + " | "; });
    p.setEmissionCallback([&](Pipeline::EmissionEvent k, const Emission& e) {
      if (k != Pipeline::EmissionEvent::Ended || e.mergedInto) return;
      if (e.centreHz < 7.6e6) e.wide.kind == WideSignal::Kind::Ale && e.wide.id ? ++whole : ++pieces;
    });
    p.configure(sc.sampleRate(), 7.6e6, kT0);
    for (std::size_t i = 0; i < iq.size(); i += 4096) {
      p.process(iq.data() + i, std::min<std::size_t>(4096, iq.size() - i), kT0 + static_cast<double>(i) / sc.sampleRate());
      p.poll();
    }
    p.flush();
    std::printf("    %s: %d whole, %d in pieces; %s; the faint one: %s\n", on ? "with it" : "without", whole, pieces, read.c_str(), named.c_str());
    if (!on) continue;
    CHECK(whole == 1 && read.find("ABC") != std::string::npos);
    CHECK(named.find("XYZ") != std::string::npos);
    CHECK(told.modulation == "MFSK" && told.tones == 8 && told.symbolRate == 125);
  }
}
