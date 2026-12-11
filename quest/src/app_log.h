#pragma once

// The app's log: every LOGI/LOGW/LOGE line goes to logcat as before, and also into
//  - a short in-memory list the network thread sends to the PC (proto::ControlType::HeadsetLog),
//    so headset problems show up in the PC's vrserver.txt;
//  - <dir>/log.txt, so after a crash the next start can send the last lines before it.
// Cheap enough for any thread: a format, a logcat write and an unsynced file append per line.

#include <cstdint>
#include <string>
#include <vector>

namespace fvr {

struct LogEntry
{
    uint64_t seq = 0;    // increases by one per line
    uint64_t timeUs = 0; // NowUs() when logged; 0 = from the previous run
    uint8_t level = 1;   // 1 info, 2 warning, 3 error
    uint8_t flags = 0;   // proto::HeadsetLogFlags
    std::string text;
};

// Call once at start, before anything else logs much: opens <dir>/log.txt (the old one becomes
// log.prev.txt) and, if the last run didn't end cleanly, queues its last lines (flag PreviousRun).
void LogInit(const char* dir);

// The app is leaving normally (or handing itself to the installer): the next start won't report
// this run as a crash.
void LogCleanExit(const char* why);

// Newest line's seq (0 = none yet); cheap, for checking whether anything new arrived.
uint64_t LogLastSeq();

// Lines with seq > afterSeq that are still kept (oldest first, at most max) appended to out.
void LogTake(uint64_t afterSeq, size_t max, std::vector<LogEntry>* out);

} // namespace fvr
