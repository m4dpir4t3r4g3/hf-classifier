// Interference near the receiver (interference.hpp): combs of steady lines
// found, kept between runs and forgotten; and in the pipeline, a comb's
// lines labelled while a signal beside them is decoded.
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include "hfc/interference.hpp"
#include "test_framework.hpp"

using namespace hfc;

TEST(interference_finds_a_comb_across_hf) {
  // As on the user's recordings: lines at 8000 k + 600 Hz, measured a few
  // hertz off, among other lines. One receiver's span: a comb near its
  // lines only (their spacing is known to half a hertz).
  InterferenceModel m;
  std::mt19937 rng(3);
  std::uniform_real_distribution<double> jitter(-3, 3);
  bool changed = false;
  for (int k = 1555; k <= 1561; ++k) changed = m.observeLine(8000.0 * k + 600 + jitter(rng), 1000.0 + k) || changed;
  for (double f : {12441234.0, 12452871.0, 12466002.0}) m.observeLine(f, 2000);
  CHECK(changed);
  auto combs = m.combs();
  CHECK(combs.size() == 1);
  if (combs.empty()) return;
  std::printf("    12.5 MHz: every %.3f Hz, exact %d, %d lines: %s\n", combs[0].spacingHz, combs[0].exact, combs[0].members,
              InterferenceModel::describe(combs[0]).c_str());
  CHECK(!combs[0].exact && std::fabs(combs[0].spacingHz - 8000) < 1.5 && combs[0].members == 7);
  CHECK(m.onComb(8000.0 * 1562 + 600 + 4) && !m.onComb(8000.0 * 1562 + 600 + 40) && !m.onComb(12441234));
  CHECK(!m.onComb(3520600));  // not known on 80 m yet
  CHECK(m.timesSeen(12452871) == 1);
  // The same comb's lines on 49 m, another day: one comb across HF.
  for (int k = 786; k <= 791; ++k) m.observeLine(8000.0 * k + 600 + jitter(rng), 90000);
  combs = m.combs();
  CHECK(combs.size() == 1);
  if (combs.empty()) return;
  std::printf("    with 6.3 MHz: every %.3f Hz, offset %.1f, exact %d, %d lines: %s\n", combs[0].spacingHz, combs[0].offsetHz,
              combs[0].exact, combs[0].members, InterferenceModel::describe(combs[0]).c_str());
  // (Members 775 spacings apart: the spacing fitted, to a few millihertz.)
  CHECK(combs[0].exact && std::fabs(combs[0].spacingHz - 8000) < 0.01 && combs[0].members == 13);
  // Now on 80 m too; not between its lines.
  CHECK(m.onComb(3520600 + 5) && !m.onComb(3520600 + 40));
  // A line measured before, on it: an emission starting there is it again.
  CHECK(m.knownLine(8000.0 * 1558 + 600 + 5) && !m.knownLine(3520600 + 5) && !m.knownLine(12452871));
}

TEST(interference_fits_harmonics_off_the_receivers_clock) {
  // As on the user's recordings: a 4 kHz source's harmonics on a clock
  // 1.52 ppm slow against the receiver's, k x 3999.9939 Hz: 15 Hz below
  // k x 4000 Hz at 10 MHz. Seen band by band; one comb across HF, with
  // its spacing fitted.
  InterferenceModel m;
  std::mt19937 rng(5);
  std::uniform_real_distribution<double> jitter(-3, 3);
  const double s = 3999.9939;
  double utc = 1000;
  for (int k0 : {450, 875, 3121, 1750}) {
    for (int k = k0; k < k0 + 8; ++k) m.observeLine(s * k + jitter(rng), utc += 10);
    std::printf("    after %.1f MHz: %zu combs\n", s * k0 / 1e6, m.combs().size());
  }
  const auto combs = m.combs();
  CHECK(combs.size() == 1);
  if (combs.empty()) return;
  std::printf("    every %.4f Hz, offset %.1f, exact %d, %d lines: %s\n", combs[0].spacingHz, combs[0].offsetHz, combs[0].exact,
              combs[0].members, InterferenceModel::describe(combs[0]).c_str());
  CHECK(combs[0].exact && std::fabs(combs[0].spacingHz - s) < 0.002 && combs[0].members == 32);
  CHECK(InterferenceModel::describe(combs[0]).find("every 3999.994 Hz (its harmonics)") != std::string::npos);
  // At 14.5 MHz, where nothing was seen: its line, not the whole kilohertz.
  CHECK(m.onComb(s * 3625 + 3) && !m.onComb(4000.0 * 3625));
}

TEST(interference_ignores_a_far_line_on_the_progression) {
  // Over days, lines everywhere: one far away that falls on a band's
  // progression by chance must not keep that band's comb from being found
  // (it would leave hundreds of places between unfilled).
  InterferenceModel m;
  m.observeLine(7000000 + 8000.0 * 300 + 2, 10);
  for (int k = 0; k < 5; ++k) m.observeLine(7000000 + 8000.0 * k, 20);
  const auto combs = m.combs();
  CHECK(combs.size() == 1 && !combs.empty() && combs[0].members == 5 && !combs[0].exact);
  CHECK(m.onComb(7000000 + 8000.0 * 5) && !m.onComb(7000000 + 8000.0 * 300 + 2));
}

