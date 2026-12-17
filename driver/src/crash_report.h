#pragma once

// Crash reports for the driver, saved where the panel's Debug page lists them:
// Documents\FragmentsVR\Crash reports\<date time> SteamVR driver.dmp + .txt.
//
// - A crash in our own code (driver_fragments.dll) is caught the moment it happens, even if
//   SteamVR's own crash handling would swallow it (a vectored handler: it only writes the report
//   and lets everything else carry on as before).
// - Any other crash that reaches Windows' unhandled-exception filter in vrserver is caught too.
// - SteamVR ending without our Cleanup (killed, or a crash nothing caught: 2026-12-09 16:04 it
//   just vanished) is noticed on the next start: a report with the end of SteamVR's previous log.
//   It says which way it ended: vrserver quitting on its own (Windows' exit runs our DllMain, which
//   saves the stack of whoever called it to %LOCALAPPDATA%\FragmentsVR\last_exit.txt), the PC
//   restarting, or neither (killed from outside: nothing in the process runs).
//
// The .txt has what happened, where, and our last log lines (kept in memory as they're logged).

namespace fvr {

void InstallCrashRecorder();   // once, early in Init
void MarkCleanShutdown();      // from Cleanup: this session ended normally
void RememberLogLine(const char* line); // log.h calls it for every line

} // namespace fvr
