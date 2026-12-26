// Research tool: the voices (core/src/voice_finder.cpp) of SigMF recordings:
// each one's dial, sideband, carrier and band, as the program finds them.
//
//   hfc_voice FILE.sigmf-meta... [--from S] [--seconds S] [--every S [--report]]
//
// One line per station: from when to when it was heard (seconds from the
// recording's start). --every prints what is on the air that often
// (--report: and every dial looked at).
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "hfc/channelizer.hpp"
#include "hfc/detector.hpp"
#include "hfc/sigmf.hpp"
#include "hfc/voice_finder.hpp"
#include "hfc/wide_signal.hpp"

using namespace hfc;

namespace {

void print(const VoiceStation& v, double from, double to) {
  std::printf("%7.1f-%6.1f s  %-3s %s  dial %11.3f kHz  band %10.2f-%9.2f  pitch %3.0f Hz  carrier %5.1f dB  %4d hits"
              "  (spread %.2f steady %.2f lone %.2f tilt %+.2f)\n",
              from, to, v.mode(), v.designator(),
              v.dialHz / 1e3, v.loHz / 1e3, v.hiHz / 1e3, v.pitchHz, v.carrierDb, v.hits, v.spread, v.steady, v.lone, v.tilt);
}

int run(const std::string& path, double from, double seconds, double every, bool report) {
  SigmfReader reader;
  std::string error;
  if (!reader.open(path, &error)) {
    std::fprintf(stderr, "%s: %s\n", path.c_str(), error.c_str());
    return 1;
  }
  const double rate = reader.sampleRate();
  Channelizer ch(rate);
  const double hop = static_cast<double>(ch.hop()) / rate;
  Detector detector(rate, ch.fftSize(), hop);
  WideSignalFinder wide(rate, ch.fftSize());
  VoiceFinder finder(rate, ch.fftSize(), hop);
  std::vector<float> floorDb;
  detector.setFrameCallback([&](const std::vector<float>&, const std::vector<float>& f, double) { floorDb = f; });
  ch.setBlockCallback([&](const cfloat* x, std::size_t, uint64_t block, uint64_t centreSample) {
    if (!wide.addBlock(x, block, static_cast<double>(centreSample) / rate)) return;
    detector.setWideSignals(wide.signals());
    std::vector<std::pair<double, double>> taken;
    for (const WideSignal& s : wide.signals()) taken.emplace_back(s.loHz, s.hiHz);
    finder.setTaken(std::move(taken));
  });
  std::map<uint64_t, VoiceStation> seen;
  double cpu = 0, told = 0;
  ch.setSpectrumCallback([&](const float* p, std::size_t n, uint64_t centreSample) {
    const double utc = static_cast<double>(centreSample) / rate;
    detector.addSpectrum(p, n, utc);
    if (floorDb.empty()) return;
    const auto t0 = std::chrono::steady_clock::now();
    const bool looked = finder.addSpectrum(p, floorDb, utc);
    cpu += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (!looked) return;
    for (const VoiceStation& v : finder.stations()) {
      auto [it, isNew] = seen.try_emplace(v.id, v);
      const double since = it->second.sinceUtc;
      it->second = v;
      it->second.sinceUtc = isNew ? v.sinceUtc : since;
    }
    if (every > 0 && utc - told >= every) {
      told = utc;
      std::printf("-- %.0f s\n", utc + from);
      for (const VoiceStation& v : finder.stations()) print(v, v.sinceUtc + from, v.lastUtc + from);
      if (report) std::printf("%s", finder.report().c_str());
    }
  });
  const std::size_t slash = path.find_last_of("/\\");
  std::printf("## %s  %.0f S/s\n", path.substr(slash == std::string::npos ? 0 : slash + 1).c_str(), rate);
  std::vector<int16_t> iq(2 * 32768);
  double done = 0;
  uint64_t at = 0;
  const uint64_t skip = static_cast<uint64_t>(from * rate);
  bool tuned = false;
  for (;;) {
    SigmfReader::Capture cap;
    double utc = 0;
    const std::size_t got = reader.read(iq.data(), 32768, cap, utc);
    if (!got) break;
    if (!tuned) {
      tuned = true;
      detector.setCentre(cap.centerHz, 0);
      wide.setCentre(cap.centerHz);
      finder.setCentre(cap.centerHz);
    }
    at += got;
    if (at <= skip) continue;
    ch.process(iq.data(), got);
    done += static_cast<double>(got) / rate;
    if (seconds > 0 && done >= seconds) break;
  }
  std::vector<VoiceStation> all;
  for (const auto& [id, v] : seen) all.push_back(v);
  std::sort(all.begin(), all.end(), [](const VoiceStation& x, const VoiceStation& y) { return x.dialHz < y.dialHz; });
  for (const VoiceStation& v : all) print(v, std::max(0.0, v.sinceUtc) + from, v.lastUtc + from);
  std::printf("   %.1f s, %.2f %% of one core\n", done, done > 0 ? 100.0 * cpu / done : 0.0);
  std::fflush(stdout);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string> files;
  double from = 0, seconds = 0, every = 0;
  bool report = false;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--from" && i + 1 < argc) from = std::atof(argv[++i]);
    else if (a == "--seconds" && i + 1 < argc) seconds = std::atof(argv[++i]);
    else if (a == "--every" && i + 1 < argc) every = std::atof(argv[++i]);
    else if (a == "--report") report = true;
    else files.push_back(a);
  }
  if (files.empty()) {
    std::fprintf(stderr, "usage: hfc_voice FILE.sigmf-meta... [--from S] [--seconds S] [--every S [--report]]\n");
    return 2;
  }
  int rc = 0;
  for (const std::string& f : files) rc |= run(f, from, seconds, every, report);
  return rc;
}
