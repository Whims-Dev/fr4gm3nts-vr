#pragma once

#include <android/log.h>

#include <cstdint>
#include <ctime>

// LOGI/LOGW/LOGE also reach the PC's log (app_log.h): use them for events, not for anything that repeats
// every few seconds while all is well. LOGV is logcat only, for that periodic detail.
#define LOGI(...) ::fvr::LogLine(ANDROID_LOG_INFO, __VA_ARGS__)
#define LOGW(...) ::fvr::LogLine(ANDROID_LOG_WARN, __VA_ARGS__)
#define LOGE(...) ::fvr::LogLine(ANDROID_LOG_ERROR, __VA_ARGS__)
#define LOGV(...) __android_log_print(ANDROID_LOG_INFO, "FragmentsVR", __VA_ARGS__)

namespace fvr {

void LogLine(int prio, const char* fmt, ...) __attribute__((format(printf, 2, 3))); // app_log.cpp

// Monotonic microseconds: the headset clock used for every timestamp we send.
inline uint64_t NowUs()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000ull + static_cast<uint64_t>(ts.tv_nsec) / 1000ull;
}

} // namespace fvr
