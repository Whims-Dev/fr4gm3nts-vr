#pragma once

#include <android/log.h>

#include <cstdint>
#include <ctime>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "FragmentsVR", __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, "FragmentsVR", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "FragmentsVR", __VA_ARGS__)

namespace fvr {

// Monotonic microseconds: the headset clock used for every timestamp we send.
inline uint64_t NowUs()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000ull + static_cast<uint64_t>(ts.tv_nsec) / 1000ull;
}

} // namespace fvr
