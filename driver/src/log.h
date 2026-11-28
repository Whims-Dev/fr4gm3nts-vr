#pragma once

#include <openvr_driver.h>

#include <cstdarg>
#include <cstdio>

namespace fvr {

// printf-style logging into SteamVR's vrserver.txt log (prefixed with "fragments:").
inline void Log(const char* fmt, ...)
{
    char buf[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);

    if (vr::IVRDriverLog* log = vr::VRDriverLog())
        log->Log(buf);
}

} // namespace fvr
