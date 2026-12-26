// The feature meter on synthetic audio (testing/signals.hpp): the emission
// centred at 1500 Hz in 12 kHz audio, with white noise, as the decoder host
// gives it.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

#include "hf_channel.hpp"
#include "hfc/features.hpp"
#include "signals.hpp"
#include "test_framework.hpp"

using namespace hfc;
using namespace hfc::testing;

namespace {

constexpr double kRate = 12000, kCentre = 1500, kPi2 = 6.283185307179586;

void addNoise(std::vector<float>& a, double snrDbIn3k, unsigned seed) {
  double p = 0;
  for (float v : a) p += v * v;
  p /= static_cast<double>(a.size());
  // Noise power in 3 kHz = p / snr; white over kRate / 2.
  const double sigma = std::sqrt(p / std::pow(10, snrDbIn3k / 10) * (kRate / 2) / 3000);
  std::mt19937 rng(seed);
  std::normal_distribution<double> n(0, sigma);
  for (float& v : a) v += static_cast<float>(n(rng));
}

// The noise seed: 7, or HFC_NOISE_SEED (to check that no result hangs on
// one noise sequence; the standard libraries' normal distributions differ).
unsigned noiseSeed() {
  const char* e = std::getenv("HFC_NOISE_SEED");
  return e && *e ? static_cast<unsigned>(std::atoi(e)) : 7u;
}

EmissionFeatures measure(std::vector<float> a, double bw, double snr = 20) {
  addNoise(a, snr, noiseSeed());
  FeatureMeter m(kRate, kCentre);
  m.add(a.data(), a.size());
  EmissionFeatures f = m.measure(bw);
  if (std::getenv("HFC_FEATURES")) {
    std::printf("    bw %.0f: %s | tones %d spacing %.1f rate %.2f (%.1f dB) cv %.2f off %.2f frame %.2f (%.3f) [", bw,
                f.summary().c_str(), f.tones, f.toneSpacingHz, f.symbolRate, f.symbolRateDb, f.envelopeCv, f.offFraction,
                f.frameMs, f.frameStrength);
    for (double t : f.toneHz) std::printf(" %.0f", t);
    std::printf(" ]\n");
  }
  return f;
}

bool near(double v, double want, double tol) { return std::fabs(v - want) <= tol; }

}  // namespace

TEST(features_of_2fsk) {
  // RTTY 45.45 Bd / 170 Hz, RTTY 75 Bd / 850 Hz, SITOR-B 100 Bd / 170 Hz.
  struct Case { double shift, baud, bw; } cases[] = {{170, 45.45, 260}, {850, 75, 1000}, {170, 100, 360}, {450, 50, 560}};
  for (const auto& c : cases) {
    const EmissionFeatures f = measure(mfsk(2, c.shift, c.baud, 8, 1), c.bw);
    CHECK(f.valid && f.modulation == "FSK" && f.tones == 2);
    CHECK(near(f.toneSpacingHz, c.shift, std::max(10.0, 0.05 * c.shift)));
    CHECK(near(f.symbolRate, c.baud, 0.5));
  }
}

TEST(features_of_mfsk) {
  // 8 tones 250 Hz apart at 125 Bd (2G ALE's tones and rate).
  const EmissionFeatures f = measure(mfsk(8, 250, 125, 8, 2), 2000);
  CHECK(f.modulation == "MFSK" && f.tones == 8);
  CHECK(near(f.toneSpacingHz, 250, 6) && near(f.symbolRate, 125, 1));
}

TEST(features_of_bpsk_ook_carrier_and_multicarrier) {
  const EmissionFeatures p = measure(bpsk(31.25, 8, 3), 60);
  CHECK(p.modulation == "PSK" && near(p.symbolRate, 31.25, 0.5));
  const EmissionFeatures o = measure(ook(8, 4), 60);
  CHECK(o.modulation == "OOK");
  std::vector<float> c(static_cast<std::size_t>(8 * kRate));
  for (std::size_t i = 0; i < c.size(); ++i) c[i] = static_cast<float>(0.5 * std::sin(kPi2 * kCentre * static_cast<double>(i) / kRate));
  const EmissionFeatures k = measure(c, 10);
  CHECK(k.modulation == "carrier" && k.tones == 1);
  // 16 carriers 112.5 Hz apart, 75 Bd (a parallel-tone HF modem's layout).
  const EmissionFeatures m = measure(multiCarrier(16, 112.5, 75, 8, 5), 1850);
  CHECK(m.modulation == "multi-carrier" && near(m.toneSpacingHz, 112.5, 6));
}

