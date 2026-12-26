// Research tool: how well the feature meter measures emissions as an HF
// path delivers them, against SNR. These are the error-versus-SNR curves of
// docs/IMPROVEMENT_PLAN.md (phase 2), for judging changes to the meter and,
// later, for weighing its measurements (phase 4).
//
//   hfc_measure_bench [--seeds N] [--seconds S] [--case TEXT] [--channel NAME]
//                     [--snr -3,0,3,...] [--threads N] [--markdown] [--verbose]
//
// Each case is a mode's signal (testing/signals.hpp) with what the meter
// should find. Each goes through each channel (testing/hf_channel.hpp:
// AWGN, F.1487's quiet, moderate and disturbed mid-latitude paths, flutter)
// at each SNR (signal power while on, to the noise power in 3 kHz), N times
// with other data, fading and noise; S seconds (default 8, what the decoder
// host measures). Printed per case and channel, per SNR, the share of the
// N measurements:
//   mod    whose modulation is the right one
//   rate   whose symbol rate is within 3 % (the catalogue's tolerance)
//   wrong  with a symbol rate that is not (worse than none; Morse's keying
//          rate is not judged)
//   frame  whose frame period is within 2 % (cases without a frame: none
//          found)
//   tones  whose tone spacing is within 6 % (FSK's shift, MFSK's and
//          multi-carrier's spacing)
//   listed with the catalogue mode among the five consistent ones
// --case and --channel pick those whose name contains the text. --markdown
// prints per mode a table of SNR by channel instead (modulation / rate /
// listed), as docs/MEASUREMENTS.md has it; --verbose every measurement.
// The seeds come from each case's place in the list: new cases go last.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "hf_channel.hpp"
#include "hfc/catalogue.hpp"
#include "hfc/features.hpp"
#include "signals.hpp"

using namespace hfc;
using namespace hfc::testing;

