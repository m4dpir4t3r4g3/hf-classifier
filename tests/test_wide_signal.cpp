// Wide signals (WideSignalFinder): radars, DRM and a wideband modem, built
// as on the air, must be found, named and followed as one emission each, and
// so must serial modems (by their frames, idle ones too); what resembles
// them (a crowd of Morse stations, an AM station, switching noise, noise
// alone) must not be taken for one.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>

#include "hfc/channelizer.hpp"
#include "hfc/drm.hpp"
#include "hfc/pipeline.hpp"
#include "hfc/serial_modem.hpp"
#include "hfc/wide_signal.hpp"
#include "demo_scene.hpp"
#include "iq_scene.hpp"
#include "morse/synth.hpp"
#include "navtex/ale_pdu.hpp"
#include "navtex/ale_synth.hpp"
#include "signals.hpp"
#include "test_framework.hpp"

using namespace hfc;

namespace {

constexpr double kT0 = 1.7e9;
constexpr double kAudio = 48000.0;  // the scenes' wide "audio"

// `seconds` of a radar: every `periodMs` a sweep of `sweepMs` from `f0` to
// `f1` Hz (down when f1 < f0), RMS 1 while it sends. `turn`: each pulse of a
// phase of its own.
std::vector<float> radar(double f0, double f1, double periodMs, double sweepMs, double seconds, bool turn = false) {
  std::mt19937 rng(5);
  std::vector<float> a(static_cast<std::size_t>(seconds * kAudio), 0.0f);
  const double T = periodMs / 1e3, d = sweepMs / 1e3;
  long last = -1;
  double phase0 = 0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    const double t = static_cast<double>(i) / kAudio;
    const long n = static_cast<long>(std::floor(t / T));
    const double u = t - static_cast<double>(n) * T;
    if (n != last && turn) phase0 = 2 * kPi * static_cast<double>(rng() % 1000) / 1000.0;
    last = n;
    if (u >= d) continue;
    // The edges rounded over a tenth of a millisecond.
    const double edge = std::min({1.0, u / 1e-4, (d - u) / 1e-4});
    a[i] = static_cast<float>(std::sqrt(2.0) * edge * std::cos(phase0 + 2 * kPi * (f0 * u + 0.5 * (f1 - f0) * u * u / d)));
  }
  return a;
}

// QPSK of `baud` around `fc` Hz, root-raised cosine (25 %), RMS 1. The first
// `known` of every `frame` symbols are the same in every frame.
std::vector<float> modem(double fc, double baud, int frame, int known, double seconds, unsigned seed, double startSymbols = 0) {
  std::mt19937 rng(seed);
  const double sps = kAudio / baud, beta = 0.25;
  const std::size_t n = static_cast<std::size_t>(seconds * kAudio);
  const std::size_t symbols = static_cast<std::size_t>(static_cast<double>(n) / sps) + 2;
  std::vector<std::complex<double>> fixed(static_cast<std::size_t>(known)), s(symbols);
  for (auto& v : fixed) v = std::polar(1.0, kPi / 4 + kPi / 2 * static_cast<double>(rng() % 4));
  for (std::size_t k = 0; k < symbols; ++k) {
    const std::size_t at = (k + static_cast<std::size_t>(startSymbols)) % static_cast<std::size_t>(frame);
    s[k] = at < fixed.size() ? fixed[at] : std::polar(1.0, kPi / 4 + kPi / 2 * static_cast<double>(rng() % 4));
  }
  auto pulse = [&](double t) {  // t in symbols
    if (std::fabs(t) < 1e-9) return 1.0 - beta + 4.0 * beta / kPi;
    const double x = 4.0 * beta * t;
    if (std::fabs(std::fabs(x) - 1.0) < 1e-6)
      return beta / std::sqrt(2.0) * ((1 + 2 / kPi) * std::sin(kPi / (4 * beta)) + (1 - 2 / kPi) * std::cos(kPi / (4 * beta)));
    return (std::sin(kPi * t * (1 - beta)) + x * std::cos(kPi * t * (1 + beta))) / (kPi * t * (1 - x * x));
  };
  std::vector<float> a(n);
  double power = 0;
  for (std::size_t i = 0; i < n; ++i) {
    const double t = static_cast<double>(i) / sps;
    const long c = std::lround(t);
    std::complex<double> v = 0;
    for (long k = std::max(0L, c - 6); k <= std::min(static_cast<long>(symbols) - 1, c + 6); ++k)
      v += s[static_cast<std::size_t>(k)] * pulse(t - static_cast<double>(k));
    a[i] = static_cast<float>((v * std::polar(1.0, 2 * kPi * fc * static_cast<double>(i) / kAudio)).real());
    power += static_cast<double>(a[i]) * a[i];
  }
  const float g = static_cast<float>(1.0 / std::sqrt(power / static_cast<double>(n)));
  for (float& v : a) v *= g;
  return a;
}

struct Looked {
  std::vector<WideSignal> seen;  // each as last reported
  double first = -1;             // when the first was reported, seconds from the start
};

