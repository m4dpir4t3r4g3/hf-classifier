// Interference near the receiver: steady narrow lines that come back at
// the same frequencies, in combs (a line every `spacing` Hz from an
// offset). On the user's recordings of 2026-11 and 2026-12, from 1.6 to
// 14.6 MHz on every date: a 4 kHz source's harmonics (lines at k x
// 3999.994 Hz: its clock 1.5 ppm slow against the receiver's), and two
// combs of lines every 8 kHz, at 8000 k + 600 Hz and 8000 k + 5200 Hz,
// that drift by up to 10 Hz in an hour; measured as carriers, or as
// "PSK 35 Bd" or "2 tones" where they carry sidebands. The automatic
// recorder kept recording them as unknown signals.
//
// What counts as a line: an emission detected at most 150 Hz wide,
// measured over 8 s as on without a break and not keyed, and not decoded.
// Lines within kToleranceHz are one; its frequency follows a slow drift. A
// comb is kMinMembers lines or more on a line of offset + k x spacing
// (spacing 1 to 16 kHz, within kWindow spacings), within kToleranceHz of
// it, filling half the positions it spans or more; its spacing and offset
// are fitted to them by least squares, and again as lines join or drift.
//
// One receiver's span holds few of a comb's lines (8 of an 8 kHz comb in
// 62.5 kHz), which fix its spacing to half a hertz only: 8000 and 8001 Hz
// fit them alike, 1000 Hz apart at 3.5 MHz. Such a comb holds near its
// lines only (2 spacings), until the lines of two combs of about the same
// spacing, in bands far apart (50 spacings or more), all fit one comb whose
// spacing is within kMaxPpm of a whole number of hertz and agrees with each
// comb's own lines (within 3 standard errors: else two unrelated groups of
// lines 10 MHz apart can be bridged by chance), and only one such comb: one
// comb across HF then ("exact"), within kExactToleranceHz. A
// crystal's harmonics are that (the spacing a whole number of hertz on the
// source's clock, and the two clocks a few ppm apart); from members
// kFreeSpan spacings apart or more, the spacing is fitted, below that it is
// the whole number (a few ppm off, as 15 Hz at 10 MHz from 4 kHz harmonics
// whose clock is 1.5 ppm off).
//
// Lines and combs not seen for kExpirySeconds go (a new antenna, a
// neighbour's charger gone). The model is shared by all receivers and kept
// between runs (load, save).
#pragma once

#include <mutex>
#include <string>
#include <vector>

namespace hfc {

struct InterferenceComb {
  double spacingHz = 0, offsetHz = 0;  // lines at offsetHz + k x spacingHz, offsetHz in [0, spacingHz)
  bool exact = false;                  // across HF (bands far apart fit it)
  double loHz = 0, hiHz = 0;           // the members' range
  int members = 0;
  double firstUtc = 0, lastUtc = 0;
};

class InterferenceModel {
 public:
  static constexpr double kToleranceHz = 8;        // one line; a comb's line near its members
  static constexpr double kExactToleranceHz = 12;  // a line of a comb across HF
  static constexpr int kMinMembers = 4;
  static constexpr int kWindow = 32;               // a comb is looked for within so many spacings
  static constexpr double kMaxPpm = 10;            // a comb across HF: its spacing this near a whole number
  static constexpr long kFreeSpan = 500;           // members this many spacings apart fit the spacing
  static constexpr double kExpirySeconds = 7 * 86400.0;

  // A steady narrow line at `hz` (RF) at `utc`. True when the combs changed
  // (a new one, or one with a new member).
  bool observeLine(double hz, double utc);
  // Whether `hz` lies on a comb (and which).
  bool onComb(double hz, InterferenceComb* comb = nullptr) const;
  // A line measured within `withinHz` of `hz` before, on a comb: an
  // emission starting there is most likely it again.
  bool knownLine(double hz, double withinHz = kExactToleranceHz) const;
  // How often a line was seen at `hz` (within kToleranceHz).
  int timesSeen(double hz) const;
  std::vector<InterferenceComb> combs() const;
  std::size_t lines() const;
  // Lines and combs last seen before now - kExpirySeconds go.
  void expire(double nowUtc);
  // Kept as JSON between runs; load drops what expired (and a version 1
  // file, whose combs across HF had a whole number of hertz as spacing).
  bool load(const std::string& path, double nowUtc);
  bool save(const std::string& path) const;
  // "a line of a comb every 8000 Hz (+600 Hz), 9 of its lines seen since ..."
  static std::string describe(const InterferenceComb& c);

 private:
  struct Line {
    double hz = 0, firstUtc = 0, lastUtc = 0;
    int seen = 0;
  };
  bool onCombLocked(double hz, InterferenceComb* comb) const;
  bool findCombs(double utc);
  bool divideComb(double utc);
  bool mergeCombs();
  void refit(InterferenceComb& c);
  std::vector<double> membersOf(const InterferenceComb& c) const;
  mutable std::mutex m_;
  std::vector<Line> lines_;
  std::vector<InterferenceComb> combs_;
};

}  // namespace hfc
