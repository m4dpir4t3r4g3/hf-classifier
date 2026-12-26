// When the program crashes, and the supervisor's worker (Windows).
//
// A crash showed only as SDRconnect's connection lost and a program gone
// (2026-11-20: a decoder read past the end of an array; finding where took
// Windows' crash list and a rebuilt copy with symbols). Now a crash leaves,
// in the log, the exception, the module and the offset in it, and a crash
// dump (crash-YYYYMMDD-HHMMSS.dmp, the newest 5 kept, and the same lines
// in crash-YYYYMMDD-HHMMSS.txt, the newest 20) that the diagnostic
// report carries; and HFClassifier.exe, which runs the program as a worker
// process (tray_main.cpp), starts it again.
#pragma once

#include <atomic>
#include <string>

namespace hfc {

// From now on a crash (an exception nothing handles, abort(), a failed
// check of the C runtime, a pure virtual call) writes a line to stderr and a
// dump into `folder` (made if missing), and ends the process (exit code: the
// exception's, or 3). No "has stopped working" dialog holds it. Windows
// only; nothing elsewhere.
void installCrashGuard(const std::string& folder);

// The newest crash file in `folder` with this extension (".dmp": the dump;
// ".txt": what the log was told, written beside it), "" if none.
std::string newestCrashFile(const std::string& folder, const std::string& extension);

// The worker side of the supervisor: `stop` is set when the named event is
// set (the supervisor asks it to stop) or the supervisor's process (parent
// PID) ends; if the program has not ended 20 s later, it is ended. Windows
// only; nothing elsewhere.
void watchSupervisor(const std::string& stopEvent, unsigned long parentPid, std::atomic<bool>& stop);

}  // namespace hfc
