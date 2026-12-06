#pragma once

#include <cstdarg>
#include <cstdio>

#ifndef FVR_LOG_CONSOLE
#include <openvr_driver.h>
#endif

namespace fvr {

#ifdef FVR_LOG_CONSOLE
// Standalone tools that share driver code (fvr_enctest) set this to receive the lines.
inline void (*g_logSink)(const char* line) = nullptr;
#endif

// printf-style logging into SteamVR's vrserver.txt log (prefixed with "fragments:").
inline void Log(const char* fmt, ...)
{
    char buf[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);

#ifdef FVR_LOG_CONSOLE
    if (g_logSink)
        g_logSink(buf);
    else
        printf("%s\n", buf);
#else
    if (vr::IVRDriverLog* log = vr::VRDriverLog())
        log->Log(buf);
#endif
}

} // namespace fvr
