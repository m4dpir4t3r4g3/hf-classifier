// HFClassifier.exe: the classifier for everyday use on Windows. Runs without
// a console window, with an icon in the notification area (open the window,
// open the data folder, exit), opens its window at start (Settings: "Open
// the window at start"), and reports start-up problems in a message box,
// in Bulgarian or English. Its output goes to hf_classifier.log in the data
// folder (the previous run's to hf_classifier.previous.log). Started a
// second time (the shortcut clicked again), it opens the first one's window
// and exits, leaving the first one's log alone. The options are
// hf_classifier's; with --report it makes a diagnostic report, says where,
// shows it in Explorer, and exits (the Start menu's "diagnostic report").
#include <windows.h>
#include <shellapi.h>

#include <io.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "crash_guard.hpp"
#include "hfc/file.hpp"
#include "log_capture.hpp"
#include "platform.hpp"
#include "runner.hpp"

using namespace hfc;

namespace {

constexpr UINT kTrayMessage = WM_APP + 1;
constexpr UINT kReadyMessage = WM_APP + 2;
constexpr UINT kFailedMessage = WM_APP + 3;
constexpr UINT kDoneMessage = WM_APP + 4;
constexpr UINT kReportMessage = WM_APP + 5;
constexpr UINT kOpenCommand = 1, kFolderCommand = 2, kExitCommand = 3, kReportCommand = 4;

struct Texts {
  const wchar_t* tip;
  const wchar_t* open;
  const wchar_t* folder;
  const wchar_t* exit;
  const wchar_t* stopping;
  const wchar_t* runningTitle;
  const wchar_t* runningText;
  const wchar_t* portBusy;     // %ls: the details
  const wchar_t* startFailed;  // %ls: why
  const wchar_t* badOption;    // %ls: what
  const wchar_t* report;
  const wchar_t* reportBusy;
  const wchar_t* reportDone;   // %ls: the file
  const wchar_t* reportFailed; // %ls: why
  const wchar_t* restartedTitle;
  const wchar_t* restartedText;
  const wchar_t* gaveUp;
  const wchar_t* workerFailed; // %ls: the exit code
};

const Texts kEnglish = {
    L"HF Classifier",
    L"&Open HF Classifier",
    L"Open the &data folder (log, settings)",
    L"E&xit",
    L"HF Classifier: stopping...",
    L"HF Classifier is running",
    L"It runs in the notification area. Click its icon to open the window.",
    L"The port of the program's window is in use by another program (%ls).\n\n"
    L"Close that program, or choose another port: \"http_port\" in settings.json in the data folder.",
    L"HF Classifier cannot start:\n\n%ls",
    L"HF Classifier cannot start with these options:\n\n%ls",
    L"Make a diagnostic &report",
    L"HF Classifier: making a diagnostic report...",
    L"The diagnostic report is ready:\n\n%ls\n\nExplorer shows it now. Send this ZIP file to whoever helps you with the program; README.txt in it says what it contains.",
    L"The diagnostic report could not be made:\n\n%ls",
    L"HF Classifier was started again",
    L"It stopped unexpectedly and was started again. The log (data folder) says why.",
    L"HF Classifier stopped unexpectedly 6 times within 10 minutes and is not started again.\n\n"
    L"Please make a diagnostic report (right-click the icon, or the Start menu) and send it: it holds what went wrong.",
    L"HF Classifier ended at start (exit code %ls).\n\nThe log, hf_classifier.log in the data folder, says why.",
};

const Texts kBulgarian = {
    L"HF класификатор",
    L"&Отвори HF класификатора",
    L"Отвори &папката с данни (дневник, настройки)",
    L"&Изход",
    L"HF класификатор: спиране...",
    L"HF класификаторът работи",
    L"Работи в областта за уведомяване. Щракнете върху иконата му, за да отворите прозореца.",
    L"Портът на прозореца на програмата е зает от друга програма (%ls).\n\n"
    L"Затворете другата програма или изберете друг порт: \"http_port\" в settings.json в папката с данни.",
    L"HF класификаторът не може да стартира:\n\n%ls",
    L"HF класификаторът не може да стартира с тези параметри:\n\n%ls",
    L"Направи диагностичен &отчет",
    L"HF класификатор: прави се диагностичен отчет...",
    L"Диагностичният отчет е готов:\n\n%ls\n\nExplorer го показва сега. Изпратете този ZIP файл на този, който ви помага с програмата; README.txt в него казва какво съдържа.",
    L"Диагностичният отчет не можа да бъде направен:\n\n%ls",
    L"HF класификаторът е стартиран отново",
    L"Спря неочаквано и беше стартиран отново. Дневникът (в папката с данни) казва защо.",
    L"HF класификаторът спря неочаквано 6 пъти за 10 минути и не се стартира повече.\n\n"
    L"Моля, направете диагностичен отчет (десен бутон върху иконата или от менюто \"Старт\") и го изпратете: в него е какво се е случило.",
    L"HF класификаторът спря при стартиране (код %ls).\n\nДневникът, hf_classifier.log в папката с данни, казва защо.",
};

const Texts* g_text = &kEnglish;
HWND g_window = nullptr;
NOTIFYICONDATAW g_icon{};
UINT g_taskbarCreated = 0;
std::atomic<bool> g_stop{false};
std::thread g_runner;
std::wstring g_url, g_failure;
RunOptions g_options;
std::thread g_reporter;
std::atomic<bool> g_reporting{false};
std::wstring g_reportPath, g_reportError;  // set by the reporter thread before kReportMessage
bool g_failureIsPort = false, g_showBalloon = false, g_stopping = false, g_iconShown = false;
std::mutex g_urlMutex;
constexpr UINT kRestartedMessage = WM_APP + 6;  // the supervisor started the worker again
constexpr UINT kGaveUpMessage = WM_APP + 7;     // ... and will not again
std::wstring g_workerCode;                      // the exit code of a worker that could not start

std::wstring format(const wchar_t* fmt, const std::wstring& arg) {
  std::vector<wchar_t> buf(std::wcslen(fmt) + arg.size() + 16);
  std::swprintf(buf.data(), buf.size(), fmt, arg.c_str());
  return buf.data();
}

void addIcon() {
  g_icon = NOTIFYICONDATAW{};
  g_icon.cbSize = sizeof(g_icon);
  g_icon.hWnd = g_window;
  g_icon.uID = 1;
  g_icon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
  g_icon.uCallbackMessage = kTrayMessage;
  g_icon.hIcon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON,
                                               GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
  wcsncpy_s(g_icon.szTip, g_text->tip, _TRUNCATE);
  Shell_NotifyIconW(NIM_ADD, &g_icon);
}

void setTip(const wchar_t* tip) {
  wcsncpy_s(g_icon.szTip, tip, _TRUNCATE);
  g_icon.uFlags = NIF_TIP;
  Shell_NotifyIconW(NIM_MODIFY, &g_icon);
}

void balloon(const wchar_t* title, const wchar_t* text) {
  g_icon.uFlags = NIF_INFO;
  wcsncpy_s(g_icon.szInfoTitle, title, _TRUNCATE);
  wcsncpy_s(g_icon.szInfo, text, _TRUNCATE);
  g_icon.dwInfoFlags = NIIF_INFO;
  Shell_NotifyIconW(NIM_MODIFY, &g_icon);
}

std::wstring url() {
  std::lock_guard<std::mutex> l(g_urlMutex);
  return g_url;
}

void openUi() {
  const std::wstring u = url();
  if (!u.empty()) openWindow(narrow(u));
}

void openDataFolder() {
  const std::string d = dataFile("");
  ShellExecuteW(nullptr, L"open", widen(d).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// Shows a finished report: a message, and the file selected in Explorer.
void showReport(const std::wstring& path, const std::wstring& error) {
  if (path.empty()) {
    MessageBoxW(nullptr, format(g_text->reportFailed, error).c_str(), g_text->tip, MB_ICONERROR | MB_OK);
    return;
  }
  const std::wstring args = L"/select,\"" + path + L"\"";
  ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
  MessageBoxW(nullptr, format(g_text->reportDone, path).c_str(), g_text->tip, MB_ICONINFORMATION | MB_OK);
}

// From the menu: the running program is asked over its own web port, as
// "--report" would, in a thread so that the menu stays responsive.
void beginReport() {
  if (g_reporting.exchange(true)) return;
  if (g_reporter.joinable()) g_reporter.join();
  setTip(g_text->reportBusy);
  RunOptions o = g_options;
  {
    std::lock_guard<std::mutex> l(g_urlMutex);
    const std::string u = narrow(g_url);
    const std::size_t colon = u.rfind(':');
    if (colon != std::string::npos) o.settings.httpPort = std::atoi(u.substr(colon + 1).c_str());
  }
  g_reporter = std::thread([o] {
    std::string error;
    const std::string path = makeReport(o, false, nullptr, &error);
    g_reportPath = widen(path);
    g_reportError = widen(error);
    PostMessageW(g_window, kReportMessage, 0, 0);
  });
}

void beginExit() {
  if (g_stopping) return;
  g_stopping = true;
  setTip(g_text->stopping);
  g_stop = true;  // the runner thread posts kDoneMessage when it has stopped
}

void showMenu() {
  HMENU m = CreatePopupMenu();
  AppendMenuW(m, MF_STRING | (url().empty() ? MF_GRAYED : 0), kOpenCommand, g_text->open);
  AppendMenuW(m, MF_STRING, kFolderCommand, g_text->folder);
  AppendMenuW(m, MF_STRING | (url().empty() || g_reporting ? MF_GRAYED : 0), kReportCommand, g_text->report);
  AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(m, MF_STRING, kExitCommand, g_text->exit);
  SetMenuDefaultItem(m, kOpenCommand, FALSE);
  POINT p;
  GetCursorPos(&p);
  SetForegroundWindow(g_window);  // so that the menu closes when clicking elsewhere
  TrackPopupMenu(m, TPM_RIGHTBUTTON, p.x, p.y, 0, g_window, nullptr);
  PostMessageW(g_window, WM_NULL, 0, 0);
  DestroyMenu(m);
}

LRESULT CALLBACK windowProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == g_taskbarCreated && g_taskbarCreated != 0) {
    addIcon();  // Explorer restarted
    return 0;
  }
  switch (msg) {
    case kTrayMessage:
      if (lp == WM_LBUTTONUP || lp == WM_LBUTTONDBLCLK) openUi();
      else if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) showMenu();
      return 0;
    case kReadyMessage:
      // The icon only now: a second instance never gets this far.
      if (!g_iconShown) {
        addIcon();
        g_iconShown = true;
        if (g_showBalloon) balloon(g_text->runningTitle, g_text->runningText);
      }
      return 0;
    case kFailedMessage:
      // (wp 1: the worker ended at start; its exit code is in g_workerCode.)
      MessageBoxW(nullptr,
                  wp == 1 ? format(g_text->workerFailed, g_workerCode).c_str()
                          : format(g_failureIsPort ? g_text->portBusy : g_text->startFailed, g_failure).c_str(),
                  g_text->tip, MB_ICONERROR | MB_OK);
      return 0;
    case kRestartedMessage:
      if (g_iconShown) balloon(g_text->restartedTitle, g_text->restartedText);
      return 0;
    case kGaveUpMessage:
      MessageBoxW(nullptr, g_text->gaveUp, g_text->tip, MB_ICONERROR | MB_OK);
      return 0;
    case kReportMessage:
      if (g_reporter.joinable()) g_reporter.join();
      setTip(g_text->tip);
      showReport(g_reportPath, g_reportError);
      g_reporting = false;
      return 0;
    case kDoneMessage:
      if (g_reporter.joinable()) g_reporter.join();
      if (g_runner.joinable()) g_runner.join();
      Shell_NotifyIconW(NIM_DELETE, &g_icon);
      PostQuitMessage(static_cast<int>(wp));
      return 0;
    case WM_COMMAND:
      if (LOWORD(wp) == kOpenCommand) openUi();
      else if (LOWORD(wp) == kFolderCommand) openDataFolder();
      else if (LOWORD(wp) == kReportCommand) beginReport();
      else if (LOWORD(wp) == kExitCommand) beginExit();
      return 0;
    case WM_CLOSE:
      // Asked to close (the installer, "taskkill /IM HFClassifier.exe"):
      // stop as Exit does, saving the log.
      beginExit();
      return 0;
    case WM_QUERYENDSESSION:
      return TRUE;
    case WM_ENDSESSION:
      // Windows is shutting down: stop now (the log is committed on stop).
      if (wp) {
        g_stop = true;
        if (g_runner.joinable()) g_runner.join();
        Shell_NotifyIconW(NIM_DELETE, &g_icon);
      }
      return 0;
  }
  return DefWindowProcW(w, msg, wp, lp);
}

