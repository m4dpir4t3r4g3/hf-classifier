// Voice transcription: what is kept of whisper's lines, which model is
// taken, the settings, and the UI's "transcribe" through the app to
// SDRconnect's audio stream and back (with a model file that does not load:
// the real model is too big for the tests; tools/hfc_transcribe runs it).
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <thread>

#include "classifier_app.hpp"
#include "fake_sdrconnect.hpp"
#include "hfc/transcriber.hpp"
#include "hfc/websocket.hpp"
#include "sdrconnect_source.hpp"
#include "settings.hpp"
#include "test_framework.hpp"

using namespace hfc;

namespace {

namespace fs = std::filesystem;

bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }

bool waitFor(const std::function<bool()>& cond, int ms) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  while (std::chrono::steady_clock::now() < end) {
    if (cond()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return cond();
}

// The next message of `type` (and holding `what`), within a few seconds.
std::string nextMessage(WebSocket& ws, const std::string& type, const std::string& what = "") {
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(15);
  WsMessage m;
  while (std::chrono::steady_clock::now() < end && ws.receive(m, nullptr)) {
    if (m.binary) continue;
    const std::string s = m.text();
    if (has(s, "\"type\":\"" + type + "\"") && has(s, what)) return s;
  }
  return "";
}

fs::path tempFolder(const char* name) {
  const fs::path d = fs::temp_directory_path() / name;
  std::error_code ec;
  fs::remove_all(d, ec);
  fs::create_directories(d, ec);
  return d;
}

void touch(const fs::path& p, const std::string& text = "not a model") {
  std::ofstream(p, std::ios::binary) << text;
}

}  // namespace

TEST(transcript_lines_whisper_makes_up_are_dropped) {
  CHECK(!transcriptLooksInvented("CQ CQ this is LZ1ABC"));
  CHECK(!transcriptLooksInvented("Сейчас проведу проверку связи."));
  CHECK(!transcriptLooksInvented("  Добър ден, как ме чувате?  "));
  CHECK(transcriptLooksInvented(""));
  CHECK(transcriptLooksInvented("   "));
  CHECK(transcriptLooksInvented("[Говорят по-английски]"));
  CHECK(transcriptLooksInvented("(music)"));
  CHECK(transcriptLooksInvented("*static*"));
  CHECK(transcriptLooksInvented("\xE2\x99\xAA \xE2\x99\xAA"));  // music signs
  CHECK(transcriptLooksInvented("..."));
  CHECK(transcriptLooksInvented("Продолжение следует..."));
  CHECK(transcriptLooksInvented("Субтитры сделал DimaTorzok"));
  CHECK(transcriptLooksInvented("Thank you for watching!"));
}

TEST(transcriber_takes_the_preferred_model_and_refuses_without_one) {
  const fs::path d = tempFolder("hfc_test_models");
  CHECK(Transcriber::findModel(d.u8string()).empty());
  touch(d / "ggml-silero-v5.1.2.bin");
  CHECK(Transcriber::findModel(d.u8string()).empty());  // a VAD model is not a speech model
  touch(d / "ggml-tiny.bin");
  CHECK(fs::u8path(Transcriber::findModel(d.u8string())).filename() == "ggml-tiny.bin");
  touch(d / "ggml-base.bin");
  CHECK(fs::u8path(Transcriber::findModel(d.u8string())).filename() == "ggml-base.bin");
  touch(d / "ggml-small.bin");
  CHECK(fs::u8path(Transcriber::findModel(d.u8string())).filename() == "ggml-small.bin");
  touch(d / "ggml-small-q8_0.bin");
  CHECK(fs::u8path(Transcriber::findModel(d.u8string())).filename() == "ggml-small-q8_0.bin");
  CHECK(Transcriber::findModel((d / "none").u8string()).empty());
  CHECK(Transcriber::defaultThreads() >= 1);

  Transcriber t;
  TranscriberConfig cfg;
  cfg.modelPath = (d / "missing.bin").u8string();
  std::string error;
  CHECK(!t.start(cfg, nullptr, nullptr, &error));
  CHECK(error == (Transcriber::available() ? "model_not_found" : "not_built"));
  CHECK(!t.running());
  CHECK(t.status().state == "off");
  // Audio without a transcription is ignored.
  std::vector<float> a(4800, 0.1f);
  t.addAudio(a.data(), a.size(), 48000, 0);

  if (Transcriber::available()) {
    // A file that is not a model: started, then the worker reports it.
    cfg.modelPath = (d / "ggml-tiny.bin").u8string();
    std::atomic<bool> failed{false};
    CHECK(t.start(cfg, nullptr, [&](const std::string& s) { if (s == "error:model_failed") failed = true; }, &error));
    CHECK(waitFor([&] { return failed.load(); }, 10000));
    CHECK(waitFor([&] { return !t.running(); }, 5000));
    t.stop();
  }
  std::error_code ec;
  fs::remove_all(d, ec);
}

