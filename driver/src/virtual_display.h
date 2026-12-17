#pragma once

#include <openvr_driver.h>

#include <atomic>
#include <cstdint>
#include <functional>

namespace fvr {

class DirectModeCompositor;
class VsyncClock;

// SteamVR's "virtual display" path, for wireless headsets: instead of handing us each
// game's layers (direct mode), SteamVR's own compositor combines them every refresh,
// reprojecting the last frame when a game is late (and offering Motion Smoothing), and
// presents one finished side-by-side backbuffer. We pack and encode that like a layer.
class VirtualDisplay final : public vr::IVRVirtualDisplay
{
public:
    // `poseTime`: tracking timestamp of the newest headset pose, the one SteamVR's
    // compositor reprojects each frame to (our poses carry no extra prediction).
    VirtualDisplay(DirectModeCompositor* compositor, const VsyncClock* vsync, std::function<uint64_t()> poseTime);

    // IVRVirtualDisplay
    void Present(const vr::PresentInfo_t* info, uint32_t infoSize) override;
    void WaitForPresent() override;
    bool GetTimeSinceLastVsync(float* secondsSinceLastVsync, uint64_t* frameCounter) override;

private:
    DirectModeCompositor* m_compositor;
    const VsyncClock* m_vsync;
    std::function<uint64_t()> m_poseTime;
    // The newest headset pose when SteamVR started composing the frame: WaitForPresent
    // returning is where its next frame begins, and the pose it reprojects to is the newest
    // one at that point. Poses arriving while it composes are newer than the frame's.
    std::atomic<uint64_t> m_framePoseTime{ 0 };
    // Stats, logged every ~10 s (present thread only).
    uint64_t m_presents = 0, m_newerAtPresent = 0;
    double m_windowStart = 0, m_lastPresent = 0, m_worstGap = 0, m_worstPresent = 0;
};

} // namespace fvr
