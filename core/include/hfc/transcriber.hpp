// Transcriber: what the operator hears, written down by whisper.cpp
// (third_party/whisper.cpp, built in with the CMake option HFC_WHISPER).
//
// Nothing is transcribed by itself. The operator tunes the receiver until
// the voice is clear (SDRconnect's demodulator, filter and VFO) and starts
// the transcription; the receiver's audio (SDRconnect's audio stream, what
// the operator hears) comes here until the operator stops it.
//
//   addAudio() (any thread, cheap): resampled to 16 kHz, cleaned up
//     (`clean`, VoiceCleaner: steady tones cut, the steady hiss lowered; a
//     pilot tone otherwise hid the speech from the cutting below), cut into
//     stretches at pauses (0.8 s once a stretch is kMinSegmentSeconds long,
//     3 s sooner), at most kMaxSegmentSeconds each; a stretch with
//     less than kMinSpeechSeconds above the noise is dropped;
//   a queue of at most kQueue stretches; when whisper falls behind, the
//     oldest waiting stretch is dropped (counted) so the text keeps up with
//     what is on the air;
//   one worker thread: whisper_full on a stretch, `threads` threads; beam
//     search (5) when nothing waits, greedy when behind; with "auto", the
//     language three stretches with speech agree on (three quarters of the
//     votes) is used from then on (a short or noisy stretch is often taken
//     for another language, its words made up in it).
//
// whisper invents text on noise and on speech it cannot make out
// ("Продолжение следует...", "[music]", the last line again and again).
// A line is dropped when whisper itself rates it likely not speech
// (no_speech_prob > 0.6), when it is only a bracketed or parenthesised
// remark or music signs, when it repeats one of the last three lines, or
// when it holds one of the stock phrases whisper's training subtitles end
// with (kHallucinations in transcriber.cpp).
//
// When a Silero VAD model (ggml-silero-*.bin) lies beside the Whisper model
// and `speechFilter` is on, whisper's own voice activity detection trims
// each stretch to its speech first (threshold 0.5, whisper's default). On
// the user's recordings, made with the receiver mistuned, it kept almost
// nothing of the distorted voice; on clean audio, which the operator tunes
// for, it is meant to keep the speech. Turned off, more of a weak or
// distorted signal is tried, and more invented text gets through.
//
// Speed (i5-7500, 3 threads, small quantised to q8_0, 264 MB): about real
// time on a minute of distorted SSB without the filter (466 MB unquantised:
// 1.5 x real time; whisper encodes 30 s per stretch, 3.7 s each); faster
// with the filter, as less is tried.
#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>

namespace hfc {

struct TranscriberConfig {
  std::string modelPath;            // ggml-*.bin
  std::string language = "auto";   // "auto", or a code whisper knows: "en", "ru", "bg", ...
  int threads = 0;                  // 0: defaultThreads()
  bool speechFilter = true;         // whisper's VAD first, when its model is there (see above)
  bool dropWhenBehind = true;       // false: every stretch waits its turn (files, tests)
  bool clean = true;                // the audio cleaned up first (VoiceCleaner: noise, tones, fading)
};

struct TranscriptLine {
  double utc = 0;       // start of the words
  double seconds = 0;   // how long they took
  std::string text;     // UTF-8
  std::string language; // as whisper detected or was told ("ru", ...)
  double quality = 0;   // 1 - whisper's no_speech_prob
};

class Transcriber {
 public:
  using LineFn = std::function<void(const TranscriptLine&)>;
  // state: "off", "loading", "listening" (waiting for speech), "transcribing",
  // "error:<why>" (model_not_found, model_failed, not_built).
  using StateFn = std::function<void(const std::string& state)>;

  Transcriber();
  ~Transcriber();
  Transcriber(const Transcriber&) = delete;
  Transcriber& operator=(const Transcriber&) = delete;

  // True when built with whisper.cpp (HFC_WHISPER).
  static bool available();
  // Physical cores of the fastest kind (the P-cores of a hybrid Intel
  // processor), less one when there are four or more, for the decoders.
  static int defaultThreads();
  // The model to use in `folder`: ggml-small-q8_0.bin, ggml-small.bin,
  // ggml-base-q8_0.bin, ggml-base.bin, in that order, else
  // any other ggml-*.bin that is not a VAD model; "" when there is none.
  static std::string findModel(const std::string& folder);

  // Loads the model (in the worker thread; the state goes "loading", then
  // "listening") and takes audio. Lines and states come from the worker
  // thread. False, with `error` set, when whisper is not built in or the
  // model file is missing. A running transcription is stopped first.
  bool start(const TranscriberConfig& cfg, LineFn onLine, StateFn onState, std::string* error);
  // Transcribes what is waiting (the current stretch too), unless `discard`,
  // then stops and frees the model.
  void stop(bool discard = false);
  // Gives up what is being transcribed and what waits, without waiting for
  // it; also ends a stop() that waits in another thread. Then stop().
  void abort();
  bool running() const;

  // Mono audio at `rate`, `utc` of its first sample.
  void addAudio(const float* x, std::size_t n, double rate, double utc);
  // Ends the current stretch now (it is queued if it holds speech).
  void cut();
  // Waits until nothing is queued or being transcribed (tests, files).
  void drain();

  struct Status {
    std::string state = "off";
    int queued = 0;
    double droppedSeconds = 0;  // of speech whisper could not keep up with
    std::string language, model;
    bool languageFixed = false;  // "auto": the language agreed on is used now
    int threads = 0;
  };
  Status status() const;

  static constexpr double kMinSegmentSeconds = 10.0;  // cut at a short pause only after this long
  static constexpr double kMaxSegmentSeconds = 25.0;
  static constexpr double kMinSpeechSeconds = 0.5;
  static constexpr int kQueue = 2;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Kept or dropped (exposed for the tests): see the header comment.
bool transcriptLooksInvented(const std::string& text);

}  // namespace hfc
