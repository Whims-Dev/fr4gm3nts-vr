#include "virtual_display.h"

#include "direct_mode.h"
#include "log.h"
#include "vsync_clock.h"

#include <algorithm>

namespace fvr {

VirtualDisplay::VirtualDisplay(DirectModeCompositor* compositor, const VsyncClock* vsync, std::function<uint64_t()> poseTime)
    : m_compositor(compositor), m_vsync(vsync), m_poseTime(std::move(poseTime))
{
}

void VirtualDisplay::Present(const vr::PresentInfo_t* info, uint32_t infoSize)
{
    if (!info || infoSize < sizeof(vr::PresentInfo_t) || !info->backbufferTextureHandle)
        return;
    const double start = VsyncClock::Now();
    const uint64_t newest = m_poseTime ? m_poseTime() : 0;
    uint64_t framePose = m_framePoseTime.load();
    if (framePose == 0)
        framePose = newest; // first frame
    if (newest != framePose)
        ++m_newerAtPresent;
    m_compositor->PresentComposited(info->backbufferTextureHandle, framePose);
    const double end = VsyncClock::Now();

    if (m_lastPresent > 0)
        m_worstGap = std::max(m_worstGap, start - m_lastPresent);
    m_lastPresent = start;
    m_worstPresent = std::max(m_worstPresent, end - start);
    if (m_windowStart == 0)
        m_windowStart = start;
    if (++m_presents % 900 == 0) {
        Log("virtual display: %.1f presents/s over the last %.0f s; worst case %.1f ms to take a frame, %.1f ms between frames; "
            "%llu frames had a newer pose by handover",
            900.0 / (end - m_windowStart), end - m_windowStart, m_worstPresent * 1e3, m_worstGap * 1e3,
            static_cast<unsigned long long>(m_newerAtPresent));
        m_newerAtPresent = 0;
        m_windowStart = end;
        m_worstGap = m_worstPresent = 0;
    }
}

void VirtualDisplay::WaitForPresent()
{
    // A real display would now scan the frame out at the next refresh.
    m_vsync->WaitForNextVsync();
    // SteamVR starts its next frame now, from the newest pose.
    if (m_poseTime)
        m_framePoseTime = m_poseTime();
}

bool VirtualDisplay::GetTimeSinceLastVsync(float* secondsSinceLastVsync, uint64_t* frameCounter)
{
    m_vsync->Query(secondsSinceLastVsync, frameCounter);
    return true;
}

} // namespace fvr
