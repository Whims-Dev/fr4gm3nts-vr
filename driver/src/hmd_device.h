#pragma once

#include "config.h"
#include "live_settings.h"
#include "vsync_clock.h"

#include <fvr_protocol.h>
#include <openvr_driver.h>

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace fvr {

class DirectModeCompositor;
class FrameSink;
class PreviewWindow;

// The headset as SteamVR sees it. Display output goes through SteamVR's "direct mode":
// SteamVR hands each layer (game, dashboard, overlays) to DirectModeCompositor along
// with the exact head pose it was rendered at, and we compose and stream it.
class HmdDevice final
    : public vr::ITrackedDeviceServerDriver
    , public vr::IVRDisplayComponent
{
public:
    HmdDevice(const Config& config, FrameSink* sink, PreviewWindow* preview, DirectModeCompositor* directMode);

    // Which of the headset's tracking samples SteamVR rendered a frame from: the one
    // whose orientation matches `renderPose` (SteamVR gets our poses unextrapolated, so
    // one of them matches exactly). Returns its sampleTimeUs, or 0 if none is close.
    uint64_t MatchRenderPose(const vr::HmdMatrix34_t& renderPose);

    VsyncClock& Vsync() { return m_vsync; }

    // Present through SteamVR's compositor (virtual display, with reprojection) instead of
    // direct mode. Call before SteamVR activates the device. SteamVR then composites each
    // eye at the full render size, so the foveated packing keeps its extra center detail.
    void UseVirtualDisplay(vr::IVRVirtualDisplay* display);
    // Tracking timestamp of the newest headset pose given to SteamVR (0 if none yet).
    uint64_t NewestPoseTime();

    // Current per-eye projection (OpenVR raw tangents: left, right, top, bottom).
    void GetProjection(int eye, float out[4]);

    const char* Serial() const { return m_serial.c_str(); }

    // From the network session (see docs/protocol.md).
    void OnHeadsetHello(const proto::Hello& hello);
    void OnHeadsetTracking(const proto::TrackingPacket& packet);
    void OnHeadsetDisconnected();

    // Windows audio endpoint IDs SteamVR should use while this headset is active
    // (call before SteamVR activates the device).
    // Battery etc. from the headset: shown by SteamVR, the dashboard and overlays.
    void OnHeadsetStatus(const proto::HeadsetStatus& status);

    void SetAudioDevices(std::string playback, std::string recording)
    {
        m_audioPlayback = std::move(playback);
        m_audioRecording = std::move(recording);
    }
    // The same, later (Steam's audio devices were added while SteamVR runs): tells SteamVR now.
    void UpdateAudioDevices(const std::string& playback, const std::string& recording);

    // Backs the "settings" / "set <key> <value>" debug requests used by the settings panel.
    void SetLiveSettings(LiveSettings* settings) { m_liveSettings = settings; }

    // Extra lines for the "status" debug request (network state).
    void SetStatusProvider(std::function<std::string()> provider) { m_statusProvider = std::move(provider); }
    void SetStatsProvider(std::function<std::string()> provider) { m_statsProvider = std::move(provider); }
    void SetLevelsProvider(std::function<std::string()> provider) { m_levelsProvider = std::move(provider); }
    // Anything else the panel sends ("restart", "tune start", ...); returns the reply.
    void SetCommandHandler(std::function<std::string(const std::string&)> handler) { m_commandHandler = std::move(handler); }

    // ITrackedDeviceServerDriver
    vr::EVRInitError Activate(uint32_t objectId) override;
    void Deactivate() override;
    void EnterStandby() override {}
    void* GetComponent(const char* componentNameAndVersion) override;
    void DebugRequest(const char* request, char* response, uint32_t responseSize) override;
    vr::DriverPose_t GetPose() override;
    // The head's latest pose in driver space (before the panel's world transform): position
    // and rotation (w x y z), for the panel's Space rotate.
    void DriverHeadPose(float pos[3], float q[4]);

    // IVRDisplayComponent
    void GetWindowBounds(int32_t* x, int32_t* y, uint32_t* width, uint32_t* height) override;
    bool IsDisplayOnDesktop() override { return false; }
    bool IsDisplayRealDisplay() override { return false; }
    void GetRecommendedRenderTargetSize(uint32_t* width, uint32_t* height) override;
    void GetEyeOutputViewport(vr::EVREye eye, uint32_t* x, uint32_t* y, uint32_t* width, uint32_t* height) override;
    void GetProjectionRaw(vr::EVREye eye, float* left, float* right, float* top, float* bottom) override;
    vr::DistortionCoordinates_t ComputeDistortion(vr::EVREye eye, float u, float v) override;
    bool ComputeInverseDistortion(vr::HmdVector2_t* result, vr::EVREye eye, uint32_t channel, float u, float v) override;

private:
    void PoseThreadMain();
    void VsyncThreadMain();
    vr::DriverPose_t BuildPose();
    void ApplyDisplayToSteamVR();
    uint32_t ScaledRender(uint32_t size) const; // headset-recommended size x renderScale
    bool NetworkTrackingActive() const;

    Config m_config;
    FrameSink* m_sink;
    PreviewWindow* m_preview;
    DirectModeCompositor* m_directMode;
    std::string m_serial = "FRAGMENTS-HMD-001";

    uint32_t m_objectId = vr::k_unTrackedDeviceIndexInvalid;
    VsyncClock m_vsync;

    std::thread m_poseThread;
    std::thread m_vsyncThread;
    std::atomic<bool> m_running{ false };
    vr::IVRVirtualDisplay* m_virtualDisplay = nullptr; // set: virtual display instead of direct mode
    uint32_t m_compositeWidth = 0, m_compositeHeight = 0; // per eye, virtual display only

    // Recent tracking samples given to SteamVR, for MatchRenderPose: in world space (after the
    // panel's world transform), which is what the render poses are in.
    struct PoseSample
    {
        uint64_t sampleTimeUs;
        float q[4]; // w, x, y, z
        float pos[3];
    };
    static constexpr int kPoseHistory = 128;
    std::mutex m_historyMutex;
    PoseSample m_history[kPoseHistory] = {};
    int m_historyNext = 0;
    float m_lastHeadQ[4] = { 1, 0, 0, 0 }, m_lastHeadPos[3] = {}; // driver space, under m_historyMutex

    // Simulated head (driven by the preview window until the Quest sends real poses).
    std::mutex m_poseMutex;
    float m_yaw = 0.0f;
    float m_pitch = 0.0f;
    float m_pos[3] = { 0.0f, 1.6f, 0.0f };

    // Real head pose from the headset; takes over while packets keep arriving.
    std::atomic<double> m_lastNetworkPoseTime{ 0.0 };
    bool m_loggedNetworkTracking = false;

    // Display description. Starts from the config, replaced by what the headset reports.
    std::mutex m_displayMutex;
    float m_projection[2][4] = {}; // per eye: left, right, top, bottom (OpenVR tangents)
    float m_startupProjection[2][4] = {}; // what SteamVR (and games) started with
    uint32_t m_renderWidth = 0;
    uint32_t m_renderHeight = 0;
    float m_ipd = 0.064f;
    bool m_haveHeadsetDisplay = false;
    std::atomic<bool> m_displayNeedsRestart{ false }; // connected headset's display differs from what SteamVR started with

    std::function<std::string()> m_statusProvider;
    std::function<std::string()> m_statsProvider;
    std::function<std::string()> m_levelsProvider;
    std::function<std::string(const std::string&)> m_commandHandler;
    LiveSettings* m_liveSettings = nullptr;
    std::string m_audioPlayback;
    std::string m_audioRecording;
};

} // namespace fvr