TEST(features_of_noise_are_nothing) {
  std::vector<float> a(static_cast<std::size_t>(8 * kRate), 0.0f);
  addNoise(a, 0, 9);  // p = 0: unit-less, sigma 0; add noise directly
  std::mt19937 rng(11);
  std::normal_distribution<double> n(0, 0.1);
  for (float& v : a) v = static_cast<float>(n(rng));
  FeatureMeter m(kRate, kCentre);
  m.add(a.data(), a.size());
  const EmissionFeatures f = m.measure(500);
  if (std::getenv("HFC_FEATURES")) std::printf("    noise: %s tones %d rate %.1f cv %.2f\n", f.summary().c_str(), f.tones, f.symbolRate, f.envelopeCv);
  CHECK(f.valid && f.modulation.empty() && f.symbolRate == 0 && f.tones == 0);
}

TEST(features_of_async_rtty_serial_psk_overlapping_carriers_and_mfsk16) {
  // RTTY 45.45 Bd / 170 Hz and 75 Bd / 850 Hz, characters starting off the
  // bit clock after pauses.
  EmissionFeatures r = measure(asyncRtty(45.45, 170, 8, 21), 260);
  CHECK(r.modulation == "FSK" && near(r.symbolRate, 45.45, 0.6));
  r = measure(asyncRtty(75, 850, 8, 22), 1000);
  CHECK(r.modulation == "FSK" && near(r.symbolRate, 75, 1.0));
  // A 2400 Bd serial modem: single-carrier PSK, its rate explaining its band.
  const EmissionFeatures p = measure(serialPsk(2400, 8, 23), 2600);
  CHECK(p.modulation == "PSK" && near(p.symbolRate, 2400, 30));
  // 12 DQPSK subcarriers 200 Hz apart at 120 Bd (CIS-12's layout): their
  // humps overlap.
  const EmissionFeatures c = measure(multiCarrier(12, 200, 120, 8, 24), 2400);
  CHECK(c.modulation == "multi-carrier" && near(c.toneSpacingHz, 200, 12) && c.tones >= 11 && c.tones <= 13);
  // MFSK16: 16 tones 15.625 Hz apart at 15.625 Bd.
  const EmissionFeatures m = measure(mfsk(16, 15.625, 15.625, 8, 25), 260);
  CHECK(m.modulation == "MFSK" && near(m.toneSpacingHz, 15.625, 1.0) && m.tones >= 12);
}

TEST(features_find_a_serial_modems_frame) {
  // STANAG 4285's frame: 2400 Bd, 256 symbols, the same 80-symbol preamble
  // in each, 106.67 ms. About 0.31 of the signal repeats.
  EmissionFeatures f = measure(framedPsk(2400, 256, 80, 8, 31), 2600);
  CHECK(near(f.frameMs, 106.667, 0.3) && f.frameStrength > 0.2 && f.frameStrength < 0.4);
  CHECK(f.summary().find("frame 106.7 ms") != std::string::npos);
  CHECK(f.json().find("\"frame_ms\":106.6") != std::string::npos);
  // ... a few dB above the noise in 3 kHz.
  f = measure(framedPsk(2400, 256, 80, 8, 32), 2600, 3);
  CHECK(near(f.frameMs, 106.667, 0.3) && f.frameStrength > 0.1);
  // STANAG 4529's: 1200 Bd, the same structure, 213.33 ms (not 106.67).
  f = measure(framedPsk(1200, 256, 80, 8, 33), 1400);
  CHECK(near(f.frameMs, 213.333, 0.6));
  // STANAG 4539's: 31 known symbols in 287, 119.58 ms, about 0.11 repeating.
  f = measure(framedPsk(2400, 287, 31, 8, 34), 2600);
  CHECK(near(f.frameMs, 119.583, 0.3));
  // CIS BPSK 1200's 426.67 ms period, here as 64 known symbols in 512.
  f = measure(framedPsk(1200, 512, 64, 8, 35), 1400);
  CHECK(near(f.frameMs, 426.667, 1.0));
  // No frame: random 8PSK, and signals that correlate at many lags (a
  // carrier, FSK and MFSK tones, a modem's symbols, keying).
  CHECK(measure(framedPsk(2400, 256, 0, 8, 36), 2600).frameMs == 0);
  CHECK(measure(serialPsk(1200, 8, 37), 1400).frameMs == 0);
  CHECK(measure(bpsk(31.25, 8, 38), 60).frameMs == 0);
  CHECK(measure(mfsk(2, 170, 45.45, 8, 39), 260).frameMs == 0);
  CHECK(measure(mfsk(2, 850, 75, 8, 40), 1000).frameMs == 0);
  CHECK(measure(mfsk(8, 250, 125, 8, 41), 2000).frameMs == 0);
  CHECK(measure(mfsk(16, 15.625, 15.625, 8, 42), 260).frameMs == 0);
  CHECK(measure(multiCarrier(12, 200, 120, 8, 43), 2400).frameMs == 0);
  CHECK(measure(ook(8, 44), 60).frameMs == 0);
  std::vector<float> c(static_cast<std::size_t>(8 * kRate));
  for (std::size_t i = 0; i < c.size(); ++i) c[i] = static_cast<float>(0.5 * std::sin(kPi2 * kCentre * static_cast<double>(i) / kRate));
  CHECK(measure(c, 10).frameMs == 0);
  // Too short to look for the repeat at twice the period: none.
  CHECK(measure(framedPsk(2400, 256, 80, 1.6, 45), 2600).frameMs == 0);
}

