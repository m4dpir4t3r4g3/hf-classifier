// The program's settings, kept in settings.json in the user's data folder
// (Windows: %LOCALAPPDATA%\HF Classifier; elsewhere $XDG_DATA_HOME or
// ~/.local/share, then hf_classifier) next to the log. Changed from the UI's
// Settings dialog or by editing the file; command-line options override
// them for one run.
#pragma once

#include <string>
#include <vector>

#include "hfc/json.hpp"

namespace hfc {

struct Settings {
  std::string language;           // "bg", "en"; "" = the system's language
  // The window's colours ("dark", "amber"...; "" = light or dark as Windows is)
  // and the waterfall's ("" = those that go with them). The window knows the
  // names; one it does not know is as "".
  std::string theme, waterfallColors;
  // SDRconnect.
  std::string sdrHost = "127.0.0.1";
  int sdrPort = 5454;
  std::string tuner = "1";        // "1", "2" or "both" (RSPduo in dual tuner mode)
  std::string dualSerial;         // RSPduo serial number, to switch it to dual tuner mode
  bool startHeadless = true;      // start SDRconnect_headless when SDRconnect is not running
  std::string headlessPath;       // "" = look in the usual places
  // This program.
  int httpPort = 8073;
  bool openWindow = true;         // open the window when the program starts
  bool ft8 = true;                // decode the FT8/FT4 sub-bands
  int maxSessions = 48;           // emissions decoded at once
  // Where the processing goes (applied at once, no restart).
  bool measureUnknown = true;     // measure and classify emissions no decoder fits
  int giveUpSeconds = 120;        // leave an emission no decoder has read in this long (0: never)
  int minSnrDb = 0;               // no session for emissions weaker than this (dB)
  std::vector<std::string> disabledDecoders;  // decoder families switched off ("PSK", "FT8", ...)
  // Voice transcription (started from the UI, never by itself).
  std::string transcribeLanguage = "auto";  // "auto" or a language code whisper knows ("en", "ru", "bg", ...)
  int transcribeThreads = 0;                // 0: as many as the fast cores, less one
  bool transcribeFilter = true;             // whisper's speech filter (VAD) first
  bool transcribeClean = true;              // the audio cleaned up first (noise, tones, fading)
  // Automatic recording (auto_recorder.hpp), applied at once.
  bool autoRecord = false;
  bool autoUnknown = true;        // what no decoder read
  std::string autoMatch;          // and what is called one of these ("ALE, PSK, STANAG 4285")
  bool autoEverything = false;    // or everything
  std::string autoRanges;         // only here, kHz ("7000-7300, 14070-14100"; "" anywhere)
  int autoMinSnrDb = 10;
  int autoMinSeconds = 5;         // on the air at least
  int autoMinBandwidthHz = 0, autoMaxBandwidthHz = 0;  // 0: no limit
  int autoMaxSeconds = 120;       // the longest recording
  bool autoWholeBand = false;     // the whole band instead of the emission alone
  int autoPerHour = 20;           // 0: no limit
  int autoMaxMegabytes = 2000;    // 0: no limit
  bool autoDeleteOldest = false;  // when full, make room (else stop)
  int autoAgainMinutes = 10;      // the same frequency not again for this long
  // The log (Store::trim), applied at once: what is older than so many days
  // goes (0: no limit by age), and the oldest goes while it holds more than
  // so many megabytes (0: no limit by size).
  int logKeepDays = 0;
  int logMaxMegabytes = 2000;

  bool operator==(const Settings& o) const;
  bool operator!=(const Settings& o) const { return !(*this == o); }
  // Do the two differ in how the window looks, and in nothing else?
  bool onlyLooksDiffer(const Settings& o) const;
  // Do the two differ in anything that needs a new connection to SDRconnect?
  bool sameSource(const Settings& o) const;
};

// The user's data folder, created if needed. "" if it cannot be made.
std::string dataDirectory();
// `name` inside the data folder (or the current folder if there is none).
std::string dataFile(const std::string& name);

// Reads settings; fields missing from the file keep their values in `s`.
// False if the file exists but cannot be read (error says why); a missing
// file is not an error.
bool loadSettings(const std::string& path, Settings& s, std::string* error);
bool saveSettings(const std::string& path, const Settings& s, std::string* error);

// As JSON, for the UI (one line).
std::string settingsJson(const Settings& s);
// Changes `s` from the fields of a UI command; false (with an error code for
// the UI: "bad_port", "bad_tuner", "bad_host", "bad_language"...) if a value is
// not acceptable, and then `s` is unchanged.
bool applySettingsFields(const std::vector<JsonField>& fields, Settings& s, std::string* errorCode);

}  // namespace hfc
