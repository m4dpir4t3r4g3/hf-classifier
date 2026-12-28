// STANAG 4285's mode found by decoding (stanag4285.hpp): synthetic
// transmissions in several modes through noise and fading; and what must not
// be given a mode.
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <vector>

#include "hf_channel.hpp"
#include "hfc/stanag4285.hpp"
#include "signals.hpp"
#include "test_framework.hpp"

using namespace hfc;
using namespace hfc::testing;

namespace {

constexpr double kRate = 12000, kCentre = 1800;

// `frames` frames (106.7 ms each) of `symbols`, 2400 Bd, at kCentre +
// `offsetHz`, through `channel`, at `snrDb` in 3 kHz. Symbols that are 0 are
// random 8-PSK.
std::vector<float> transmission(std::vector<std::complex<double>> symbols, double offsetHz, const HfChannel& channel,
                                double snrDb, unsigned seed) {
  SerialModem m;
  m.baud = 2400;
  m.order = 8;
  m.rolloff = 0.35;
  m.pattern = std::move(symbols);
  auto a = serialModem(m, static_cast<double>(m.pattern.size()) / 2400, seed, kRate, kCentre + offsetHz);
  if (channel.spreadHz > 0) a = throughChannel(a, kRate, channel, seed + 1);
  addNoiseIn3k(a, kRate, snrDb, seed + 2);
  return a;
}

Stanag4285Mode demodulate(const std::vector<float>& a) {
  Stanag4285Demodulator d(kRate, kCentre);
  for (std::size_t i = 0; i < a.size(); i += 600) d.process(a.data() + i, std::min<std::size_t>(600, a.size() - i));
  return d.decide();
}

}  // namespace

TEST(stanag4285_finds_its_mode_by_decoding) {
  struct Case {
    const char* what;
    int bits;
    bool longIl;
    int rep;
    double snr, offset;
    HfChannel ch;
    const char* rate;
    const char* interleave;
  } cases[] = {
      {"600 bps long, AWGN +3 dB, +25 Hz", 1, true, 1, 3, 25, HfChannel::awgn(), "600 bps", "long interleave"},
      {"1200 bps short, moderate fading +12 dB, -10 Hz", 2, false, 1, 12, -10, HfChannel::moderate(), "1200 bps", "short interleave"},
      {"2400 bps long, AWGN +15 dB", 3, true, 1, 15, 0, HfChannel::awgn(), "2400 bps", "long interleave"},
      {"150 bps short, AWGN 0 dB, +10 Hz", 1, false, 4, 0, 10, HfChannel::awgn(), "150 bps", "short interleave"},
  };
  unsigned seed = 3;
  for (const auto& c : cases) {
    const auto m = demodulate(transmission(stanag4285Symbols(c.bits, c.longIl, c.rep, 140, seed += 10), c.offset, c.ch, c.snr, seed));
    std::printf("    %s: %d frames, coherence %.2f: %s (agreement %.3f, lead %.3f, next %.3f, median %.3f)\n", c.what, m.frames, m.coherence,
                m.describe().c_str(), m.agreement, m.lead, m.next, m.median);
    CHECK(m.found() && m.rate == c.rate && m.interleave == c.interleave);
  }
}

// 2400 bps with the long interleaver is the mode nearest to being missed (the
// next one's code words agree almost as well): over ten draws of its data and
// noise it may at times be left unnamed, and never be given another's name.
TEST(stanag4285_nearest_mode_over_many_draws) {
  int found = 0, wrong = 0;
  for (unsigned seed = 1000; seed < 11000; seed += 1000) {
    const auto m = demodulate(transmission(stanag4285Symbols(3, true, 1, 140, seed), 0, HfChannel::awgn(), 15, seed));
    const bool right = m.rate == "2400 bps" && m.interleave == "long interleave";
    found += m.found() && right;
    wrong += m.found() && !right;
  }
  std::printf("    named %d of 10, wrongly %d\n", found, wrong);
  CHECK(found >= 5 && wrong == 0);
}

TEST(stanag4285_gives_no_mode_to_what_is_not_coded) {
  // STANAG 4285's frames with random 8-PSK data (as 3600 bps sends it,
  // uncoded): the constellation, no coded mode. And 2400 Bd 8-PSK with no
  // frames at all.
  std::vector<std::complex<double>> frame = stanag4285Symbols(1, true, 1, 1, 1);
  std::vector<std::complex<double>> uncoded;
  for (int f = 0; f < 140; ++f)
    for (int i = 0; i < 256; ++i)
      uncoded.push_back(i < 80 || (i - 80) % 48 >= 32 ? frame[static_cast<std::size_t>(i)] : std::complex<double>(0, 0));
  const auto m = demodulate(transmission(uncoded, 0, HfChannel::awgn(), 15, 91));
  std::printf("    uncoded 8-PSK data in frames: %s (agreement %.3f, lead %.3f, next %.3f, median %.3f)\n", m.describe().c_str(), m.agreement, m.lead,
              m.next, m.median);
  CHECK(!m.found() && m.bitsPerSymbol == 3);
  // So short that only the short interleaver's modes are tried: 8-PSK's,
  // whose erasures fit random input to 89 %, must not lead the others (it
  // named 2400 bps on five of the user's transmissions before each mode was
  // judged against its own chance).
  const std::vector<std::complex<double>> shorter(uncoded.begin(), uncoded.begin() + 60 * 256);
  const auto s = demodulate(transmission(shorter, 0, HfChannel::awgn(), 15, 93));
  std::printf("    uncoded, 60 frames: %s (agreement %.3f, lead %.3f, next %.3f, median %.3f)\n", s.describe().c_str(), s.agreement,
              s.lead, s.next, s.median);
  CHECK(!s.found());
  const auto r = demodulate(transmission(std::vector<std::complex<double>>(140 * 256, 0.0), 0, HfChannel::awgn(), 15, 92));
  std::printf("    random 8-PSK, no frames: %s (agreement %.3f, lead %.3f, next %.3f, median %.3f)\n", r.describe().c_str(), r.agreement, r.lead,
              r.next, r.median);
  CHECK(!r.found());
}