TEST(features_of_fsk_as_it_is_really_sent) {
  // Cross-faded tones: the envelope dips at every transition, which used to
  // end the stretch of signal the clock is taken from (no rate at all on
  // the wiki's RTTY samples).
  EmissionFeatures f = measure(crossFadedRtty(45.45, 170, 0.004, 8, 51), 260);
  CHECK(f.modulation == "FSK" && near(f.toneSpacingHz, 170, 10) && near(f.symbolRate, 45.45, 1.0));
  f = measure(crossFadedRtty(50, 450, 0.004, 8, 52), 560);
  CHECK(f.modulation == "FSK" && near(f.toneSpacingHz, 450, 25) && near(f.symbolRate, 50, 1.0));
  f = measure(crossFadedRtty(75, 850, 0.003, 8, 53), 1000);
  CHECK(f.modulation == "FSK" && near(f.symbolRate, 75, 1.5));
  // A fading envelope (standard deviation about 0.3 of the mean while on):
  // still FSK, by the time it spends on its two tones.
  std::vector<float> a = mfsk(2, 400, 200, 8, 54);
  for (std::size_t i = 0; i < a.size(); ++i) a[i] *= static_cast<float>(1.0 + 0.42 * std::sin(kPi2 * 2.3 * static_cast<double>(i) / kRate));
  f = measure(a, 700);
  CHECK(f.modulation == "FSK" && near(f.toneSpacingHz, 400, 25) && near(f.symbolRate, 200, 4));
  // Fast keying on a slow false line: 200 Bd is not averaged into a third
  // level between its tones.
  f = measure(mfsk(2, 400, 200, 8, 55), 700);
  CHECK(f.modulation == "FSK" && f.tones == 2 && near(f.symbolRate, 200, 4));
}

namespace {

// `a` (centred at `centre`) through an HF channel, with steady lines added
// after it ({Hz from the centre, power relative to the signal's}), white
// noise for `snr` dB in 3 kHz (the signal's power while on), measured with
// the band `bw`.
EmissionFeatures measureVia(const std::vector<float>& a, double centre, double bw, const HfChannel& ch, double snr,
                            unsigned seed, const std::vector<std::pair<double, double>>& lines = {}) {
  const double power = powerWhileOn(a);
  std::vector<float> r = throughChannel(a, kRate, ch, seed);
  for (const auto& [hz, share] : lines) {
    const double amp = std::sqrt(2 * share * power);
    for (std::size_t i = 0; i < r.size(); ++i)
      r[i] += static_cast<float>(amp * std::sin(kPi2 * (centre + hz) * static_cast<double>(i) / kRate));
  }
  addNoiseIn3k(r, kRate, snr, seed + 1, power);
  FeatureMeter m(kRate, centre);
  m.add(r.data(), r.size());
  EmissionFeatures f = m.measure(bw);
  if (std::getenv("HFC_FEATURES"))
    std::printf("    %s | tones %d spacing %.1f rate %.2f frame %.2f band %.0f/%.0f%s notches %d partner %.0f cv %.2f off %.2f\n",
                f.summary().c_str(), f.tones, f.toneSpacingHz, f.symbolRate, f.frameMs, f.band99Hz, f.band26Hz,
                f.bandEstimated ? " (estimated)" : "", f.notches, f.partnerHz, f.envelopeCv, f.offFraction);
  return f;
}

}  // namespace

