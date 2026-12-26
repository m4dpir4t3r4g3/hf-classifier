// Synthetic emissions as audio (an USB receiver's output, the emission
// centred at `centre` Hz), for the feature meter's tests and its bench
// (tools/hfc_measure_bench.cpp). Random data from `seed`; amplitude about
// 0.5. With hf_channel.hpp they make a signal as an HF path delivers it.
#pragma once

#include <complex>
#include <vector>

namespace hfc::testing {

// Continuous-phase FSK: `tones` frequencies `spacing` apart, random symbols.
std::vector<float> mfsk(int tones, double spacing, double baud, double seconds, unsigned seed, double rate = 12000,
                        double centre = 1500);
// BPSK whose amplitude goes through zero at each reversal (as PSK31).
std::vector<float> bpsk(double baud, double seconds, unsigned seed, double rate = 12000, double centre = 1500);
// Morse-like on-off keying at 20 WPM (60 ms dots), random elements.
std::vector<float> ook(double seconds, unsigned seed, double rate = 12000, double centre = 1500);
// `carriers` carriers `spacing` apart, each with random QPSK phase changes at `baud`.
std::vector<float> multiCarrier(int carriers, double spacing, double baud, double seconds, unsigned seed,
                                double rate = 12000, double centre = 1500);
// Asynchronous RTTY: start bit, 5 data bits, 1.5 stop bits, random pauses.
std::vector<float> asyncRtty(double baud, double shift, double seconds, unsigned seed, double rate = 12000,
                             double centre = 1500);
// Single-carrier BPSK with rectangular pulses.
std::vector<float> serialPsk(double baud, double seconds, unsigned seed, double rate = 12000, double centre = 1500);
// 8PSK with rectangular pulses, every frame of `frame` symbols starting with
// the same `known` symbols.
std::vector<float> framedPsk(double baud, int frame, int known, double seconds, unsigned seed, double rate = 12000,
                             double centre = 1500);
// RTTY with the two tones cross-faded over `fade` seconds at each transition.
std::vector<float> crossFadedRtty(double baud, double shift, double fade, double seconds, unsigned seed,
                                  double rate = 12000, double centre = 1500);

// A serial modem as sent: PSK of `order` points (2: BPSK, 4, 8) at `baud`,
// root-raised-cosine pulses of roll-off `rolloff`. Optionally:
// - a frame of `frame` symbols with the same `known` symbols in each (a
//   preamble or probe);
// - bursts: on for `burstSeconds`, off for `gapSeconds`, each burst
//   starting a new frame.
struct SerialModem {
  double baud = 2400;
  int order = 8;
  double rolloff = 0.35;
  int frame = 0, known = 0;
  double burstSeconds = 0, gapSeconds = 0;
  // A modem's own known symbols over its period (0 where data): sent
  // instead of `frame` and `known` (STANAG 4285's synchronisation,
  // MIL-STD-188-110A's probes: hfc::knownSymbolPatterns()).
  std::vector<std::complex<double>> pattern;
};
std::vector<float> serialModem(const SerialModem& m, double seconds, unsigned seed, double rate = 12000,
                               double centre = 1500);

// 2G ALE's signal: 8-FSK at 125 Bd, tones 250 Hz apart (750-2500 Hz about
// 1625 Hz), in words of 49 symbols (392 ms), each word sent `repeats` times
// in a row (a scanning call repeats its address).
std::vector<float> aleWords(double seconds, unsigned seed, int repeats = 4, double rate = 12000, double centre = 1625);

// The mean power of the audio while it is on (samples above 1e-6), for SNRs
// of signals sent in bursts.
double powerWhileOn(const std::vector<float>& audio);

}  // namespace hfc::testing