Looked look(const testing::IqScene& sc, double centre, bool print = false) {
  const auto iq = sc.render();
  const double rate = sc.sampleRate();
  Channelizer ch(rate);
  WideSignalFinder f(rate, ch.fftSize());
  f.setCentre(centre);
  Looked r;
  if (print)
    f.setMeasuredCallback([](const WideSignalFinder::Measured& m) {
      std::printf("    %.1f %.1f-%.1f lag %.2f mult %.2f W %.0f slope %.2f gain %.2f tog %.2f split %.2f agree %.2f contrast %.1f share %.2f snr %.0f %s\n",
                  m.utc - kT0, m.loHz / 1e3, m.hiHz / 1e3, m.lagMs, m.multiples, m.widthKhz, m.slope, m.gain, m.together, m.split, m.agree,
                  m.contrast, m.share, m.snr, m.accepted ? "taken" : "");
    });
  ch.setBlockCallback([&](const cfloat* x, std::size_t, uint64_t block, uint64_t at) {
    const double utc = kT0 + static_cast<double>(at) / rate;
    if (!f.addBlock(x, block, utc)) return;
    for (const WideSignal& s : f.signals()) {
      if (r.first < 0) r.first = utc - kT0;
      auto it = std::find_if(r.seen.begin(), r.seen.end(), [&](const WideSignal& o) { return o.id == s.id; });
      if (it == r.seen.end()) r.seen.push_back(s);
      else *it = s;
    }
  });
  for (std::size_t i = 0; i < iq.size() / 2; i += 8192) ch.process(iq.data() + 2 * i, std::min<std::size_t>(8192, iq.size() / 2 - i));
  return r;
}

struct Followed {
  std::vector<Emission> emissions;  // as ended
  std::vector<DecodeEvent> decodes;
};

Followed follow(const std::vector<std::complex<float>>& iq, double rate, double centre, const Pipeline::Config& cfg = {}) {
  Pipeline p(cfg);
  Followed r;
  p.setDecodeCallback([&](const DecodeEvent& d) { r.decodes.push_back(d); });
  p.setEmissionCallback([&](Pipeline::EmissionEvent k, const Emission& e) {
    if (k == Pipeline::EmissionEvent::Ended) r.emissions.push_back(e);
  });
  p.configure(rate, centre, kT0);
  for (std::size_t i = 0; i < iq.size(); i += 4096) {
    const std::size_t n = std::min<std::size_t>(4096, iq.size() - i);
    p.process(iq.data() + i, n, kT0 + static_cast<double>(i) / rate);
    p.poll();
  }
  p.flush();
  return r;
}

Followed follow(const testing::IqScene& sc, double centre) { return follow(sc.renderFloat(), sc.sampleRate(), centre); }

// STANAG 4285 as sent (its own synchronisation), its carrier at 1800 Hz of
// 12 kHz audio, RMS 1.
std::vector<float> stanag4285(double seconds, unsigned seed) {
  testing::SerialModem m;
  m.pattern = knownSymbolPatterns()[0].symbols;
  auto a = testing::serialModem(m, seconds, seed, 12000, 1800);
  const float g = static_cast<float>(1.0 / std::sqrt(testing::meanPower(a)));
  for (float& v : a) v *= g;
  return a;
}

// Windowed-sinc low-pass of `taps` (odd), its edge at `edge` of the sample rate.
std::vector<float> lowPass(int taps, double edge) {
  std::vector<float> h(static_cast<std::size_t>(taps));
  for (int i = 0; i < taps; ++i) {
    const double t = i - (taps - 1) / 2, w = 0.42 - 0.5 * std::cos(2 * kPi * i / (taps - 1)) + 0.08 * std::cos(4 * kPi * i / (taps - 1));
    h[static_cast<std::size_t>(i)] = static_cast<float>(w * (t == 0 ? 2 * edge : std::sin(2 * kPi * edge * t) / (kPi * t)));
  }
  return h;
}

template <class T>
std::vector<T> filtered(const std::vector<T>& x, const std::vector<float>& h) {
  std::vector<T> y(x.size());
  const long half = static_cast<long>(h.size() / 2), n = static_cast<long>(x.size());
  for (long i = 0; i < n; ++i) {
    T v{};
    for (long k = std::max(-half, i - n + 1); k <= std::min(half, i); ++k) v += h[static_cast<std::size_t>(k + half)] * x[static_cast<std::size_t>(i - k)];
    y[static_cast<std::size_t>(i)] = v;
  }
  return y;
}

}  // namespace

TEST(wide_finder_names_a_continuous_radar_below_the_noise) {
  // 20 kHz up, 50 times a second, at the level of the noise in its band
  // less 6 dB: nothing shows in a spectrum.
  testing::IqScene sc(125000, 8);
  sc.addNoiseInBand(-40, 20000, 3);
  sc.addUsbAudio(radar(1000, 21000, 20, 20, 8), kAudio, -16000, 0, 0.01 * std::pow(10.0, -6.0 / 20));
  const Looked r = look(sc, 8e6);
  CHECK(r.seen.size() == 1);
  if (r.seen.empty()) return;
  const WideSignal& s = r.seen[0];
  std::printf("    found after %.1f s: %.1f-%.1f kHz, every %.3f ms, %.2f ms/kHz: %s\n", r.first, s.loHz / 1e3, s.hiHz / 1e3, s.periodMs,
              s.sweepMsPerKhz, s.text(s.hiHz - s.loHz).c_str());
  CHECK(s.kind == WideSignal::Kind::Radar);
  CHECK_NEAR(s.periodMs, 20.0, 0.02);
  CHECK_NEAR(s.sweepMsPerKhz, 1.0, 0.1);
  CHECK_NEAR(s.loHz, 8e6 - 15000, 2500);
  CHECK_NEAR(s.hiHz, 8e6 + 5000, 2500);
  CHECK(r.first < 3.5);
}