TEST(features_through_fading_and_in_bursts) {
  // Measured on F.1487's moderate path (two paths 1 ms apart, each fading
  // with a 0.5 Hz spread), where the envelope of every signal varies.
  // 2G ALE: one of eight tones at a time (not a multi-carrier modem).
  EmissionFeatures f = measureVia(aleWords(8, 61), 1625, 2050, HfChannel::moderate(), 15, 62);
  CHECK(f.modulation == "MFSK" && f.tones == 8 && near(f.toneSpacingHz, 250, 10) && near(f.symbolRate, 125, 2));
  // PSK31: its reversals dip to nothing in a fade (not keying).
  f = measureVia(bpsk(31.25, 8, 63), kCentre, 60, HfChannel::moderate(), 15, 64);
  CHECK(f.modulation == "PSK" && near(f.symbolRate, 31.25, 0.5));
  // A carrier: steady within 200 ms, fading over seconds.
  std::vector<float> c(static_cast<std::size_t>(8 * kRate));
  for (std::size_t i = 0; i < c.size(); ++i) c[i] = static_cast<float>(0.5 * std::sin(kPi2 * kCentre * static_cast<double>(i) / kRate));
  f = measureVia(c, kCentre, 10, HfChannel::moderate(), 15, 65);
  CHECK(f.modulation == "carrier");
  // Serial modems in bursts: off between them, not keyed. 3G ALE's 2400 Bd
  // bursts; HFDL's 1800 Bd ones, with 15 known symbols in every 45 (25 ms).
  f = measureVia(serialModem({2400, 8, 0.2, 0, 0, 0.6, 0.4}, 8, 66, kRate, 1800), 1800, 2800, HfChannel::awgn(), 20, 67);
  CHECK(f.modulation == "PSK" && near(f.symbolRate, 2400, 20));
  f = measureVia(serialModem({1800, 8, 0.35, 45, 15, 1.8, 0.7}, 8, 68, kRate, 1440), 1440, 2400, HfChannel::quiet(), 15, 69);
  CHECK(f.modulation == "PSK" && near(f.symbolRate, 1800, 15) && near(f.frameMs, 25.0, 0.3));
  // Morse in short bursts between pauses (a contest exchange) is keyed;
  // two stations 200 Hz apart taking turns are not one FSK signal.
  std::vector<float> m = ook(8, 70);
  for (std::size_t i = 0; i < m.size(); ++i)
    if (std::fmod(static_cast<double>(i) / kRate, 4.0) >= 1.5) m[i] = 0;
  CHECK(measureVia(m, kCentre, 60, HfChannel::awgn(), 10, 71).modulation == "OOK");
  std::vector<float> a = ook(8, 72), b = ook(8, 73, kRate, kCentre + 200);
  for (std::size_t i = 0; i < a.size(); ++i) a[i] = std::fmod(static_cast<double>(i) / kRate, 4.0) < 2.0 ? a[i] : 0.8f * b[i];
  f = measureVia(a, kCentre, 60, HfChannel::awgn(), 10, 74);
  CHECK(f.modulation == "OOK" && f.partnerHz == 0);
  // Two stations 50 Hz apart sending at once inside one emission (a
  // contest pile-up): two keyed tones, Morse (not none).
  std::vector<float> q = ook(8, 75), r = ook(8, 76, kRate, kCentre + 50);
  for (std::size_t i = 0; i < q.size(); ++i) q[i] += 0.8f * r[i];
  f = measureVia(q, kCentre + 25, 140, HfChannel::awgn(), 15, 77);
  CHECK(f.modulation == "OOK");
}