TEST(transcription_settings_are_kept_and_checked) {
  Settings s;
  CHECK(s.transcribeLanguage == "auto");
  CHECK(s.transcribeThreads == 0);
  CHECK(s.transcribeFilter);
  CHECK(s.transcribeClean);
  std::string code;
  auto field = [](const char* k, const char* v) {
    JsonField f;
    f.key = k;
    f.value = v;
    f.isString = true;
    return f;
  };
  CHECK(applySettingsFields({field("transcribe_language", "ru"), field("transcribe_threads", "2"),
                             field("transcribe_filter", "false"), field("transcribe_clean", "false")},
                            s, &code));
  CHECK(s.transcribeLanguage == "ru" && s.transcribeThreads == 2 && !s.transcribeFilter && !s.transcribeClean);
  CHECK(has(settingsJson(s), "\"transcribe_language\":\"ru\""));
  CHECK(has(settingsJson(s), "\"transcribe_threads\":2"));
  CHECK(has(settingsJson(s), "\"transcribe_filter\":false"));
  CHECK(has(settingsJson(s), "\"transcribe_clean\":false"));
  CHECK(!applySettingsFields({field("transcribe_language", "r1")}, s, &code));
  CHECK(code == "bad_transcribe_language");
  CHECK(!applySettingsFields({field("transcribe_language", "../x")}, s, &code));
  CHECK(!applySettingsFields({field("transcribe_threads", "-1")}, s, &code));
  CHECK(s.transcribeLanguage == "ru");  // unchanged by the refused ones

  const std::string path = (fs::temp_directory_path() / "hfc_test_tr_settings.json").u8string();
  CHECK(saveSettings(path, s, nullptr));
  Settings back;
  CHECK(loadSettings(path, back, nullptr));
  CHECK(back == s);
  std::error_code ec;
  fs::remove(fs::u8path(path), ec);
}

TEST(app_transcribes_what_the_receiver_plays_on_request) {
  testing::FakeConfig fc;
  fc.reportDelaySeconds = 0.05;
  fc.sampleRate = 62500;
  fc.centerHz = 7100000;
  fc.audio.assign(48000, 0.0f);  // a 440 Hz tone, half the time
  for (std::size_t i = 0; i < fc.audio.size() / 2; ++i)
    fc.audio[i] = static_cast<float>(0.3 * std::sin(2 * 3.14159265358979 * 440 * static_cast<double>(i) / 48000));
  testing::FakeSdrconnect fake(fc);
  CHECK(fake.start(nullptr));

  const fs::path models = tempFolder("hfc_test_app_models");
  ClassifierApp app;
  ClassifierApp::Config cfg;
  cfg.dbPath = ":memory:";
  cfg.httpPort = 0;
  CHECK(app.start(cfg, "fake SDRconnect", nullptr));
  ClassifierApp::Transcription tr;
  tr.modelFolders = {(models / "none").u8string(), models.u8string()};
  app.setTranscription(tr);
  std::atomic<bool> stop{false};
  SdrconnectOptions opt;
  opt.port = fake.port();
  SdrconnectSource src(app);
  std::thread th([&] { src.run(opt, stop); });

  WebSocket ws;
  CHECK(ws.connect("127.0.0.1", app.httpPort(), "/ws", 2000, nullptr));
  CHECK(waitFor([&] { return has(app.statusJson(), "\"controllable\":true"); }, 15000));
  const std::string first = nextMessage(ws, "transcription");
  CHECK(has(first, "\"rx\":-1"));
  CHECK(has(first, "\"model\":\"\""));
  CHECK(has(first, std::string("\"available\":") + (Transcriber::available() ? "true" : "false")));

  // No model: refused, and SDRconnect's audio stays off.
  ws.sendText("{\"cmd\":\"transcribe\",\"rx\":0,\"on\":\"1\"}");
  const std::string refused = nextMessage(ws, "result", "\"cmd\":\"transcribe\"");
  CHECK(has(refused, "\"ok\":false"));
  CHECK(has(refused, Transcriber::available() ? "model_not_found" : "not_built"));
  CHECK(fake.audioFramesSent() == 0);

  if (Transcriber::available()) {
    // With a model file (one that does not load): the audio stream is
    // turned on and comes in; the state reports the model failing; "off"
    // turns the stream off again.
    touch(models / "ggml-small-q8_0.bin");
    ws.sendText("{\"cmd\":\"transcribe\",\"rx\":0,\"on\":\"1\"}");
    // The model may fail before the command is answered or after: the two
    // messages come in either order.
    std::string result, failed;
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    WsMessage m;
    while ((result.empty() || failed.empty()) && std::chrono::steady_clock::now() < end && ws.receive(m, nullptr)) {
      if (m.binary) continue;
      const std::string s = m.text();
      if (has(s, "\"type\":\"result\"") && has(s, "\"cmd\":\"transcribe\"")) result = s;
      if (has(s, "\"type\":\"transcription\"") && has(s, "error:model_failed") && has(s, "\"rx\":0")) failed = s;
    }
    CHECK(has(result, "\"ok\":true"));
    CHECK(!failed.empty());
    CHECK(waitFor([&] { return fake.audioFramesSent() > 48000; }, 10000));
    bool on = false;
    for (const auto& e : fake.receivedEvents()) on = on || e == "audio_stream_enable:=true@-";
    CHECK(on);
    ws.sendText("{\"cmd\":\"transcribe\",\"rx\":0,\"on\":\"0\"}");
    CHECK(has(nextMessage(ws, "result", "\"cmd\":\"transcribe\""), "\"ok\":true"));
    bool off = false;
    CHECK(waitFor([&] {
      for (const auto& e : fake.receivedEvents()) off = off || e == "audio_stream_enable:=false@-";
      return off;
    }, 5000));
    CHECK(has(app.transcriptionJson(), "\"rx\":-1"));
  }
  ws.shutdown();
  stop = true;
  th.join();
  app.stop();
  fake.stop();
  std::error_code ec;
  fs::remove_all(models, ec);
}