TEST(wide_finder_names_a_pulsed_radar_with_its_direction) {
  // 14 kHz downwards in 3.5 ms, 40 times a second; and the same again with
  // pulses of a phase of their own each (only its power repeats).
  for (const bool turn : {false, true}) {
    testing::IqScene sc(125000, 8);
    sc.addNoiseInBand(-50, 14000, 4);
    sc.addUsbAudio(radar(16000, 2000, 25, 3.5, 8, turn), kAudio, 10000, 0, 0.02);
    const Looked r = look(sc, 6.4e6);
    CHECK(r.seen.size() == 1);
    if (r.seen.empty()) continue;
    const WideSignal& s = r.seen[0];
    std::printf("    phases %s: after %.1f s %.1f-%.1f kHz, every %.3f ms, %.2f ms/kHz\n", turn ? "random" : "fixed", r.first, s.loHz / 1e3,
                s.hiHz / 1e3, s.periodMs, s.sweepMsPerKhz);
    CHECK(s.kind == WideSignal::Kind::Radar);
    CHECK_NEAR(s.periodMs, 25.0, 0.1);
    CHECK_NEAR(s.sweepMsPerKhz, -0.25, 0.06);
  }
}

TEST(wide_finder_names_drm_and_a_wideband_modem) {
  testing::IqScene sc(125000, 8);
  sc.addNoiseInBand(-50, 10000, 5);
  // DRM mode B, 10 kHz; 10 dB above the noise.
  const auto drm = drmTestAudio('B', 24000, 1000, 206, 8);
  sc.addUsbAudio(drm, 24000, 20000, 0, 0.01 / std::sqrt(testing::meanPower(drm)));
  // 16 kBd, 20 kHz wide, a third of every 40 ms frame known; at the level of
  // the noise.
  sc.addUsbAudio(modem(12000, 16000, 640, 213, 8, 7), kAudio, -45000, 0, 0.0045);
  const Looked r = look(sc, 9.7e6);
  const WideSignal *a = nullptr, *b = nullptr;
  for (const WideSignal& s : r.seen) {
    std::printf("    %.1f-%.1f kHz %s\n", s.loHz / 1e3, s.hiHz / 1e3, s.text(s.hiHz - s.loHz).c_str());
    if (s.kind == WideSignal::Kind::Drm) a = &s;
    if (s.kind == WideSignal::Kind::Data) b = &s;
  }
  CHECK(r.seen.size() == 2 && a && b);
  if (!a || !b) return;
  CHECK(a->drmMode == 'B');
  CHECK_NEAR(a->loHz, 9.7e6 + 21000, 1500);
  CHECK_NEAR(a->hiHz, 9.7e6 + 30650, 1500);
  CHECK_NEAR(b->periodMs, 40.0, 0.05);
  CHECK_NEAR(b->loHz, 9.7e6 - 43000, 2500);
  CHECK_NEAR(b->hiHz, 9.7e6 - 23000, 2500);
}

TEST(wide_finder_finds_serial_modems_side_by_side_each_by_itself) {
  // Four serial modems, one every 3 kHz, with STANAG 4285's frame (256
  // symbols at 2400 Bd, 80 known), each with a timing of its own: no wide
  // signal, but four modems; and one of 1500 Bd, 6 dB below the noise in its
  // band, with a frame of 93.33 ms.
  testing::IqScene sc(62500, 8);
  sc.addNoiseInBand(-40, 3000, 8);
  const double carrier[] = {0, 3007, 6001, 9013};
  for (int k = 0; k < 4; ++k)
    sc.addUsbAudio(modem(3000 + carrier[k], 2400, 256, 80, 8, 20u + static_cast<unsigned>(k), 70.0 * k * k), kAudio, -10000, 0, 0.02);
  sc.addUsbAudio(modem(3000, 1500, 140, 50, 8, 30), kAudio, 12000, 0, 0.01 * std::pow(10.0, -8.0 / 20));
  const Looked r = look(sc, 6.45e6);
  int modems = 0, weak = 0;
  for (const WideSignal& s : r.seen) {
    std::printf("    %.2f-%.2f kHz, frame %.2f ms\n", s.loHz / 1e3, s.hiHz / 1e3, s.periodMs);
    CHECK(s.kind == WideSignal::Kind::Modem);
    const double mid = 0.5 * (s.loHz + s.hiHz) - 6.45e6;
    for (double c : carrier)
      if (std::fabs(mid - (c - 7000)) < 300 && std::fabs(s.periodMs - 106.667) < 0.01) ++modems;
    if (std::fabs(mid - 15000) < 300 && std::fabs(s.periodMs - 93.333) < 0.01) ++weak;
  }
  CHECK(modems == 4 && weak == 1 && r.seen.size() == 5);
}

// A very strong modem's copies elsewhere in the band, the receiver's own
// making (47 dB below it, every 13.8 kHz either side on a user's receiver),
// repeat after its frame as it does: no modems. A weak one that is its own
// stays.
TEST(wide_finder_takes_no_copy_for_a_modem) {
  testing::IqScene sc(125000, 10);
  const auto strong = modem(12000, 2400, 256, 80, 9, 50);
  sc.addUsbAudio(strong, kAudio, -12000, 0.3, 0.1);
  for (const double at : {-13800.0, 13800.0, 27600.0}) sc.addUsbAudio(strong, kAudio, -12000 + at, 0.3, 0.1 * std::pow(10.0, -47.0 / 20));
  sc.addUsbAudio(modem(12000, 2400, 256, 80, 9, 51, 100), kAudio, -12000 - 40000, 0.3, 0.1 * std::pow(10.0, -47.0 / 20));
  sc.addNoiseInBand(20 * std::log10(0.1) - 47, 2500, 52);
  const Looked r = look(sc, 5e6);
  for (const WideSignal& s : r.seen) std::printf("    %+.1f to %+.1f kHz, frame %.2f ms\n", (s.loHz - 5e6) / 1e3, (s.hiHz - 5e6) / 1e3, s.periodMs);
  int there = 0, others = 0;
  for (const WideSignal& s : r.seen) {
    const double mid = 0.5 * (s.loHz + s.hiHz) - 5e6;
    (std::fabs(mid) < 500 || std::fabs(mid + 40000) < 500 ? there : others) += 1;
  }
  CHECK(there == 2 && others == 0);
}