// ------------------------------------------------------------ supervisor --
// The program runs as a worker process (hf_classifier.exe beside this one):
// a crash, which used to take the whole program down (to the user it looked
// as if SDRconnect had dropped the connection, 2026-11-20), now ends only
// the worker, and it is started again within seconds; one that stops
// answering (a hang) is ended and started again too. The worker writes to
// this process's log (its output is this process's), and is in a job that
// ends it if this process goes.

constexpr int kMaxRestarts = 5;            // within kRestartWindowSeconds
constexpr double kRestartWindowSeconds = 600;
constexpr double kHangSeconds = 60;        // its window's port not answering this long: ended

double steady() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// hf_classifier.exe beside this program, "" if missing.
std::wstring workerPath() {
  wchar_t self[MAX_PATH];
  const DWORD n = GetModuleFileNameW(nullptr, self, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) return L"";
  std::wstring p(self, n);
  const std::size_t slash = p.find_last_of(L"\\/");
  p = (slash == std::wstring::npos ? L"" : p.substr(0, slash + 1)) + L"hf_classifier.exe";
  return GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES ? L"" : p;
}

// One argument for a command line, as CommandLineToArgvW reads it back.
std::wstring quoteArg(const std::wstring& a) {
  if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos) return a;
  std::wstring out = L"\"";
  std::size_t slashes = 0;
  for (wchar_t c : a) {
    if (c == L'\\') {
      ++slashes;
      continue;
    }
    if (c == L'"') out.append(slashes * 2 + 1, L'\\');
    else out.append(slashes, L'\\');
    slashes = 0;
    out += c;
  }
  out.append(slashes * 2, L'\\');
  return out + L"\"";
}

