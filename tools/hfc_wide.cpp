// Research tool: the wide signals (radars, DRM, wideband modems) and the
// serial modems of known frames (core/src/wide_signal.cpp) of SigMF
// recordings, as the program finds them.
//
//   hfc_wide FILE.sigmf-meta... [--measured] [--from S] [--seconds S]
//
// One line per signal: from when to when it was on the air (seconds from the
// recording's start), its band, its label and what it is. --measured also
// prints what was measured on every band before it was decided.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "hfc/channelizer.hpp"
#include "hfc/sigmf.hpp"
#include "hfc/wide_signal.hpp"

using namespace hfc;

namespace {

struct Seen {
  WideSignal s;
  double first = 0, last = 0;
};

const char* name(WideSignal::Kind k) { return k == WideSignal::Kind::Modem ? "modem" : WideSignal{0, k}.label(); }

int run(const std::string& path, bool measured, double from, double seconds) {
  SigmfReader reader;
  std::string error;
  if (!reader.open(path, &error)) {
    std::fprintf(stderr, "%s: %s\n", path.c_str(), error.c_str());
    return 1;
  }
  const double rate = reader.sampleRate();
  Channelizer ch(rate);
  WideSignalFinder finder(rate, ch.fftSize());
  std::map<uint64_t, Seen> seen;
  double start = -1;
  std::size_t slash = path.find_last_of("/\\");
  std::printf("## %s  %.0f S/s\n", path.substr(slash == std::string::npos ? 0 : slash + 1).c_str(), rate);
  if (measured)
    finder.setMeasuredCallback([&](const WideSignalFinder::Measured& m) {
      if (m.lagMs > 0)
        std::printf("  m %6.1f %10.1f-%9.1f lag %8.3f rho %.2f mult %.2f | fold %7.3f W %5.1f slope %6.2f gain %5.2f tog %5.2f split %5.2f agree %4.2f "
                    "contrast %7.1f share %.2f snr %7.1f %c %s\n",
                    m.utc - start, m.loHz / 1e3, m.hiHz / 1e3, m.lagMs, m.strength, m.multiples, m.foldMs, m.widthKhz, m.slope, std::min(m.gain, 99.0),
                    m.together, m.split, m.agree, m.contrast, m.share, m.snr, m.drmMode ? m.drmMode : '-',
                    m.accepted ? name(m.kind) : "");
      else
        std::printf("  f %6.1f %10.1f-%9.1f level %4.1f spread %4.1f steady %.2f cell %.2f edge %4.1f uneven %.1f\n", m.utc - start,
                    m.loHz / 1e3, m.hiHz / 1e3, m.levelDb, m.spreadDb, m.steadyDb, m.cellDb, m.edgeDb, m.unevenDb);
    });
  double cpu = 0;
  double blockUtc = 0;
  ch.setBlockCallback([&](const cfloat* x, std::size_t, uint64_t block, uint64_t centreSample) {
    const double utc = start + static_cast<double>(centreSample) / rate;
    blockUtc = utc;
    const auto t0 = std::chrono::steady_clock::now();
    const bool looked = finder.addBlock(x, block, utc);
    cpu += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (!looked) return;
    for (const WideSignal& s : finder.signals()) {
      auto [it, isNew] = seen.try_emplace(s.id);
      if (isNew) it->second.first = s.sinceUtc;
      it->second.s = s;
      it->second.last = utc;
    }
  });
  std::vector<int16_t> iq(2 * 32768);
  double done = 0;
  const uint64_t skip = static_cast<uint64_t>(from * rate);
  uint64_t at = 0;
  for (;;) {
    SigmfReader::Capture cap;
    double utc = 0;
    const std::size_t got = reader.read(iq.data(), 32768, cap, utc);
    if (!got) break;
    if (start < 0) {
      start = utc;
      finder.setCentre(cap.centerHz);
    }
    at += got;
    if (at <= skip) continue;
    ch.process(iq.data(), got);
    done += static_cast<double>(got) / rate;
    if (seconds > 0 && done >= seconds) break;
  }
  for (const auto& [id, s] : seen) {
    std::string text = s.s.text(s.s.hiHz - s.s.loHz);
    if (s.s.kind == WideSignal::Kind::Modem) {
      char b[40];
      std::snprintf(b, sizeof b, "frame %.2f ms", s.s.periodMs);
      text = b;
    }
    std::printf("%7.1f-%6.1f s %10.1f-%9.1f kHz (%5.1f)  %-13s %s\n", s.first - start + from, s.last - start + from, s.s.loHz / 1e3, s.s.hiHz / 1e3,
                (s.s.hiHz - s.s.loHz) / 1e3, name(s.s.kind)[0] ? name(s.s.kind) : "-", text.c_str());
  }
  std::printf("   %.1f s, %.2f %% of one core\n", done, done > 0 ? 100.0 * cpu / done : 0.0);
  std::fflush(stdout);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string> files;
  bool measured = false;
  double from = 0, seconds = 0;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--measured") measured = true;
    else if (a == "--from" && i + 1 < argc) from = std::atof(argv[++i]);
    else if (a == "--seconds" && i + 1 < argc) seconds = std::atof(argv[++i]);
    else files.push_back(a);
  }
  if (files.empty()) {
    std::fprintf(stderr, "usage: hfc_wide FILE.sigmf-meta... [--measured] [--from S] [--seconds S]\n");
    return 2;
  }
  int rc = 0;
  for (const std::string& f : files) rc |= run(f, measured, from, seconds);
  return rc;
}