namespace {

constexpr double kRate = 12000;

struct Case {
  std::string name;
  std::string catalogue;  // the catalogue's name for it ("" none)
  double centre = 1500, bandwidth = 0;
  std::string modulation;
  double baud = 0, frameMs = 0, spacing = 0;
  std::function<std::vector<float>(double seconds, unsigned seed)> make;
  // Steady lines added after the channel (local interference, which does
  // not fade): {Hz from the centre, power relative to the signal's}.
  std::vector<std::pair<double, double>> lines = {};
  double givenBandwidth = 0;  // the band the meter is given, when not `bandwidth` (a detector's too narrow one)
};

std::vector<Case> cases() {
  std::vector<Case> c;
  auto modem = [](SerialModem m, double centre) {
    return [m, centre](double s, unsigned seed) { return serialModem(m, s, seed, kRate, centre); };
  };
  c.push_back({"STANAG 4285", "STANAG 4285", 1800, 2800, "PSK", 2400, 106.667, 0,
               modem({2400, 8, 0.2, 256, 80, 0, 0}, 1800)});
  c.push_back({"STANAG 4539", "STANAG 4539 / MIL-STD-188-110 App C", 1800, 2800, "PSK", 2400, 119.583, 0,
               modem({2400, 8, 0.2, 287, 31, 0, 0}, 1800)});
  c.push_back({"STANAG 4529", "STANAG 4529", 1800, 1500, "PSK", 1200, 213.333, 0,
               modem({1200, 8, 0.2, 256, 80, 0, 0}, 1800)});
  c.push_back({"HFDL (bursts)", "HFDL", 1440, 2400, "PSK", 1800, 25.0, 0,
               modem({1800, 8, 0.35, 45, 15, 1.8, 0.7}, 1440)});
  c.push_back({"ALE 3G (bursts)", "ALE 3G / 4G (WALE)", 1800, 2800, "PSK", 2400, 0, 0,
               modem({2400, 8, 0.2, 0, 0, 0.6, 0.4}, 1800)});
  c.push_back({"serial PSK 1200 Bd", "", 1800, 1500, "PSK", 1200, 0, 0, modem({1200, 2, 0.35, 0, 0, 0, 0}, 1800)});
  c.push_back({"PSK31", "PSK31", 1500, 60, "PSK", 31.25, 0, 0, [](double s, unsigned seed) { return bpsk(31.25, s, seed); }});
  c.push_back({"PSK125 (RRC)", "PSK125", 1500, 170, "PSK", 125, 0, 0, modem({125, 2, 0.35, 0, 0, 0, 0}, 1500)});
  c.push_back({"RTTY 45.45/170", "RTTY 45.45/170", 1500, 260, "FSK", 45.45, 0, 170,
               [](double s, unsigned seed) { return asyncRtty(45.45, 170, s, seed); }});
  c.push_back({"RTTY 50/450 (cross-faded)", "RTTY 50/450", 1500, 560, "FSK", 50, 0, 450,
               [](double s, unsigned seed) { return crossFadedRtty(50, 450, 0.004, s, seed); }});
  c.push_back({"RTTY 75/850", "RTTY (other rates and shifts)", 1500, 1000, "FSK", 75, 0, 850,
               [](double s, unsigned seed) { return asyncRtty(75, 850, s, seed); }});
  c.push_back({"SITOR-B 100/170", "NAVTEX / SITOR-B", 1500, 360, "FSK", 100, 0, 170,
               [](double s, unsigned seed) { return mfsk(2, 170, 100, s, seed); }});
  c.push_back({"T-600 50/200", "CIS-36-50 (T-600)", 1500, 330, "FSK", 50, 0, 200,
               [](double s, unsigned seed) { return mfsk(2, 200, 50, s, seed); }});
  c.push_back({"ALE 2G", "ALE 2G", 1625, 2050, "MFSK", 125, 392.0, 250,
               [](double s, unsigned seed) { return aleWords(s, seed); }});
  c.push_back({"MFSK16", "MFSK16", 1500, 260, "MFSK", 15.625, 0, 15.625,
               [](double s, unsigned seed) { return mfsk(16, 15.625, 15.625, s, seed); }});
  c.push_back({"Olivia 8/250", "", 1500, 260, "MFSK", 31.25, 0, 31.25,
               [](double s, unsigned seed) { return mfsk(8, 31.25, 31.25, s, seed); }});
  c.push_back({"CIS-12", "CIS-12", 1500, 2400, "multi-carrier", 120, 0, 200,
               [](double s, unsigned seed) { return multiCarrier(12, 200, 120, s, seed); }});
  c.push_back({"39-tone (110 App B)", "MIL-STD-188-110 App B (39-tone) / STANAG 4197", 1500, 2250, "multi-carrier", 44.44,
               0, 56.25, [](double s, unsigned seed) { return multiCarrier(39, 56.25, 44.44, s, seed); }});
  c.push_back({"Morse 20 WPM", "CW", 1500, 60, "OOK", 0, 0, 0, [](double s, unsigned seed) { return ook(s, seed); }});
  c.push_back({"carrier", "", 1500, 10, "carrier", 0, 0, 0, [](double s, unsigned) {
                 std::vector<float> a(static_cast<std::size_t>(s * kRate));
                 for (std::size_t i = 0; i < a.size(); ++i) a[i] = static_cast<float>(0.5 * std::sin(2 * 3.141592653589793 * 1500 * static_cast<double>(i) / kRate));
                 return a;
               }});
  // (Last, so that the cases before keep their seeds.)
  // As on the user's recordings: interference lines on top of a modem (a
  // comb 450 Hz apart beside HFDL; a carrier inside STANAG 4285), and a
  // detector's band too narrow for a weak modem.
  c.push_back({"HFDL + 3 lines", "HFDL", 1440, 2400, "PSK", 1800, 25.0, 0, modem({1800, 8, 0.35, 45, 15, 1.8, 0.7}, 1440),
               {{-1090, 0.13}, {-640, 0.10}, {-190, 0.08}}});
  c.push_back({"STANAG 4285 + carrier", "STANAG 4285", 1800, 2800, "PSK", 2400, 106.667, 0, modem({2400, 8, 0.2, 256, 80, 0, 0}, 1800),
               {{700, 0.3}}});
  // A contest exchange: Morse for 1.5 s, then 2.5 s of nothing.
  c.push_back({"Morse in bursts", "CW", 1500, 60, "OOK", 0, 0, 0, [](double s, unsigned seed) {
                 std::vector<float> a = ook(s, seed);
                 for (std::size_t i = 0; i < a.size(); ++i)
                   if (std::fmod(static_cast<double>(i) / kRate, 4.0) >= 1.5) a[i] = 0;
                 return a;
               }});
  // One tone of SITOR-B as its own emission (the detector split a weak
  // signal's tones): measured centred on the mark tone, 45 Hz wide.
  c.push_back({"SITOR-B, one tone given", "NAVTEX / SITOR-B", 1585, 360, "FSK", 100, 0, 170,
               [](double s, unsigned seed) { return mfsk(2, 170, 100, s, seed); }, {}, 45});
  // Two Morse stations 200 Hz apart taking turns every 2 s (a QSO): keyed,
  // not one FSK signal.
  c.push_back({"Morse QSO, turns", "CW", 1500, 60, "OOK", 0, 0, 0, [](double s, unsigned seed) {
                 std::vector<float> a = ook(s, seed), b = ook(s, seed + 99, kRate, 1700);
                 for (std::size_t i = 0; i < a.size(); ++i)
                   a[i] = std::fmod(static_cast<double>(i) / kRate, 4.0) < 2.0 ? a[i] : 0.8f * b[i];
                 return a;
               }});
  c.push_back({"HFDL, band given 1400", "HFDL", 1440, 2400, "PSK", 1800, 25.0, 0, modem({1800, 8, 0.35, 45, 15, 1.8, 0.7}, 1440), {},
               1400});
  return c;
}

struct Tally {
  int n = 0, mod = 0, rate = 0, wrong = 0, frame = 0, tones = 0, listed = 0;
};

bool within(double v, double want, double tol) { return want > 0 && std::fabs(v - want) <= tol * want; }

}  // namespace