bool startWorker(const std::wstring& exe, const std::vector<std::string>& args, const std::wstring& stopName,
                 HANDLE job, PROCESS_INFORMATION& pi) {
  std::wstring cmd = quoteArg(exe);
  for (const auto& a : args) cmd += L" " + quoteArg(widen(a));
  // The supervisor opens the window (once, not after each restart).
  cmd += L" --no-open --stop-event " + quoteArg(stopName) + L" --parent " + std::to_wstring(GetCurrentProcessId());
  // Its output into this process's log: the handles stdout and stderr have now.
  HANDLE out = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(stdout)));
  HANDLE err = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(stderr)));
  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
  for (HANDLE h : {out, err})
    if (h && h != INVALID_HANDLE_VALUE) SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = nul;
  si.hStdOutput = out;
  si.hStdError = err;
  std::vector<wchar_t> line(cmd.begin(), cmd.end());
  line.push_back(L'\0');
  const BOOL ok = CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                                 nullptr, nullptr, &si, &pi);
  if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
  if (!ok) return false;
  if (job) AssignProcessToJobObject(job, pi.hProcess);
  ResumeThread(pi.hThread);
  return true;
}

void supervise(const RunOptions& o, const std::vector<std::string>& args, const std::wstring& exe) {
  const uint16_t port = static_cast<uint16_t>(o.settings.httpPort);
  const std::wstring stopName = L"Local\\HFClassifierStop-" + std::to_wstring(GetCurrentProcessId());
  const HANDLE stopEvent = CreateEventW(nullptr, TRUE, FALSE, stopName.c_str());
  // Ends the worker if this process goes, however it goes.
  const HANDLE job = CreateJobObjectW(nullptr, nullptr);
  if (job) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof(li));
  }
  std::vector<double> crashes;
  bool everReady = false;
  int rc = 0;
  while (!g_stop) {
    PROCESS_INFORMATION pi{};
    if (!startWorker(exe, args, stopName, job, pi)) {
      g_workerCode = L"(" + std::to_wstring(GetLastError()) + L")";
      std::fprintf(stderr, "cannot start %s (error %lu)\n", narrow(exe).c_str(), GetLastError());
      SendMessageW(g_window, kFailedMessage, 1, 0);
      rc = 1;
      break;
    }
    std::printf("supervisor: started the worker, process %lu\n", pi.dwProcessId);
    std::fflush(stdout);
    bool ready = false, stopping = false;
    int misses = 0;
    double lastCheck = steady(), stopAt = 0;
    for (;;) {
      if (WaitForSingleObject(pi.hProcess, 500) == WAIT_OBJECT_0) break;
      const double now = steady();
      if (g_stop && !stopping) {
        stopping = true;
        stopAt = now;
        SetEvent(stopEvent);
      }
      if (stopping) {
        if (now - stopAt > 25) TerminateProcess(pi.hProcess, 6);  // (it ends itself after 20 s)
        continue;
      }
      if (!ready) {
        if (otherInstanceAt(port)) {
          ready = true;
          lastCheck = now;
          {
            std::lock_guard<std::mutex> l(g_urlMutex);
            g_url = L"http://127.0.0.1:" + std::to_wstring(port) + L"/";
          }
          if (!everReady && o.openWindow) openWindow("http://127.0.0.1:" + std::to_string(port) + "/");
          everReady = true;
          PostMessageW(g_window, kReadyMessage, 0, 0);
        }
        continue;
      }
      // A worker whose window stops answering is hung: ended, and started again.
      if (now - lastCheck >= 10) {
        lastCheck = now;
        misses = otherInstanceAt(port) ? 0 : misses + 1;
        if (misses * 10 >= kHangSeconds) {
          std::fprintf(stderr, "supervisor: the program has not answered for %.0f s: ending it, to start it again\n", kHangSeconds);
          std::fflush(stderr);
          TerminateProcess(pi.hProcess, 0xDEAD);
        }
      }
    }
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (g_stop) break;
    // It ended by itself. A crash: the exception's code (0xC0000005...),
    // abort (3), ended by the supervisor (0xDEAD) or by its own guard (5).
    const bool crash = code >= 0xC0000000u || code == 3 || code == 5 || code == 0xDEAD;
    if (!ready && !crash) {
      // It could not start (the window's port in use, bad options, ...): say so.
      g_failureIsPort = code == static_cast<DWORD>(kExitPortBusy);
      g_failure = L"127.0.0.1:" + std::to_wstring(port);
      wchar_t c[16];
      swprintf_s(c, L"%lu", code);
      g_workerCode = c;
      SendMessageW(g_window, kFailedMessage, g_failureIsPort ? 0 : 1, 0);
      rc = static_cast<int>(code);
      break;
    }
    if (ready && code == 0) break;  // it finished (a playback with --exit): so does this
    // A crash, or ended from outside while it ran: started again.
    const double now = steady();
    crashes.push_back(now);
    while (!crashes.empty() && now - crashes.front() > kRestartWindowSeconds) crashes.erase(crashes.begin());
    if (static_cast<int>(crashes.size()) > kMaxRestarts) {
      std::fprintf(stderr, "supervisor: ended unexpectedly %d times within %.0f min: not started again\n",
                   static_cast<int>(crashes.size()), kRestartWindowSeconds / 60);
      SendMessageW(g_window, kGaveUpMessage, 0, 0);
      rc = 1;
      break;
    }
    std::fprintf(stderr, "supervisor: the program ended unexpectedly (exit code 0x%08lX): starting it again\n", code);
    std::fflush(stderr);
    PostMessageW(g_window, kRestartedMessage, 0, 0);
    for (int i = 0; i < 20 && !g_stop; ++i) Sleep(100);
  }
  if (job) CloseHandle(job);
  if (stopEvent) CloseHandle(stopEvent);
  PostMessageW(g_window, kDoneMessage, static_cast<WPARAM>(rc), 0);
}

