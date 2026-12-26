// hf_classifier: watches what SDRconnect receives, finds every emission,
// decodes those it can, logs everything, and shows it in the browser at
// http://127.0.0.1:8073/. Or plays back a SigMF recording through the same
// processing. The console version; on Windows, HFClassifier.exe runs the
// same in the notification area (tray_main.cpp).
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "crash_guard.hpp"
#include "hfc/file.hpp"
#include "runner.hpp"
#include "settings.hpp"

using namespace hfc;

namespace {

std::atomic<bool> g_stop{false};
void onSignal(int) { g_stop = true; }

}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string> args = utf8Arguments(argc, argv);
  // Run by HFClassifier.exe as its worker (tray_main.cpp): stop when it asks
  // or when it has gone. (Taken off the line before the program's options.)
  std::string stopEvent;
  unsigned long parentPid = 0;
  for (std::size_t i = 0; i + 1 < args.size();) {
    if (args[i] == "--stop-event") stopEvent = args[i + 1];
    else if (args[i] == "--parent") parentPid = std::strtoul(args[i + 1].c_str(), nullptr, 10);
    else {
      ++i;
      continue;
    }
    args.erase(args.begin() + static_cast<long>(i), args.begin() + static_cast<long>(i) + 2);
  }
  RunOptions o = defaultRunOptions();
  // Started without options (e.g. from a shortcut): the window opens if the
  // settings say so. With options (scripts, tests): only with --open.
  if (!args.empty()) o.openWindow = false;
  std::string err;
  bool help = false;
  if (!parseCommandLine(args, o, &err, &help)) {
    std::fprintf(stderr, "%s\n\n%s", err.c_str(), usageText().c_str());
    return 2;
  }
  if (help) {
    std::printf("%s", usageText().c_str());
    return 0;
  }
  if (o.report) {
    std::string error;
    const std::string path = makeReport(o, o.reportRates, [](const std::string& line) {
      std::printf("%s\n", line.c_str());
      std::fflush(stdout);
    }, &error);
    if (path.empty()) {
      std::fprintf(stderr, "no report: %s\n", error.c_str());
      return 1;
    }
    std::printf("diagnostic report: %s\n", path.c_str());
    return 0;
  }
  std::signal(SIGINT, onSignal);
  std::signal(SIGTERM, onSignal);
  // A crash: what and where, in the log, and a dump for the report.
  installCrashGuard(dataFile("crashes"));
  watchSupervisor(stopEvent, parentPid, g_stop);
  // For testing the crash handling (the guard, the supervisor): with
  // HFC_CRASH_TEST=SECONDS in the environment, a deliberate crash then.
  if (const char* crashTest = std::getenv("HFC_CRASH_TEST")) {
    const double seconds = std::atof(crashTest);
    std::thread([seconds] {
      std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
      std::fprintf(stderr, "HFC_CRASH_TEST: crashing now, as asked\n");
      std::fflush(stderr);
      volatile int* nothing = nullptr;
      *nothing = 1;
    }).detach();
  }
  RunHooks hooks;
  static bool portBusy = false;
  hooks.failed = [](const std::string& code, const std::string& detail) {
    if (code == "port_busy") {
      portBusy = true;
      std::fprintf(stderr, "The web UI's port is in use (%s). Choose another with --http PORT.\n", detail.c_str());
    }
  };
  const int rc = runClassifier(o, g_stop, hooks);
  if (portBusy) return kExitPortBusy;
  return rc == kRunAlreadyRunning ? 0 : rc;
}
