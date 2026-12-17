#include "vsync_clock.h"

#include <windows.h>

#include <cmath>

namespace fvr {

namespace {

double QpcFrequency()
{
    static const double freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return static_cast<double>(f.QuadPart);
    }();
    return freq;
}

// Sleeps until an absolute QPC time with sub-millisecond accuracy: a high-resolution
// waitable timer gets us close, then a short spin covers the last ~0.5 ms.
void SleepUntil(double target)
{
    thread_local HANDLE timer = CreateWaitableTimerExW(
        nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);

    const double spinMargin = 0.0005;
    double remaining = target - VsyncClock::Now();
    if (timer && remaining > spinMargin) {
        LARGE_INTEGER due;
        due.QuadPart = -static_cast<LONGLONG>((remaining - spinMargin) * 1e7); // relative, 100ns units
        if (SetWaitableTimerEx(timer, &due, 0, nullptr, nullptr, nullptr, 0))
            WaitForSingleObject(timer, INFINITE);
    }
    while (VsyncClock::Now() < target)
        YieldProcessor();
}

} // namespace

double VsyncClock::Now()
{
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) / QpcFrequency();
}

void VsyncClock::Start(double hz)
{
    m_period = 1.0 / (hz > 1.0 ? hz : 90.0);
    m_start = Now();
}

void VsyncClock::Query(float* secondsSinceLastVsync, uint64_t* frameCounter) const
{
    const double elapsed = Now() - m_start;
    const double frames = std::floor(elapsed / m_period);
    if (secondsSinceLastVsync)
        *secondsSinceLastVsync = static_cast<float>(elapsed - frames * m_period);
    if (frameCounter)
        *frameCounter = static_cast<uint64_t>(frames);
}

double VsyncClock::NextVsyncTime() const
{
    const double elapsed = Now() - m_start;
    return m_start + (std::floor(elapsed / m_period) + 1.0) * m_period;
}

void VsyncClock::WaitForNextVsync() const
{
    SleepUntil(NextVsyncTime());
}

} // namespace fvr