TEST(wide_finder_takes_nothing_else_for_a_wide_signal) {
  {
    // Thirty Morse stations in 15 kHz, an AM station (a carrier and both
    // sidebands of speech), and voices.
    testing::IqScene sc(62500, 8);
    sc.addNoiseInBand(-60, 3000, 9);
    const char* words[] = {"CQ TEST DE LZ1ABC LZ1ABC TEST", "5NN TU DL1XYZ 599 042 EE QRZ", "OH2BH DE UA9MA 5NN 14 TU CQ"};
    for (int k = 0; k < 30; ++k) {
      morse::SynthConfig c;
      c.sampleRate = 12000;
      c.wpm = 18 + k % 13;
      c.toneHz = 700;
      const auto a = morse::synthesize(words[k % 3], c).samples;
      sc.addUsbAudio(a, 12000, -22000 + 500.0 * k - 700 + 37 * (k % 5), 0.13 * (k % 7), 0.004 * (1 + k % 4));
    }
    sc.addCarrier(12000, 0.05, 0, 8);
    sc.addDsbAudio(testing::speechLikeAudio(8, 3), 12000, 12000, 0, 0.1);
    for (int k = 0; k < 3; ++k) sc.addUsbAudio(testing::speechLikeAudio(8, 10u + static_cast<unsigned>(k)), 12000, 18000 + 3000.0 * k, 0, 0.05);
    const Looked r = look(sc, 7.02e6);
    CHECK(r.seen.empty());
  }
  {
    // Switching noise: the same pulse 100 times a second, at every frequency
    // at once. (Here only 24 kHz of it: a block of energy, but no signal with
    // a name.)
    testing::IqScene sc(62500, 8);
    sc.addNoiseInBand(-60, 3000, 10);
    std::vector<float> a(static_cast<std::size_t>(8 * kAudio), 0.0f);
    for (std::size_t i = 100; i + 2 < a.size(); i += static_cast<std::size_t>(kAudio / 100)) a[i] = 1.0f, a[i + 1] = -0.6f, a[i + 2] = 0.2f;
    sc.addUsbAudio(a, kAudio, -12000, 0, 0.2);
    const Looked r = look(sc, 4e6);
    for (const WideSignal& s : r.seen) CHECK(s.kind == WideSignal::Kind::Unknown);
  }
  {
    // A DSC call's 100 Bd beside a radiofax's start tone (300 Hz) and phasing
    // lines, 4.5 kHz apart as in the demo: both come back after 10 ms, but
    // each at a time of its own. The demo's part, begun at several moments.
    const auto part = testing::demoScene()[1];
    for (const int from : {0, 8562, 17125, 25687, 34250, 42812}) {
      Channelizer ch(part.sampleRate);
      WideSignalFinder f(part.sampleRate, ch.fftSize());
      f.setCentre(part.centreHz);
      int radars = 0;
      ch.setBlockCallback([&](const cfloat* x, std::size_t, uint64_t block, uint64_t at) {
        if (!f.addBlock(x, block, kT0 + static_cast<double>(at) / part.sampleRate)) return;
        for (const WideSignal& s : f.signals()) radars += s.kind == WideSignal::Kind::Radar;
      });
      const std::size_t end = static_cast<std::size_t>(from) + 15 * 62500;
      for (std::size_t i = static_cast<std::size_t>(from); i < end; i += 8192)
        ch.process(part.iq.data() + 2 * i, std::min<std::size_t>(8192, end - i));
      CHECK(radars == 0);
    }
  }
  {
    testing::IqScene sc(250000, 8);
    sc.addNoise(-40, 11);
    const Looked r = look(sc, 5e6);
    CHECK(r.seen.empty());
  }
}

TEST(a_wide_signal_is_one_emission_and_a_station_on_top_of_it_another) {
  // A radar 10 dB above the noise and a Morse station inside its band 25 dB
  // above it: two emissions there, both named; whatever began as pieces of
  // the radar, before it was found, ended as part of it.
  testing::IqScene sc(125000, 24);
  sc.addNoiseInBand(-50, 20000, 12);
  sc.addUsbAudio(radar(1000, 21000, 25, 25, 22), kAudio, -16000, 1, 0.01);
  morse::SynthConfig c;
  c.sampleRate = 12000;
  c.wpm = 20;
  c.toneHz = 700;
  sc.addUsbAudio(morse::synthesize("VVV CQ CQ DE LZ1ABC LZ1ABC K CQ DE LZ1ABC", c).samples, 12000, -4000 - 700, 2.5, 0.05);
  const Followed r = follow(sc, 8e6);
  const Emission* whole = nullptr;
  int alone = 0;
  for (const Emission& e : r.emissions) {
    if (e.wide.id) whole = &e;
    else if (!e.mergedInto) ++alone;
  }
  CHECK(whole != nullptr);
  if (!whole) return;
  std::printf("    the radar: %.1f-%.1f s, %.1f kHz wide, SNR %.1f dB; %d emissions, %d of their own\n", whole->startUtc - kT0,
              whole->endUtc - kT0, whole->occupiedHz() / 1e3, whole->meanSnrDb, static_cast<int>(r.emissions.size()), alone);
  for (const Emission& e : r.emissions)
    if (!e.wide.id) std::printf("    %.2f kHz, %.0f Hz wide, %.1f-%.1f s, duty %.2f%s\n", e.centreHz / 1e3, e.bandwidthHz(), e.startUtc - kT0, e.endUtc - kT0, e.duty, e.mergedInto ? " (part)" : "");
  CHECK(alone == 1);
  CHECK(whole->startUtc < kT0 + 3.0 && whole->endUtc > kT0 + 21.0);
  CHECK_NEAR(whole->occupiedHz(), 20000, 1500);
  bool named = false, read = false;
  for (const DecodeEvent& d : r.decodes) {
    if (d.decoder == "Radar") named = named || (d.emissionId == whole->id && d.text.find("40 a second") != std::string::npos);
    if (d.decoder == "CW") read = read || d.text.find("LZ1ABC") != std::string::npos;
    CHECK(d.decoder == "Radar" || d.decoder == "CW");
  }
  if (!named || !read)
    for (const DecodeEvent& d : r.decodes) std::printf("    %s %.1f: %s\n", d.decoder.c_str(), d.freqHz, d.text.c_str());
  CHECK(named && read);
  for (const Emission& e : r.emissions)
    if (e.mergedInto) CHECK(e.mergedInto == whole->id);
}