// Broadcasters' carriers, 5 kHz apart, are no comb (3985, 3990, 3995 and a
// carrier on 4010 kHz on a user's receiver).
TEST(interference_leaves_broadcast_carriers) {
  InterferenceModel m;
  for (const double khz : {3985.0, 3990.0, 3995.0, 4010.0, 5900.0, 5905.0, 5910.0, 5915.0}) m.observeLine(khz * 1000 + 232, 1000);
  CHECK(m.combs().empty() && !m.onComb(3990232));
  // Elsewhere they are.
  for (const double khz : {4085.0, 4090.0, 4095.0, 4100.0, 4105.0}) m.observeLine(khz * 1000 + 232, 1000);
  CHECK(m.combs().size() == 1 && m.onComb(4095232));
}

TEST(interference_follows_a_drift) {
  // The 8 kHz combs of the user's recordings drifted by 10 Hz in an hour:
  // seen again and again, the lines and the comb follow.
  InterferenceModel m;
  for (int k = 1555; k <= 1560; ++k) m.observeLine(8000.0 * k + 580, 100);
  for (int r = 1; r <= 10; ++r)
    for (int k = 1555; k <= 1560; ++k) m.observeLine(8000.0 * k + 580 + 2.0 * r, 100 + 60.0 * r);
  const auto combs = m.combs();
  CHECK(combs.size() == 1 && m.lines() == 6);
  // (Its lines a few hertz behind the last sightings.)
  CHECK(m.onComb(8000.0 * 1561 + 600) && !m.onComb(8000.0 * 1561 + 580 - 6));
}

TEST(interference_keeps_an_inexact_comb_near_its_lines) {
  // A spacing that is no whole number of hertz holds only near the lines
  // seen; and two combs interleaved are two.
  InterferenceModel m;
  for (int k = 0; k < 5; ++k) m.observeLine(7000000 + 4937.3 * k, 10);
  for (int k = 0; k < 5; ++k) m.observeLine(7001500 + 8000.0 * k, 10);
  const auto combs = m.combs();
  CHECK(combs.size() == 2);
  for (const auto& c : combs) std::printf("    comb every %.2f Hz, offset %.1f, exact %d, %d lines\n", c.spacingHz, c.offsetHz, c.exact, c.members);
  CHECK(m.onComb(7000000 + 4937.3 * 6));       // 2 spacings beyond: still
  CHECK(!m.onComb(7000000 + 4937.3 * 400));    // far: not
  CHECK(!m.onComb(7001500 + 8000.0 * 7 + 30));
  // Three lines are no comb.
  InterferenceModel three;
  for (int k = 0; k < 3; ++k) three.observeLine(5000000 + 8000.0 * k, 10);
  CHECK(three.combs().empty());
}

TEST(interference_takes_in_the_lines_between) {
  // Every other line of a comb measured first (the order is chance): a comb
  // of twice the spacing, until the lines between are measured too.
  InterferenceModel m;
  for (int k : {0, 2, 4, 6}) m.observeLine(14056600 + 8000.0 * k, 10);
  auto combs = m.combs();
  CHECK(combs.size() == 1 && std::fabs(combs[0].spacingHz - 16000) < 3);
  CHECK(!m.observeLine(14064600, 11) && !m.onComb(14064600));  // one line there may be a station's
  CHECK(m.observeLine(14080600, 12));
  combs = m.combs();
  CHECK(combs.size() == 1 && std::fabs(combs[0].spacingHz - 8000) < 2 && combs[0].members == 6);
  for (int k = 0; k <= 6; ++k) CHECK(m.onComb(14056600 + 8000.0 * k));
  CHECK(!m.onComb(14060600));
  // Lines that fit no part of the spacing change nothing.
  InterferenceModel n;
  for (int k = 0; k < 4; ++k) n.observeLine(14056600 + 16000.0 * k, 10);
  for (double f : {14063000.0, 14066100.0, 14083300.0}) CHECK(!n.observeLine(f, 11));
  CHECK(n.combs().size() == 1 && std::fabs(n.combs()[0].spacingHz - 16000) < 1);
}

TEST(interference_is_kept_and_forgotten) {
  InterferenceModel m;
  for (int k = 0; k < 6; ++k) m.observeLine(8000.0 * (440 + k) + 600, 1000);
  const std::string path = (std::filesystem::temp_directory_path() / "hfc_test_interference.json").string();
  CHECK(m.save(path));
  InterferenceModel back;
  CHECK(back.load(path, 1000 + 3600));
  CHECK(back.combs().size() == 1 && back.lines() == 6 && back.onComb(8000.0 * 446 + 602));
  // Unseen for longer than the expiry: gone.
  InterferenceModel late;
  CHECK(late.load(path, 1000 + InterferenceModel::kExpirySeconds + 60));
  CHECK(late.combs().empty() && late.lines() == 0);
  // A version 1 file (a test build's, combs with a whole number of hertz as
  // spacing): learnt again.
  std::ofstream(path, std::ios::binary | std::ios::trunc)
      << "{\"version\":1,\"lines\":[{\"hz\":3520600,\"first\":1000,\"last\":1000,\"seen\":1}],\"combs\":[]}";
  InterferenceModel first;
  CHECK(!first.load(path, 2000) && first.lines() == 0);
  std::filesystem::remove(path);
}
