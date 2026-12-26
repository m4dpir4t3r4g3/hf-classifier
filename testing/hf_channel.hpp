// An HF channel for tests and benches: the Watterson model (ITU-R F.1487,
// the model behind CCIR Rec. 520's "good", "moderate" and "poor"
// conditions), and white noise for a given SNR.
//
// The signal arrives over one or two paths of equal mean power, the second
// delayed. Each path's gain is a complex Gaussian process (Rayleigh fading)
// whose spectrum is Gaussian; its "frequency spread" is twice the standard
// deviation of that spectrum, as F.1487 defines it. Both paths may be
// shifted in frequency (a Doppler shift, or a receiver off tune).
//
// The signal is real audio as a USB receiver gives it: it is made analytic
// (its negative frequencies removed), passed through the paths, and its real
// part returned.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace hfc::testing {

struct HfChannel {
  std::string name = "AWGN";
  double delayMs = 0;   // the second path's delay; 0: one path
  double spreadHz = 0;  // each path's frequency spread; 0: no fading
  double shiftHz = 0;   // frequency shift of the whole signal

  static HfChannel awgn() { return {}; }
  // F.1487's mid-latitude conditions (CCIR 520's good, moderate, poor).
  static HfChannel quiet() { return {"quiet", 0.5, 0.1, 0}; }
  static HfChannel moderate() { return {"moderate", 1.0, 0.5, 0}; }
  static HfChannel disturbed() { return {"disturbed", 2.0, 1.0, 0}; }
  // Flutter fading (F.1487: 0.5 ms, 10 Hz), as on auroral and equatorial paths.
  static HfChannel flutter() { return {"flutter", 0.5, 10.0, 0}; }
};

// `audio` at `rate` through the channel; `seed` draws the fading.
std::vector<float> throughChannel(const std::vector<float>& audio, double rate, const HfChannel& channel, uint32_t seed);

// Adds white Gaussian noise: the ratio of `signalPower` (mean square of the
// audio; < 0: measured on `audio`) to the noise power in 3 kHz is `snrDb`.
void addNoiseIn3k(std::vector<float>& audio, double rate, double snrDb, uint32_t seed, double signalPower = -1);

}  // namespace hfc::testing