TEST(morse_stations_on_top_of_a_radar_stay_whole) {
  // A radar over the 80 m band, 10 dB above the noise, and six Morse stations
  // in its band, each calling, listening for seven seconds and calling
  // again: one emission each, not a piece for every pause (on a user's
  // recordings of 2026-11-20, 150 emissions would have become 500).
  testing::IqScene sc(62500, 36);
  sc.addNoiseInBand(-50, 14000, 15);
  sc.addUsbAudio(radar(15000, 1000, 25, 3.6, 35), kAudio, -8000, 0.5, 0.01);
  const char* calls[] = {"CQ CQ DE LZ1ABC LZ1ABC K", "CQ CQ DE DL2XYZ DL2XYZ K", "CQ CQ DE OH3DEF OH3DEF K",
                         "CQ CQ DE YO4GHI YO4GHI K", "CQ CQ DE F5KLM F5KLM K",   "CQ CQ DE IK2NOP IK2NOP K"};
  for (int k = 0; k < 6; ++k) {
    morse::SynthConfig c;
    c.sampleRate = 12000;
    c.wpm = 24 + 2 * k;
    c.toneHz = 700;
    const auto a = morse::synthesize(calls[k], c).samples;
    const double t = 0.3 + 0.7 * k, hz = -5500.0 + 2100.0 * k - 700;
    sc.addUsbAudio(a, 12000, hz, t, 0.06);
    sc.addUsbAudio(a, 12000, hz, t + static_cast<double>(a.size()) / 12000 + 7.0, 0.06);
  }
  const Followed r = follow(sc, 3.52e6);
  int own = 0, merged = 0;
  for (const Emission& e : r.emissions) {
    if (e.wide.id) continue;
    if (e.mergedInto) ++merged;
    else ++own;
    std::printf("    %.2f kHz, %.0f Hz wide, %.1f-%.1f s%s\n", e.centreHz / 1e3, e.bandwidthHz(), e.startUtc - kT0, e.endUtc - kT0, e.mergedInto ? " (part)" : "");
  }
  int read = 0;
  for (const char* call : calls) {
    const std::string sign = std::string(call).substr(9, std::string(call).find(' ', 9) - 9);
    bool seen = false;
    for (const DecodeEvent& d : r.decodes) seen = seen || (d.decoder == "CW" && d.text.find(sign) != std::string::npos);
    if (!seen) std::printf("    %s not read\n", sign.c_str());
    read += seen;
  }
  std::printf("    %d emissions beside the radar, %d parts of it, %d of 6 calls read\n", own, merged, read);
  CHECK(own == 6);
  CHECK(read == 6);
}

TEST(an_idle_modem_is_one_emission_and_no_morse) {
  // Between messages a modem sends a pattern: its known symbols, then the
  // same symbol again and again, a line of which comes and goes with the
  // frame (dashes to a Morse decoder). Only the lines stand out of the noise.
  testing::IqScene sc(62500, 40);
  sc.addNoiseInBand(-40, 3000, 16);
  // 224 symbols at 2400 Bd: 56 known ones, then eight different ones in turn.
  std::mt19937 rng(9);
  std::vector<std::complex<double>> known(56), idle(15);
  for (auto& v : known) v = std::polar(1.0, kPi / 4 * static_cast<double>(rng() % 8));
  for (auto& v : idle) v = std::polar(1.0, kPi / 4 * static_cast<double>(rng() % 8));
  const std::size_t n = static_cast<std::size_t>(40 * kAudio);
  std::vector<float> a(n);
  const double sps = kAudio / 2400.0;
  std::complex<double> y(0, 0);
  for (std::size_t i = 0; i < n; ++i) {
    const std::size_t k = static_cast<std::size_t>(static_cast<double>(i) / sps), at = k % 224;
    const std::complex<double> v = at < 56 ? known[at] : idle[(at - 56) % 15] * ((k / 224) % 7 == 3 ? -1.0 : 1.0);
    y += 0.12 * (v - y);  // (about 1 kHz either side)
    a[i] = static_cast<float>((y * std::polar(1.0, 2 * kPi * 1800.0 * static_cast<double>(i) / kAudio)).real());
  }
  const double p = std::sqrt(testing::meanPower(a));
  for (float& v : a) v = static_cast<float>(v / p);
  sc.addUsbAudio(a, kAudio, 5000, 0, 0.02);
  const Followed r = follow(sc, 6.44e6);
  int whole = 0, pieces = 0;
  for (const Emission& e : r.emissions) {
    if (e.wide.id && e.wide.kind == WideSignal::Kind::Modem) {
      ++whole;
      std::printf("    %.2f-%.2f kHz, %.1f-%.1f s, frame %.2f ms\n", e.loHz / 1e3, e.hiHz / 1e3, e.startUtc - kT0, e.endUtc - kT0, e.wide.periodMs);
      CHECK(e.startUtc < kT0 + 2 && e.endUtc > kT0 + 38);
    } else if (!e.mergedInto) {
      ++pieces;
      std::printf("    a piece: %.2f-%.2f kHz, %.1f-%.1f s\n", e.loHz / 1e3, e.hiHz / 1e3, e.startUtc - kT0, e.endUtc - kT0);
    }
  }
  CHECK(whole == 1 && pieces == 0);
  for (const DecodeEvent& d : r.decodes) {
    if (d.decoder == "CW") std::printf("    Morse: %s\n", d.text.c_str());
    CHECK(d.decoder != "CW");
  }
}

