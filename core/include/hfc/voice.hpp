// Voice: an emission recognised as speech (SSB), from the emission's own
// audio, and its sideband. Nothing is decoded here; a transcript, when
// wanted, is made from the same audio elsewhere.
//
// Per 32 ms frame of the emission's band (31.25 Hz bins):
//   - voiced: the band's autocorrelation has a peak above 0.45 at a lag of
//     80 to 300 Hz (a voice's pitch) in a frame that is not quiet;
//   - pause: the frame's energy is 10 dB under the window's 90th percentile;
//   - the strongest bin, and the frame's spectrum normalised to sum 1.
// Per window of 6 s:
//   voiced   fraction of voiced frames
//   pauses   fraction of pauses
//   steady   the fraction of frames the most frequent strongest bin holds
//            (FSK, MFSK, pilot tones: high; voice: under 0.1)
//   flux     median change of the normalised spectrum between frames (sum
//            of absolute differences): about 1.0 on noise, 0.87 to 0.98 on
//            data modems, whose spectrum keeps its shape, 1.03 to 1.17 on
//            voice, whose spectrum moves with every sound (at most 1.26 in a
//            window), 1.55 and more on MFSK, whose tones hop (near 2 when
//            each frame holds another tone)
// and a window is voice when steady < 0.3, 1.01 <= flux <= 1.40 and
// voiced >= 0.15 or pauses >= 0.10 (noise has neither, and FSK, which looks
// voiced at a 170 Hz shift, is steady). On the user's recordings (2026-11, 7 voice
// emissions heard as such, about 45 data modems): 45 of 49 voice windows,
// 0 of 347 data windows. The thresholds were chosen on those recordings.
//
// The emission is named voice after two voice windows (12 s at the soonest).
//
// The sideband: SSB has one sharp edge, where the suppressed carrier is
// (the lowest voice frequencies, about 300 Hz, are filtered off right at
// it), and a soft one at the top of the voice band. The steepest 100 Hz drop
// at each edge of the voice windows' averaged spectrum (7.8 Hz bins): the
// sharp edge 6 dB
// steeper than the other at the upper end is LSB, at the lower end USB;
// otherwise the sideband is not clear.
#pragma once

#include <cstddef>
#include <memory>
#include <string>

namespace hfc {

struct VoiceMeasures {
  double voiced = 0, pauses = 0, steady = 0, flux = 0;
  double lowerEdgeDb = 0, upperEdgeDb = 0;  // steepest drop per 100 Hz at each edge
  bool voice = false;
};

class VoiceDetector {
 public:
  // Real audio at `rate`; the emission occupies centreHz +- widthHz / 2.
  VoiceDetector(double rate, double centreHz, double widthHz);
  ~VoiceDetector();
  void process(const float* audio, std::size_t n);
  // True once kVoiceWindows windows were voice (not necessarily in a row).
  bool voice() const;
  // "USB", "LSB", or "" when the sideband is not clear (valid once voice()).
  std::string sideband() const;
  // The window that decided (or the last one measured).
  const VoiceMeasures& measures() const;
  int windows() const;  // windows measured so far

  static constexpr double kWindowSeconds = 6.0;
  static constexpr int kVoiceWindows = 2;  // voice windows before it is named

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace hfc
