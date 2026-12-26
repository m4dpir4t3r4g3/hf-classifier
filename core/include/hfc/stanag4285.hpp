// STANAG 4285's data mode, found by decoding what it sends (the traffic is
// not shown: most of it is encrypted, and decoding is only the means here).
//
// The waveform, as the GPL-3.0 STANAG 4285 decoder of hcab14/signal-analysis
// implements it (read in its fork luwangg/signal-analysis; the original is no
// longer published) and as the user's recordings bear out: 256-symbol frames
// at 2400 Bd, 80 synchronisation symbols (two-phase, from a 5-cell shift
// register), then four blocks of 32 data symbols with 16 known (probe)
// symbols after each of the first three; data and probes rotated by a
// 176-symbol 8-PSK scrambler that starts again every frame (the probes are
// its own symbols); data symbols Gray-coded, 1, 2 or 3 bits each (BPSK, QPSK,
// 8-PSK); a rate 1/2 convolutional code of constraint length 7 (generators
// 133 and 171 octal), punctured to 2/3 for 8-PSK (one bit in four left out);
// a convolutional interleaver of 32 rows, row i delayed by i x an increment
// (12 per coded bit of a symbol for the long interleaver, 1 for the short:
// the reference has only the long one; the short is borne out by two of the
// user's transmissions at 600 bps), read out in the order (9 x i) mod 32;
// at 300, 150 and 75 bps each pair of coded bits sent 2, 4 or 8 times (as
// assumed, checked only on synthetic transmissions, as is 2400 bps).
//
// How the mode is found: the frames are found by the synchronisation
// sequence (differential symbols, folded at the frame), demodulated one by
// one (a gain and a phase ramp fitted to the frame's 128 known symbols: no
// equaliser), the data descrambled; then each mode's chain is run backwards
// (soft bits, deinterleaver, repetition, Viterbi) and the decoded bits are
// encoded again: in the mode that was sent, the code words agree with what
// was received clearly more often than by chance, and than in any other
// mode. Chance is each mode's own: the same soft bits decoded in a shuffled
// order (a Viterbi decoder fits random input to 83 % of its bits, and to
// 89 % where a quarter are erasures, as at 2400 bps). On the user's
// recording at 8563 kHz: 1.00 for 600 bps with the long interleaver,
// against 0.89 at most in the other modes.
// The uncoded modes (1200, 2400 and 3600 bps) have no code to check: only
// the constellation is reported then.
#pragma once

#include <complex>
#include <cstddef>
#include <string>
#include <vector>

namespace hfc {

struct Stanag4285Mode {
  int frames = 0;          // demodulated
  double coherence = 0;    // the known symbols' fit to each frame's gain and phase ramp, 0 to 1
  int bitsPerSymbol = 0;   // of the data, by its constellation (0: not clear)
  std::string rate;        // "600 bps" ("" when no coded mode stood out)
  std::string interleave;  // "long interleave" or "short interleave"
  double agreement = 0;    // of its re-encoded bits with those received
  double lead = 0;         // that over its chance (the same bits decoded shuffled)
  double next = 0;         // the next best mode's lead
  double median = 0;       // all modes' median lead
  bool found() const { return !rate.empty(); }
  // "600 bps, long interleave (its code words agree with 99 % of the bits
  // received, 16 points more than by chance; the next mode, 1)", or the
  // constellation.
  std::string describe() const;
};

class Stanag4285Demodulator {
 public:
  static constexpr int kAcquireFrames = 12;   // frames found from these first
  static constexpr int kFramesNeeded = 124;   // the long interleaver's 93 frames, and 31 to decode
  static constexpr int kMinFrames = 40;       // at the end: the short interleaver's 8 frames, and 32 to decode
  // A mode is named when its agreement beats its chance by kMinLead more
  // than the median mode's does, and by kMinMargin more than the next best.
  static constexpr double kMinLead = 0.05;
  static constexpr double kMinMargin = 0.03;

  // Audio at `rate`, 12 kHz (5 samples a symbol), with the modem's carrier
  // near `carrierHz`.
  Stanag4285Demodulator(double rate, double carrierHz);
  void process(const float* audio, std::size_t n);
  int frames() const { return static_cast<int>(data_.size() / kDataPerFrame); }
  bool usable() const { return sps_ > 0; }
  // The modes tried on what has been demodulated (kMinFrames at least;
  // kFramesNeeded for the long interleaver).
  Stanag4285Mode decide() const;

  static constexpr int kDataPerFrame = 128;

 private:
  void acquire();
  void demodulate(std::size_t at);

  double rate_, carrier_;
  int sps_ = 0;
  double phase_ = 0, step_ = 0;
  std::vector<float> taps_;
  std::vector<std::complex<float>> hist_;
  std::size_t histPos_ = 0;
  std::vector<std::complex<float>> box_;
  std::size_t boxPos_ = 0;
  std::vector<std::complex<float>> s_;  // the matched filter's output, from the first sample not yet used
  long long consumed_ = 0;              // samples dropped from the front of s_
  bool locked_ = false;
  long long frameStart_ = 0;  // sample index (from the start) of the next frame's first symbol
  double symbolTurn_ = 0;     // radians a symbol to undo (the carrier's offset)
  std::vector<std::complex<float>> data_;  // descrambled data symbols, frame after frame
  std::vector<float> weight_;              // per frame: its signal-to-noise (the soft bits' scale)
  double coherenceSum_ = 0;
};

// For tests: `frames` frames of STANAG 4285 in a mode (bits per symbol 1, 2
// or 3; `longInterleave`; repetition 1, 2, 4 or 8 for BPSK), random data,
// as symbols (complex, unit, 256 a frame).
std::vector<std::complex<double>> stanag4285Symbols(int bitsPerSymbol, bool longInterleave, int repetition, int frames,
                                                    unsigned seed);

}  // namespace hfc