TEST(a_radar_that_comes_and_goes_stays_one_emission) {
  // Four seconds on the air, eleven off, four on (as many work).
  testing::IqScene sc(62500, 24);
  sc.addNoiseInBand(-50, 10000, 13);
  const auto a = radar(1000, 11000, 15, 15, 4);
  sc.addUsbAudio(a, kAudio, -5000, 1, 0.015);
  sc.addUsbAudio(a, kAudio, -5000, 16, 0.015);
  const Followed r = follow(sc, 6.46e6);
  int radars = 0;
  for (const Emission& e : r.emissions)
    if (e.wide.id) {
      ++radars;
      std::printf("    %.1f-%.1f s, duty %.2f\n", e.startUtc - kT0, e.endUtc - kT0, e.duty);
      CHECK(e.startUtc < kT0 + 3.5 && e.endUtc > kT0 + 18.5);
      CHECK(e.duty < 0.5);
    }
  CHECK(radars == 1);
}

TEST(wide_finder_works_at_every_sample_rate) {
  // High rates go through the band in parts, with shorter blocks; the cost
  // stays bounded.
  for (const double rate : {62500.0, 250000.0, 1e6, 4e6}) {
    testing::IqScene sc(rate, 8);
    sc.addNoiseInBand(-50, 20000, 14);
    sc.addUsbAudio(radar(1000, 21000, 25, 25, 8), kAudio, -0.3 * rate + 2000, 0, 0.01);
    const Looked r = look(sc, 1e7);
    const bool right = r.seen.size() == 1 && r.seen[0].kind == WideSignal::Kind::Radar && std::fabs(r.seen[0].periodMs - 25.0) < 0.05;
    if (!right) std::printf("    at %.0f S/s: %d signals\n", rate, static_cast<int>(r.seen.size()));
    CHECK(right);
  }
}

TEST(an_automatic_recording_has_its_modems_whole) {
  // The program's own recordings: 12 kS/s of which 10 kHz are recorded, the
  // rest empty. With two modems filling most of it, what is left to measure
  // the noise on is little more than that, and partly those empty edges: the
  // noise came out tens of dB too high, and everything went under it.
  testing::IqScene sc(12000, 40);
  sc.addNoiseInBand(-46, 3000, 41);
  sc.addUsbAudio(stanag4285(40, 42), 12000, -3400 - 1800, 0, 0.01);
  sc.addUsbAudio(stanag4285(40, 43), 12000, 1650 - 1800, 0, 0.01);
  auto iq = filtered(sc.renderFloat(), lowPass(301, 5150.0 / 12000));
  const Followed r = follow(iq, 12000, 9.0988e6);
  int whole = 0, named = 0;
  for (const Emission& e : r.emissions) {
    if (e.mergedInto) continue;
    std::printf("    %.2f-%.2f kHz, %.1f-%.1f s, SNR %.1f dB%s\n", e.loHz / 1e3, e.hiHz / 1e3, e.startUtc - kT0, e.endUtc - kT0, e.meanSnrDb,
                e.wide.id ? ", a modem" : "");
    whole += e.wide.kind == WideSignal::Kind::Modem && e.wide.id && e.endUtc - e.startUtc > 36 && e.meanSnrDb > 2 && e.meanSnrDb < 12;
    for (const DecodeEvent& d : r.decodes) named += d.emissionId == e.id && d.decoder == "STANAG 4285" && d.first;
  }
  CHECK(whole == 2 && named == 2);
}

TEST(a_burst_over_a_modems_edge_is_decoded) {
  // A 3G ALE call beside a modem at the noise, more than a third of it over
  // the modem's edge and much stronger: an emission of its own, whole. (Cut
  // off at the edge, it was decoded off its middle: not at all.)
  namespace ale = navtex::ale;
  testing::IqScene sc(62500, 30);
  sc.addNoiseInBand(-50, 3000, 51);
  sc.addUsbAudio(stanag4285(30, 52), 12000, -2000 - 1800, 0, 0.003);
  ale::AleChannel ch;
  ch.sampleRate = 12000;
  auto call = ale::synthBw0(ale::leCall(12, 2, 5, 3), ch).samples;
  const float g = static_cast<float>(1.0 / std::sqrt(testing::meanPower(call)));
  for (float& v : call) v *= g;
  sc.addUsbAudio(call, 12000, -2000 + 1650 - 1800, 16, 0.03);
  const Followed r = follow(sc, 4.35e6);
  for (const Emission& e : r.emissions)
    std::printf("    %+.0f..%+.0f Hz, %.1f-%.1f s%s%s\n", e.loHz - 4.35e6, e.hiHz - 4.35e6, e.startUtc - kT0, e.endUtc - kT0, e.wide.id ? ", a modem" : "",
                e.mergedInto ? ", a part" : "");
  bool call3g = false, modem = false;
  for (const DecodeEvent& d : r.decodes) {
    std::printf("    %s %+.0f: %s\n", d.decoder.c_str(), d.freqHz - 4.35e6, d.text.c_str());
    call3g = call3g || (d.decoder == "ALE 3G" && d.text.find("LE_Call") != std::string::npos);
    modem = modem || d.decoder == "STANAG 4285";
  }
  CHECK(call3g && modem);
}

