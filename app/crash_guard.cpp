#include "crash_guard.hpp"

#include <algorithm>
#include <filesystem>
#include <vector>

#include "hfc/file.hpp"

#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <exception>
#include <thread>
#endif

namespace hfc {

namespace {
constexpr std::size_t kKeepDumps = 5;
constexpr std::size_t kKeepTexts = 20;
}

std::string newestCrashFile(const std::string& folder, const std::string& extension) {
  std::error_code ec;
  std::string best;
  std::filesystem::file_time_type bestTime{};
  for (std::filesystem::directory_iterator it(std::filesystem::u8path(folder), ec), end; !ec && it != end; it.increment(ec)) {
    const std::string name = it->path().filename().u8string();
    if (name.rfind("crash-", 0) != 0 || it->path().extension().u8string() != extension) continue;
    const auto t = it->last_write_time(ec);
    if (best.empty() || t > bestTime) best = it->path().u8string(), bestTime = t;
  }
  return best;
}

#ifdef _WIN32

namespace {

// Static storage: nothing is allocated while handling a crash.
wchar_t g_folder[MAX_PATH] = {};
wchar_t g_stamp[32] = {};  // this crash's time, for its files' names
HANDLE g_text = INVALID_HANDLE_VALUE;  // crash-<stamp>.txt
volatile LONG g_inside = 0;

// To the log and to the crash's text file: the log goes through a pipe that
// the crashing process may itself be reading (HFClassifier.exe), so the
// lines would be lost with it.
void writeLine(const char* s) {
  std::fputs(s, stderr);
  std::fflush(stderr);
  if (g_text != INVALID_HANDLE_VALUE) {
    DWORD done = 0;
    WriteFile(g_text, s, static_cast<DWORD>(std::strlen(s)), &done, nullptr);
  }
}

void openText() {
  if (!g_folder[0]) return;
  CreateDirectoryW(g_folder, nullptr);
  SYSTEMTIME st;
  GetLocalTime(&st);
  swprintf_s(g_stamp, L"%04u%02u%02u-%02u%02u%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  wchar_t path[MAX_PATH];
  swprintf_s(path, L"%s\\crash-%s.txt", g_folder, g_stamp);
  g_text = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  char line[160];
  wchar_t exe[MAX_PATH] = L"?";
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  const wchar_t* base = std::wcsrchr(exe, L'\\');
  std::snprintf(line, sizeof line, "CRASH: %04u-%02u-%02u %02u:%02u:%02u in %ls (process %lu)\n", st.wYear, st.wMonth, st.wDay,
                st.wHour, st.wMinute, st.wSecond, base ? base + 1 : exe, GetCurrentProcessId());
  writeLine(line);
}

// "exception 0xC0000005 at hfc_core+0x1234": what the log needs to find the
// place (with the build's symbols).
void describe(EXCEPTION_POINTERS* ep, DWORD thread) {
  char line[640];
  if (!ep || !ep->ExceptionRecord) {
    std::snprintf(line, sizeof line, "CRASH: the program stopped itself (abort or a failed check), thread %lu\n", thread);
    writeLine(line);
    return;
  }
  const EXCEPTION_RECORD* r = ep->ExceptionRecord;
  char name[MAX_PATH] = "?";
  unsigned long long offset = 0;
  HMODULE mod = nullptr;
  if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         static_cast<LPCSTR>(r->ExceptionAddress), &mod)) {
    char full[MAX_PATH];
    if (GetModuleFileNameA(mod, full, MAX_PATH)) {
      const char* base = std::strrchr(full, '\\');
      strncpy_s(name, base ? base + 1 : full, _TRUNCATE);
    }
    offset = reinterpret_cast<unsigned long long>(r->ExceptionAddress) - reinterpret_cast<unsigned long long>(mod);
  }
  std::snprintf(line, sizeof line, "CRASH: exception 0x%08lX at %s+0x%llX, thread %lu\n", r->ExceptionCode, name, offset, thread);
  writeLine(line);
  if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2) {
    std::snprintf(line, sizeof line, "CRASH: %s address 0x%llX\n",
                  r->ExceptionInformation[0] == 0 ? "reading" : r->ExceptionInformation[0] == 1 ? "writing" : "executing",
                  static_cast<unsigned long long>(r->ExceptionInformation[1]));
    writeLine(line);
  }
}

struct DumpJob {
  EXCEPTION_POINTERS* ep;
  DWORD thread;
};

