// VoiceCleaner: the receiver's audio cleaned up before whisper hears it.
//
// HF voice comes with what whisper was not trained on: the steady hiss of
// the band filling every pause, pilot tones (a user's recording at 6618 kHz:
// a tone at 672 Hz 42 dB above the voice) and heterodynes of carriers
// nearby. A steady tone also hid the speech from the transcriber's own
// speech detector: with one, nothing at all was transcribed. Per 32 ms frame (8 ms steps, 31.25 Hz bins):
//
//   - the noise, per bin: the smoothed power's minimum, rising at most
//     2 dB/s (a pause or two in the speech reaches the noise; speech, which
//     never holds a bin's power for long, does not);
//   - tones: bins whose noise stands out 9 dB above the noise of the bins
//     around them (a steady narrow peak; speech harmonics move with the
//     voice's pitch and do not) are cut by 40 dB, with their spread into the bins either side;
//   - the rest: a Wiener gain on the decision-directed a priori SNR
//     (Ephraim and Malah), at least -12 dB (deeper suppression leaves the
//     warbling artefacts whisper copes with worse than noise);
//   - below 150 Hz and above 3.8 kHz: -26 dB (hum, hiss beyond the voice).
//
// Fading is left alone: evening out the level (tried) made whisper's speech
// filter drop whole sentences (on speech made with Windows' text-to-speech,
// put through an SSB passband with noise at 10 dB: 34 % of the words wrong
// instead of 5 %).
//
// Mono audio at any rate (16 kHz, whisper's, in the program); the output
// lags the input by one frame.
#pragma once

#include <cstddef>
#include <memory>
#include <vector>

namespace hfc {

class VoiceCleaner {
 public:
  explicit VoiceCleaner(double rate = 16000.0);
  ~VoiceCleaner();
  VoiceCleaner(const VoiceCleaner&) = delete;
  VoiceCleaner& operator=(const VoiceCleaner&) = delete;

  // Appends the cleaned samples `x` completes to `out`.
  void process(const float* x, std::size_t n, std::vector<float>& out);
  // The steady tones being cut now (Hz), strongest first.
  std::vector<double> tones() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace hfc