TEST(morse_on_top_of_a_modem_is_an_emission_of_its_own) {
  // A Morse station inside a STANAG 4285's band, 5 dB weaker than it (the
  // user's 6494.5 kHz): read without any help; with a lock on it; with a
  // marker for Morse there (whose 1.5 kHz either side reach the modem's
  // middle, and must not give the modem a Morse decoder); and with the
  // modem's band in a window nothing is to be decoded in.
  const double centre = 4.35e6, middle = -2000, tone = middle + 900, fs = 12000;
  morse::SynthConfig mc;
  mc.sampleRate = fs;
  mc.toneHz = 1500;
  mc.wpm = 20;
  mc.seed = 4;
  const std::string sent = "RCD81 RCD81 DE RMXV = 29181 99545 10199 42098 81709";
  auto cw = morse::synthesize(sent, mc).samples;
  float peak = 0;
  for (float v : cw) peak = std::max(peak, std::fabs(v));
  // (Its power while the key is down, against the modem's.)
  const double level = 0.003 * std::pow(10.0, -5.0 / 20) * std::sqrt(2.0) / peak;
  const double seconds = 64;
  testing::IqScene alone(62500, seconds), both(62500, seconds);
  for (testing::IqScene* sc : {&alone, &both}) {
    sc->addNoiseInBand(-70, 3000, 51);
    sc->addUsbAudio(stanag4285(seconds, 52), fs, middle - 1800, 0, 0.003);
  }
  CHECK(8.0 + static_cast<double>(cw.size()) / fs < seconds - 2);
  both.addUsbAudio(cw, fs, tone - 1500, 8.0, level);
  using Rules = std::vector<DecodeRule>;
  using Locks = std::vector<DecodeLock>;
  Pipeline::Config plain, lock, marker, window;
  lock.decoders.locks = std::make_shared<Locks>(Locks{{"l1", centre + tone, 0, "CW"}});
  marker.decoders.rules = std::make_shared<Rules>(Rules{{centre + tone - 1500, centre + tone + 1500, "CW", "m1", 0}});
  window.decoders.rules = std::make_shared<Rules>(Rules{{centre + middle - 1700, centre + middle + 1700, "none", "", 0}});
  const auto iq = both.renderFloat();
  for (const auto& [name, cfg] : {std::pair<const char*, const Pipeline::Config*>{"plain", &plain}, {"lock", &lock}, {"marker", &marker}, {"window", &window}}) {
    const Followed r = follow(iq, both.sampleRate(), centre, *cfg);
    std::string text;
    bool modem = false, stray = false;
    for (const DecodeEvent& d : r.decodes) {
      modem = modem || d.decoder == "STANAG 4285";
      if (d.decoder != "CW") continue;
      if (std::fabs(d.freqHz - centre - tone) < 15) text += d.text + " ";
      else stray = true;
    }
    int overlaid = 0;
    for (const Emission& e : r.emissions) overlaid += e.overlaid;
    std::printf("    %s: %s%s, %d on top: [%s]\n", name, modem ? "the modem" : "no modem", stray ? ", stray Morse" : "", overlaid, text.c_str());
    CHECK(text.find("RCD81") != std::string::npos && text.find("99545") != std::string::npos && text.find("81709") != std::string::npos);
    CHECK(!stray && overlaid == 1 && modem == (cfg != &window));
  }
  // The modem by itself: nothing on top of it.
  const Followed r = follow(alone, centre);
  for (const Emission& e : r.emissions) CHECK(!e.overlaid);
}

