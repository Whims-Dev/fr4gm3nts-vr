#pragma once

#include <cstdint>

namespace fvr {

// A simulated display refresh. There is no physical panel on the PC, so SteamVR's
// compositor paces itself against this clock. Once the headset is streaming, its
// real vsync timing will be used to nudge this clock into phase with the panel.
class VsyncClock
{
public:
    void Start(double hz);

    double PeriodSeconds() const { return m_period; }

    // Seconds elapsed since the most recent simulated vsync, and how many have happened.
    void Query(float* secondsSinceLastVsync, uint64_t* frameCounter) const;

    // Absolute time (seconds, QPC-based) of the next vsync after now.
    double NextVsyncTime() const;

    // Blocks the calling thread until the next simulated vsync.
    void WaitForNextVsync() const;

    static double Now();

private:
    double m_start = 0.0;
    double m_period = 1.0 / 90.0;
};

} // namespace fvr