void writeDump(const DumpJob& job) {
  if (!g_folder[0]) return;
  CreateDirectoryW(g_folder, nullptr);
  wchar_t path[MAX_PATH];
  swprintf_s(path, L"%s\\crash-%s.dmp", g_folder, g_stamp);
  const HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) return;
  MINIDUMP_EXCEPTION_INFORMATION mei{job.thread, job.ep, FALSE};
  const auto type = static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules |
                                               MiniDumpWithIndirectlyReferencedMemory);
  const BOOL ok = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), f, type, job.ep ? &mei : nullptr, nullptr, nullptr);
  CloseHandle(f);
  char line[MAX_PATH * 3 + 64];
  std::snprintf(line, sizeof line, ok ? "CRASH: dump written: %ls\n" : "CRASH: no dump (%ls)\n", path);
  writeLine(line);
}

DWORD WINAPI dumpThread(LPVOID p) {
  writeDump(*static_cast<const DumpJob*>(p));
  return 0;
}

void handle(EXCEPTION_POINTERS* ep) {
  if (InterlockedExchange(&g_inside, 1)) return;  // once (a crash while handling one)
  const DWORD thread = GetCurrentThreadId();
  openText();
  describe(ep, thread);
  // From a thread of its own: the crashing thread may have no stack left
  // (a stack overflow).
  DumpJob job{ep, thread};
  if (const HANDLE t = CreateThread(nullptr, 0, dumpThread, &job, 0, nullptr)) {
    WaitForSingleObject(t, 30000);
    CloseHandle(t);
  } else {
    writeDump(job);
  }
  if (g_text != INVALID_HANDLE_VALUE) {
    CloseHandle(g_text);
    g_text = INVALID_HANDLE_VALUE;
  }
}

LONG WINAPI onException(EXCEPTION_POINTERS* ep) {
  handle(ep);
  return EXCEPTION_EXECUTE_HANDLER;  // the process ends, with the exception's code
}

void onAbort(int) {
  handle(nullptr);
  _exit(3);
}

void onInvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, uintptr_t) {
  handle(nullptr);
  _exit(3);
}

void onPurecall() {
  handle(nullptr);
  _exit(3);
}

void onTerminate() {
  handle(nullptr);
  _exit(3);
}

}  // namespace

void installCrashGuard(const std::string& folder) {
  wcsncpy_s(g_folder, widen(folder).c_str(), _TRUNCATE);
  // The newest kKeepDumps - 1 dumps kept, so that with the next there are
  // kKeepDumps (and the newest kKeepTexts descriptions, which are small).
  std::error_code ec;
  std::vector<std::filesystem::path> dumps, texts;
  for (std::filesystem::directory_iterator it(std::filesystem::u8path(folder), ec), end; !ec && it != end; it.increment(ec)) {
    const std::string name = it->path().filename().u8string();
    if (name.rfind("crash-", 0) != 0) continue;
    if (it->path().extension() == ".dmp") dumps.push_back(it->path());
    if (it->path().extension() == ".txt") texts.push_back(it->path());
  }
  std::sort(dumps.begin(), dumps.end());  // the names sort by time
  std::sort(texts.begin(), texts.end());
  while (dumps.size() >= kKeepDumps) {
    std::filesystem::remove(dumps.front(), ec);
    dumps.erase(dumps.begin());
  }
  while (texts.size() >= kKeepTexts) {
    std::filesystem::remove(texts.front(), ec);
    texts.erase(texts.begin());
  }
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  SetUnhandledExceptionFilter(onException);
  std::signal(SIGABRT, onAbort);
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
  _set_invalid_parameter_handler(onInvalidParameter);
  _set_purecall_handler(onPurecall);
  std::set_terminate(onTerminate);
}

void watchSupervisor(const std::string& stopEvent, unsigned long parentPid, std::atomic<bool>& stop) {
  const HANDLE ev = stopEvent.empty() ? nullptr : OpenEventW(SYNCHRONIZE, FALSE, widen(stopEvent).c_str());
  const HANDLE parent = parentPid ? OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(parentPid)) : nullptr;
  if (!ev && !parent) return;
  std::thread([ev, parent, &stop] {
    HANDLE hs[2];
    DWORD n = 0;
    if (ev) hs[n++] = ev;
    if (parent) hs[n++] = parent;
    const DWORD r = WaitForMultipleObjects(n, hs, FALSE, INFINITE);
    std::fprintf(stderr, "%s: stopping\n", ev && r == WAIT_OBJECT_0 ? "asked to stop" : "HFClassifier.exe has ended");
    std::fflush(stderr);
    stop = true;
    // A stop that hangs: ended (the process exits sooner when it stops).
    Sleep(20000);
    std::fputs("the program did not stop within 20 s of being asked: ending it\n", stderr);
    std::fflush(stderr);
    ExitProcess(5);
  }).detach();
}

#else

void installCrashGuard(const std::string&) {}
void watchSupervisor(const std::string&, unsigned long, std::atomic<bool>&) {}

#endif

}  // namespace hfc