TEST(morse_fading_on_top_of_a_modem_is_read_on) {
  // A station at the modem's edge fades by 10 dB for 45 s, to where the
  // detector cannot tell its line from the modem any more, but its decoder
  // still reads it (a weather report on a user's recording, at 6451.97 kHz):
  // one emission, with the text sent in the fade, that ends where the station
  // does; also with a lock on it. (It was two, "RMXV = 291 J9181" between.)
  const double centre = 4.35e6, middle = -2000, tone = middle + 1500, fs = 12000, seconds = 120;
  morse::SynthConfig mc;
  mc.sampleRate = fs;
  mc.toneHz = 1500;
  mc.wpm = 20;
  mc.seed = 4;
  auto cw = morse::synthesize("RCD81 DE RMXV = 29181 99545 10199 = RCD81 DE RMXV = 29181 99545 10199 = RCD81 DE RMXV = 29181 99545 10199 =", mc).samples;
  float peak = 0;
  for (float v : cw) peak = std::max(peak, std::fabs(v));
  const double level = 0.003 * std::pow(10.0, -10.0 / 20) * std::sqrt(2.0) / peak, length = static_cast<double>(cw.size()) / fs;
  CHECK(length > 80 && length < seconds - 20);
  for (std::size_t i = 0; i < cw.size(); ++i) {
    const double t = static_cast<double>(i) / fs;
    cw[i] *= static_cast<float>(std::pow(10.0, -10.0 * std::clamp(std::min(t - 25.0, 70.0 - t) / 3.0, 0.0, 1.0) / 20));
  }
  testing::IqScene sc(62500, seconds);
  sc.addNoiseInBand(-70, 3000, 51);
  sc.addUsbAudio(stanag4285(seconds, 52), fs, middle - 1800, 0, 0.003);
  sc.addUsbAudio(cw, fs, tone - 1500, 8.0, level);
  const auto iq = sc.renderFloat();
  Pipeline::Config plain, lock;
  lock.decoders.locks = std::make_shared<std::vector<DecodeLock>>(std::vector<DecodeLock>{{"l1", centre + tone, 0, "CW"}});
  for (const auto& [name, cfg] : {std::pair<const char*, const Pipeline::Config*>{"plain", &plain}, {"lock", &lock}}) {
    const Followed r = follow(iq, sc.sampleRate(), centre, *cfg);
    int pieces = 0;
    double end = 0;
    for (const Emission& e : r.emissions)
      if (e.overlaid) ++pieces, end = std::max(end, e.endUtc - kT0);
    std::string text;
    for (const DecodeEvent& d : r.decodes)
      if (d.decoder == "CW") text += d.text + " ";
    std::size_t times = 0;
    for (std::size_t at = 0; (at = text.find("99545", at)) != std::string::npos; ++at) ++times;
    std::printf("    %s: %d on top, to %.1f s (sent to %.1f s), [%s]\n", name, pieces, end, 8.0 + length, text.c_str());
    CHECK(pieces == 1 && times == 3);
    CHECK(std::fabs(end - (8.0 + length)) < 4);
  }
}

TEST(a_steady_carrier_or_fsk_on_a_modem_is_no_morse) {
  const double centre = 4.35e6, middle = -2000, fs = 12000, seconds = 40;
  std::vector<float> line(static_cast<std::size_t>(seconds * fs)), pair = line, ladder = line;
  // (Four lines 320 Hz apart, keyed alike in a pattern of 5.9 s.)
  const char* pattern = "1110111010001110111011101000000111010111011100010111011100";
  std::mt19937 rng(3);
  double phase = 0;
  bool mark = true;
  for (std::size_t i = 0; i < line.size(); ++i) {
    line[i] = static_cast<float>(std::sqrt(2.0) * std::cos(2 * kPi * 1500 * static_cast<double>(i) / fs));
    if (i % 240 == 0) mark = rng() & 1;  // 50 Bd, 400 Hz
    phase += 2 * kPi * (mark ? 1300 : 1700) / fs;
    pair[i] = static_cast<float>(std::sqrt(2.0) * std::cos(phase));
    const double at = std::fmod(static_cast<double>(i) / fs, 5.8);
    if (pattern[static_cast<std::size_t>(at * 10) % 58] == '1')
      for (int k = 0; k < 4; ++k) ladder[i] += static_cast<float>(0.7 * std::cos(2 * kPi * (1020 + 320 * k) * static_cast<double>(i) / fs + k));
  }
  for (const auto* a : {&line, &pair, &ladder}) {
    testing::IqScene sc(62500, seconds);
    sc.addNoiseInBand(-70, 3000, 51);
    sc.addUsbAudio(stanag4285(seconds, 53), fs, middle - 1800, 0, 0.003);
    sc.addUsbAudio(*a, fs, middle + 500 - 1500, 5, 0.002);
    const Followed r = follow(sc, centre);
    int overlaid = 0;
    for (const Emission& e : r.emissions) overlaid += e.overlaid;
    for (const DecodeEvent& d : r.decodes) std::printf("    %s %+.0f: %s\n", d.decoder.c_str(), d.freqHz - centre, d.text.substr(0, 60).c_str());
    CHECK(overlaid == 0);
  }
}

TEST(a_modems_decoders_start_over_on_its_middle) {
  // A modem nothing names (its frame repeats, no known symbols), the lower
  // half of its band in a fade for its first 9 s, while the finder finds it:
  // its session is set some 700 Hz above its middle. Seen whole, it starts
  // over there.
  auto a = modem(3000, 2400, 256, 80, 36, 71);
  const auto low = filtered(a, lowPass(961, 3000.0 / kAudio));
  for (std::size_t i = 0; i < static_cast<std::size_t>(9 * kAudio); ++i) a[i] -= low[i];
  testing::IqScene sc(62500, 36);
  sc.addNoiseInBand(-46, 3000, 72);
  sc.addUsbAudio(a, kAudio, 4000 - 3000, 0, 0.01);
  const auto iq = sc.renderFloat();
  const double rate = sc.sampleRate(), centre = 4.52e6;
  Pipeline p;
  p.configure(rate, centre, kT0);
  double before = 0, after = 0;
  for (std::size_t i = 0; i < iq.size(); i += 4096) {
    const std::size_t n = std::min<std::size_t>(4096, iq.size() - i);
    p.process(iq.data() + i, n, kT0 + static_cast<double>(i) / rate);
    p.poll();
    const double t = static_cast<double>(i + n) / rate;
    for (const auto& s : p.usage().sessions)
      if (std::fabs(s.channelHz - centre - 4000) < 1500 && s.widthHz > 1000) (t < 8.5 ? before : after) = s.channelHz - centre - 4000;
  }
  p.flush();
  std::printf("    its session %+.0f Hz from its middle while half was seen, %+.0f Hz at the end\n", before, after);
  CHECK(before > 400 && std::fabs(after) < 130);
}

