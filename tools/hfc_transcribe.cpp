// Tool: a WAV file transcribed the way the program transcribes what the
// operator hears (hfc/transcriber.hpp): cut at pauses, then whisper.cpp.
//
//   hfc_transcribe FILE.wav --model ggml-small.bin [--language auto|en|ru|bg|...] [--threads N] [--no-filter]
//
// --no-filter: without whisper's VAD (used when ggml-silero-*.bin lies
// beside the model).
// FILE: 16-bit PCM, mono or stereo (the channels are averaged), any rate.
// One line per transcribed line: its time in the file, the language, the
// text; then how long it took against the file's length.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "hfc/transcriber.hpp"
#include "hfc/voice_clean.hpp"
#include "wav.hpp"


int main(int argc, char** argv) {
  hfc::TranscriberConfig cfg;
  cfg.dropWhenBehind = false;
  const char* file = nullptr;
  std::string cleanOut;  // --clean-only OUT.wav
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--model" && i + 1 < argc) cfg.modelPath = argv[++i];
    else if (a == "--language" && i + 1 < argc) cfg.language = argv[++i];
    else if (a == "--threads" && i + 1 < argc) cfg.threads = std::atoi(argv[++i]);
    else if (a == "--no-filter") cfg.speechFilter = false;
    else if (a == "--no-clean") cfg.clean = false;
    else if (a == "--clean-only" && i + 1 < argc) cleanOut = argv[++i];
    else if (!file) file = argv[i];
  }
  if (!file || (cfg.modelPath.empty() && cleanOut.empty())) {
    std::fprintf(stderr, "usage: hfc_transcribe FILE.wav --model ggml-small.bin [--language auto] [--threads N]\n");
    return 2;
  }
  std::vector<float> audio;
  double rate = 0;
  std::string error;
  if (!hfc::testing::readWav(file, audio, rate, error)) {
    std::fprintf(stderr, "%s: %s\n", file, error.c_str());
    return 1;
  }
  if (!cleanOut.empty()) {
    // Only the cleaning (VoiceCleaner), written as 16-bit PCM at the file's rate.
    hfc::VoiceCleaner cleaner(rate);
    std::vector<float> out;
    cleaner.process(audio.data(), audio.size(), out);
    std::ofstream f(cleanOut, std::ios::binary);
    auto u32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
    auto u16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
    const auto r = static_cast<uint32_t>(rate);
    f.write("RIFF", 4);
    u32(36 + 2 * static_cast<uint32_t>(out.size()));
    f.write("WAVEfmt ", 8);
    u32(16), u16(1), u16(1), u32(r), u32(2 * r), u16(2), u16(16);
    f.write("data", 4);
    u32(2 * static_cast<uint32_t>(out.size()));
    for (float v : out) u16(static_cast<uint16_t>(static_cast<int16_t>(std::clamp(v, -1.0f, 1.0f) * 32767)));
    std::printf("tones cut at the end:");
    for (double hz : cleaner.tones()) std::printf(" %.0f Hz", hz);
    std::printf("\n");
    return 0;
  }
  hfc::Transcriber t;
  const auto t0 = std::chrono::steady_clock::now();
  if (!t.start(
          cfg,
          [](const hfc::TranscriptLine& l) {
            std::printf("%7.2f  +%5.2f s  %s  q %.2f  %s\n", l.utc, l.seconds, l.language.c_str(), l.quality, l.text.c_str());
            std::fflush(stdout);
          },
          nullptr, &error)) {
    std::fprintf(stderr, "cannot start: %s\n", error.c_str());
    return 1;
  }
  const std::size_t block = static_cast<std::size_t>(rate / 10);
  for (std::size_t i = 0; i < audio.size(); i += block)
    t.addAudio(audio.data() + i, std::min(block, audio.size() - i), rate, static_cast<double>(i) / rate);
  t.stop();  // what is left, then the end
  const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  const double len = static_cast<double>(audio.size()) / rate;
  std::printf("# %.1f s of audio in %.1f s (%.2f x real time), %d threads\n", len, took, took / len, t.status().threads);
  return 0;
}