// Output to hf_classifier.log in the data folder (there is no console), a
// new one each run; the last run's becomes hf_classifier.previous.log.
void logToFile() {
  const std::wstring path = widen(dataFile("hf_classifier.log"));
  const std::wstring previous = widen(dataFile("hf_classifier.previous.log"));
  MoveFileExW(path.c_str(), previous.c_str(), MOVEFILE_REPLACE_EXISTING);
  FILE* out = nullptr;
  if (_wfreopen_s(&out, path.c_str(), L"a", stdout) == 0) setvbuf(stdout, nullptr, _IONBF, 0);
  if (_wfreopen_s(&out, path.c_str(), L"a", stderr) == 0) setvbuf(stderr, nullptr, _IONBF, 0);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
  int argc = 0;
  LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
  std::vector<std::string> args;
  for (int i = 1; i < argc; ++i) args.push_back(narrow(wargv[i]));
  if (wargv) LocalFree(wargv);

  RunOptions o = defaultRunOptions();
  std::string err;
  bool help = false;
  const bool parsed = parseCommandLine(args, o, &err, &help);
  g_text = effectiveLanguage(o.settings) == "bg" ? &kBulgarian : &kEnglish;
  if (!parsed || help) {
    MessageBoxW(nullptr, format(g_text->badOption, widen(help ? usageText() : err)).c_str(), g_text->tip,
                help ? MB_ICONINFORMATION : MB_ICONERROR);
    return help ? 0 : 2;
  }
  if (o.report) {
    // No log of its own: the report includes the program's.
    std::string error;
    const std::string path = makeReport(o, o.reportRates, nullptr, &error);
    showReport(widen(path), widen(error));
    return path.empty() ? 1 : 0;
  }
  // The log only now, and only for the one instance that runs: a second
  // start (it opens the first one's window and exits) must not empty the
  // first one's log.
  const uint16_t port = static_cast<uint16_t>(o.settings.httpPort);
  if (port == 0 || !otherInstanceAt(port)) {
    // Through a pipe this process reads (log_capture.hpp); the file as
    // before if that cannot be set up.
    if (!startOutputCapture(dataFile("hf_classifier.log"), dataFile("hf_classifier.previous.log"))) logToFile();
    // Said before there was a log: say it again in it.
    Settings check;
    std::string bad;
    if (!loadSettings(o.settingsPath, check, &bad)) std::fprintf(stderr, "settings: %s (using defaults)\n", bad.c_str());
  }
  g_options = o;
  // Without a window opened at start, say where the program went.
  g_showBalloon = !o.openWindow;

  WNDCLASSW wc{};
  wc.lpfnWndProc = windowProc;
  wc.hInstance = instance;
  wc.lpszClassName = L"HFClassifierTray";
  wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
  RegisterClassW(&wc);
  g_window = CreateWindowW(wc.lpszClassName, L"HF Classifier", WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, instance,
                           nullptr);
  g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

  RunHooks hooks;
  hooks.ready = [](const std::string& u) {
    {
      std::lock_guard<std::mutex> l(g_urlMutex);
      g_url = widen(u);
    }
    PostMessageW(g_window, kReadyMessage, 0, 0);
  };
  hooks.failed = [](const std::string& code, const std::string& detail) {
    g_failureIsPort = code == "port_busy";
    g_failure = widen(detail);
    // Shown before the runner returns (and the program quits).
    SendMessageW(g_window, kFailedMessage, 0, 0);
  };
  // The program as a supervised worker (hf_classifier.exe beside this one);
  // in this process, as before, when that is missing, when the window has no
  // fixed port (it is how a running worker is found), or with
  // HFC_NO_SUPERVISOR set.
  const std::wstring worker = workerPath();
  if (!worker.empty() && port != 0 && !std::getenv("HFC_NO_SUPERVISOR")) {
    if (otherInstanceAt(port)) {
      // Started a second time: the first one's window (as runClassifier does).
      openWindow("http://127.0.0.1:" + std::to_string(port) + "/");
      DestroyWindow(g_window);
      stopOutputCapture();
      return 0;
    }
    // This process too: a crash of the supervisor ends the worker with it
    // (the job), and only the guard's files would tell (2026-11-29: the
    // program was gone with nothing in the log).
    installCrashGuard(dataFile("crashes"));
    g_runner = std::thread([o, args, worker] { supervise(o, args, worker); });
  } else {
    installCrashGuard(dataFile("crashes"));
    g_runner = std::thread([o, hooks] {
      const int rc = runClassifier(o, g_stop, hooks);
      PostMessageW(g_window, kDoneMessage, rc == kRunAlreadyRunning ? 0 : static_cast<WPARAM>(rc), 0);
    });
  }
  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  if (g_runner.joinable()) {
    g_stop = true;
    g_runner.join();
  }
  if (g_reporter.joinable()) g_reporter.join();
  stopOutputCapture();
  return static_cast<int>(msg.wParam);
}