int main(int argc, char** argv) {
  int seeds = 4, threads = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
  double seconds = 8;
  std::string onlyCase, onlyChannel;
  std::vector<double> snrs = {-3, 0, 3, 6, 10, 15, 20, 30};
  bool markdown = false, verbose = false;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
    if (a == "--seeds") seeds = std::max(1, std::atoi(next().c_str()));
    else if (a == "--seconds") seconds = std::max(1.5, std::atof(next().c_str()));
    else if (a == "--case") onlyCase = next();
    else if (a == "--channel") onlyChannel = next();
    else if (a == "--threads") threads = std::max(1, std::atoi(next().c_str()));
    else if (a == "--markdown") markdown = true;
    else if (a == "--verbose") verbose = true;
    else if (a == "--snr") {
      snrs.clear();
      std::string list = next();
      for (char* p = list.data(); *p;) {
        char* end = nullptr;
        snrs.push_back(std::strtod(p, &end));
        if (end == p) break;
        p = *end ? end + 1 : end;
      }
    } else {
      std::fprintf(stderr, "usage: hfc_measure_bench [--seeds N] [--seconds S] [--case TEXT] [--channel NAME] [--snr LIST] "
                           "[--threads N] [--markdown] [--verbose]\n");
      return 2;
    }
  }
  std::vector<Case> all;
  for (auto& c : cases())
    if (onlyCase.empty() || c.name.find(onlyCase) != std::string::npos) all.push_back(std::move(c));
  std::vector<HfChannel> channels;
  for (const HfChannel& ch : {HfChannel::awgn(), HfChannel::quiet(), HfChannel::moderate(), HfChannel::disturbed(), HfChannel::flutter()})
    if (onlyChannel.empty() || ch.name.find(onlyChannel) != std::string::npos) channels.push_back(ch);

  struct Job { std::size_t c, ch, snr; int seed; };
  std::vector<Job> jobs;
  for (std::size_t c = 0; c < all.size(); ++c)
    for (std::size_t ch = 0; ch < channels.size(); ++ch)
      for (std::size_t s = 0; s < snrs.size(); ++s)
        for (int k = 0; k < seeds; ++k) jobs.push_back({c, ch, s, k});
  std::vector<Tally> tally(all.size() * channels.size() * snrs.size());
  std::atomic<std::size_t> next{0};
  std::mutex lock;
  auto work = [&] {
    for (std::size_t j; (j = next++) < jobs.size();) {
      const Job& job = jobs[j];
      const Case& c = all[job.c];
      const HfChannel& ch = channels[job.ch];
      const auto seed = static_cast<unsigned>(1000 * job.c + 7919 * job.seed + 13);
      std::vector<float> clean = c.make(seconds, seed);
      const double power = powerWhileOn(clean);
      std::vector<float> a = throughChannel(clean, kRate, ch, seed + 1);
      for (const auto& [hz, share] : c.lines) {
        const double amp = std::sqrt(2 * share * power);
        for (std::size_t i = 0; i < a.size(); ++i)
          a[i] += static_cast<float>(amp * std::sin(2 * 3.141592653589793 * (c.centre + hz) * static_cast<double>(i) / kRate));
      }
      addNoiseIn3k(a, kRate, snrs[job.snr], seed + 2, power);
      FeatureMeter meter(kRate, c.centre, seconds);
      meter.add(a.data(), a.size());
      EmissionFeatures f = meter.measure(c.givenBandwidth > 0 ? c.givenBandwidth : c.bandwidth);
      bool listed = false;
      for (const auto& m : Catalogue::builtin().match(f, 5)) listed = listed || m.mode == c.catalogue;
      std::lock_guard<std::mutex> g(lock);
      Tally& t = tally[(job.c * channels.size() + job.ch) * snrs.size() + job.snr];
      ++t.n;
      t.mod += f.modulation == c.modulation;
      const bool rateOk = within(f.symbolRate, c.baud, 0.03);
      t.rate += rateOk;
      t.wrong += c.baud > 0 && f.symbolRate > 0 && !rateOk;  // (Morse's keying rate is not judged)
      t.frame += c.frameMs > 0 ? within(f.frameMs, c.frameMs, 0.02) : f.frameMs == 0;
      t.tones += within(f.toneSpacingHz, c.spacing, 0.06);
      t.listed += listed;
      if (verbose)
        std::printf("%-26s %-9s %5.1f dB #%d: %-14s rate %8.2f (%4.1f dB) tones %2d spacing %6.1f frame %6.2f (%.2f) "
                    "cv %.2f short %.2f off %.2f share %.2f%s\n",
                    c.name.c_str(), ch.name.c_str(), snrs[job.snr], job.seed, f.modulation.c_str(), f.symbolRate,
                    f.symbolRateDb, f.tones, f.toneSpacingHz, f.frameMs, f.frameStrength, f.envelopeCv, f.envelopeCvShort,
                    f.offFraction, f.toneShare, listed ? " listed" : "");
    }
  };
  std::vector<std::thread> pool;
  for (int i = 0; i < threads; ++i) pool.emplace_back(work);
  for (auto& t : pool) t.join();

  auto pct = [](int k, int n) { return n ? 100 * k / n : 0; };
  for (std::size_t c = 0; c < all.size(); ++c) {
    const Case& cs = all[c];
    std::string what = cs.modulation;
    char b[64];
    if (cs.baud > 0) std::snprintf(b, sizeof b, ", %g Bd", cs.baud), what += b;
    if (cs.spacing > 0) std::snprintf(b, sizeof b, ", spacing %g Hz", cs.spacing), what += b;
    if (cs.frameMs > 0) std::snprintf(b, sizeof b, ", frame %.2f ms", cs.frameMs), what += b;
    if (markdown) {
      // One table per mode: SNR by channel, each cell "modulation / rate /
      // listed" right (rate "-" for modes without one; a wrong rate's share
      // after it in brackets when any), and the frame right per channel.
      std::printf("\n**%s** (%s; band %.0f Hz). Right, %%: modulation / rate / listed.\n\n| SNR dB |", cs.name.c_str(),
                  what.c_str(), cs.bandwidth);
      for (const auto& ch : channels) std::printf(" %s |", ch.name.c_str());
      std::printf("\n|---:|");
      for (std::size_t ch = 0; ch < channels.size(); ++ch) std::printf("---|");
      std::printf("\n");
      for (std::size_t s = 0; s < snrs.size(); ++s) {
        std::printf("| %.0f |", snrs[s]);
        for (std::size_t ch = 0; ch < channels.size(); ++ch) {
          const Tally& t = tally[(c * channels.size() + ch) * snrs.size() + s];
          char rate[32];
          if (cs.baud > 0 && t.wrong) std::snprintf(rate, sizeof rate, "%d (%d)", pct(t.rate, t.n), pct(t.wrong, t.n));
          else if (cs.baud > 0) std::snprintf(rate, sizeof rate, "%d", pct(t.rate, t.n));
          else std::snprintf(rate, sizeof rate, "-");
          std::printf(" %d / %s / %d |", pct(t.mod, t.n), rate, pct(t.listed, t.n));
        }
        std::printf("\n");
      }
      if (cs.frameMs > 0) {
        std::printf("\nFrame right, %%, over the SNRs:");
        for (std::size_t ch = 0; ch < channels.size(); ++ch) {
          int k = 0, n = 0;
          for (std::size_t s = 0; s < snrs.size(); ++s) {
            const Tally& t = tally[(c * channels.size() + ch) * snrs.size() + s];
            k += t.frame, n += t.n;
          }
          std::printf(" %s %d%s", channels[ch].name.c_str(), pct(k, n), ch + 1 < channels.size() ? "," : ".\n");
        }
      }
      continue;
    }
    std::printf("\n%s (%s; band %.0f Hz)\n  %-10s %6s %5s %5s %5s %5s %5s %6s\n", cs.name.c_str(), what.c_str(), cs.bandwidth,
                "channel", "SNR", "mod", "rate", "wrong", "frame", "tones", "listed");
    for (std::size_t ch = 0; ch < channels.size(); ++ch)
      for (std::size_t s = 0; s < snrs.size(); ++s) {
        const Tally& t = tally[(c * channels.size() + ch) * snrs.size() + s];
        std::printf("  %-10s %6.0f %5d %5d %5d %5d %5d %6d\n", s == 0 ? channels[ch].name.c_str() : "", snrs[s], pct(t.mod, t.n),
                    pct(t.rate, t.n), pct(t.wrong, t.n), pct(t.frame, t.n), pct(t.tones, t.n), pct(t.listed, t.n));
      }
  }
  return 0;
}