TEST(features_measure_the_occupied_band) {
  // STANAG 4285 (2400 Bd, roll-off 0.2: 2880 Hz) 40 dB above the noise:
  // the 99 % band, and the -26 dB band, wider.
  const SerialModem s4285{2400, 8, 0.2, 256, 80, 0, 0};
  EmissionFeatures f = measureVia(serialModem(s4285, 8, 81, kRate, 1800), 1800, 2800, HfChannel::awgn(), 40, 82);
  CHECK(near(f.band99Hz, 2700, 250) && f.band26Hz > f.band99Hz && !f.bandEstimated);
  // 10 dB: an estimate.
  f = measureVia(serialModem(s4285, 8, 83, kRate, 1800), 1800, 2800, HfChannel::awgn(), 10, 84);
  CHECK(f.bandEstimated && f.band26Hz == 0 && f.band99Hz > 1500);
  // The detector's band too narrow (1400 Hz for HFDL's 2.4 kHz): measured
  // over the occupied band, so that its 1800 Bd shows.
  f = measureVia(serialModem({1800, 8, 0.35, 45, 15, 0, 0}, 8, 85, kRate, 1440), 1440, 1400, HfChannel::awgn(), 15, 86);
  CHECK(f.analysedHz > 1600 && f.modulation == "PSK" && near(f.symbolRate, 1800, 15));
  // A strong carrier inside the modem: taken out, the rate and the frame
  // are measured.
  f = measureVia(serialModem(s4285, 8, 87, kRate, 1800), 1800, 2800, HfChannel::awgn(), 15, 88, {{700, 0.3}});
  CHECK(f.notches == 1 && f.modulation == "PSK" && near(f.symbolRate, 2400, 20) && near(f.frameMs, 106.667, 0.3));
  // Interference lines 450 Hz apart holding most of the band (a modem
  // beneath them faded): no symbol rate read off their beats.
  f = measureVia(serialModem({1800, 8, 0.35, 45, 15, 1.8, 0.7}, 8, 89, kRate, 1440), 1440, 2400, HfChannel::awgn(), 15, 90,
                 {{-1090, 2.0}, {-640, 1.5}, {-190, 1.2}});
  CHECK(!near(f.symbolRate, 450, 10) && !near(f.symbolRate, 900, 10));
}

TEST(features_find_the_other_tone_of_fsk) {
  // SITOR-B (170 Hz, 100 Bd) whose tones the detector gave apart: centred
  // on one tone, 45 Hz wide. The other is found keyed the other way, and
  // the pair measured.
  EmissionFeatures f = measureVia(mfsk(2, 170, 100, 8, 91), kCentre + 85, 45, HfChannel::awgn(), 15, 92);
  CHECK(f.modulation == "FSK" && near(f.toneSpacingHz, 170, 10) && near(f.symbolRate, 100, 2) && near(f.partnerHz, -170, 10));
  f = measureVia(mfsk(2, 170, 100, 8, 93), kCentre - 85, 45, HfChannel::moderate(), 10, 94);
  CHECK(f.modulation == "FSK" && near(f.toneSpacingHz, 170, 10) && near(f.partnerHz, 170, 10));
  // A lone keyed tone has no other: still OOK.
  f = measureVia(ook(8, 95), kCentre, 60, HfChannel::awgn(), 15, 96);
  CHECK(f.modulation == "OOK" && f.partnerHz == 0);
}

// ARQ: bursts at a fixed period (SITOR-A: 210 ms of FSK every 450 ms;
// PACTOR I: 0.96 s every 1.25 s), each station's acknowledgement in
// between (shorter, weaker); not continuous FSK nor Morse.
TEST(features_find_an_arq_rhythm) {
  auto bursts = [](double baud, double shift, double on, double period, double ack, unsigned seed) {
    auto a = mfsk(2, shift, baud, 8, seed);
    for (std::size_t i = 0; i < a.size(); ++i) {
      const double t = std::fmod(static_cast<double>(i) / kRate + 0.13, period);
      const bool mine = t < on;
      const bool reply = ack > 0 && t >= on + 0.04 && t < on + 0.04 + ack;
      a[i] *= mine ? 1.0f : reply ? 0.4f : 0.0f;
    }
    return a;
  };
  struct Case {
    const char* what;
    std::vector<float> a;
    double bw, burst, on;
  } cases[] = {{"SITOR-A", bursts(100, 170, 0.21, 0.45, 0.07, 81), 300, 450, 210},
               {"PACTOR I", bursts(200, 200, 0.96, 1.25, 0.12, 82), 450, 1250, 960},
               {"continuous FSK", mfsk(2, 170, 100, 8, 83), 300, 0, 0},
               {"Morse", ook(8, 84), 150, 0, 0}};
  for (auto& c : cases) {
    const EmissionFeatures f = measure(c.a, c.bw, 15);
    std::printf("    %s: %s (bursts %.0f / %.0f ms)\n", c.what, f.summary().c_str(), f.burstOnMs, f.burstMs);
    if (c.burst > 0) {
      CHECK(std::fabs(f.burstMs - c.burst) <= 0.02 * c.burst);
      CHECK(std::fabs(f.burstOnMs - c.on) <= 40);
    } else {
      CHECK(f.burstMs == 0);
    }
  }
}
