#pragma once

#include "config.h"

#include <fvr_protocol.h>

#include <openvr_driver.h>

#include <memory>
#include <mutex>
#include <string>

namespace fvr {

class FrameSink;
class AudioBridge;
class VrchatOsc;
class ControllerDevice;
class LiveSettings;
enum class Setting : int;
class DirectModeCompositor;
class HmdDevice;
class VirtualDisplay;
class NetworkServer;
class PreviewWindow;

// Entry object SteamVR talks to: owns the GPU frame sink, preview window and headset.
class DeviceProvider final : public vr::IServerTrackedDeviceProvider
{
public:
    DeviceProvider();
    ~DeviceProvider();

    vr::EVRInitError Init(vr::IVRDriverContext* driverContext) override;
    void Cleanup() override;
    const char* const* GetInterfaceVersions() override { return vr::k_InterfaceVersions; }
    void RunFrame() override;
    bool ShouldBlockStandbyMode() override { return false; }
    void EnterStandby() override {}
    void LeaveStandby() override {}

private:
    std::string m_voiceSaved; // the voice changer's text as last saved to SteamVR's settings
    proto::StreamConfig BuildStreamConfig();
    void ApplySetting(Setting s, float value);
    void LaunchSettingsApp();

    Config m_config;
    std::unique_ptr<FrameSink> m_sink;
    std::unique_ptr<PreviewWindow> m_preview;
    std::unique_ptr<DirectModeCompositor> m_directMode;
    std::unique_ptr<VirtualDisplay> m_virtualDisplay; // when presenting through SteamVR's compositor
    std::unique_ptr<HmdDevice> m_hmd;
    std::unique_ptr<ControllerDevice> m_controllers[2];
    std::unique_ptr<NetworkServer> m_network;
    std::unique_ptr<AudioBridge> m_audio;
    std::unique_ptr<VrchatOsc> m_osc;
    std::unique_ptr<LiveSettings> m_settings;

    // Eye gaze from the headset (network thread) for gaze-following foveation (render thread).
    struct Gaze
    {
        std::mutex mutex;
        float q[2][4] = {};   // per-eye gaze rotation, x y z w, head/view space
        bool valid[2] = {};
        double time = -1.0;   // VsyncClock time of the last face packet
    } m_gaze;
    float m_fovea[4] = { 0.5f, 0.5f, 0.5f, 0.5f }; // current dense-area centers (render thread only)
    bool m_foveaInit = false;
    void UpdateFoveation();

    // Automatic bitrate: back off 20% on any lost frame, creep back up after 3 s clean.
    struct AutoRate
    {
        std::mutex mutex;
        uint32_t currentMbps = 0;
        double lastLoss = -1e9, lastRaise = -1e9;
        // Frames the headset reported lost, per ~10 s window (for the panel's troubleshooting).
        uint32_t lostWindow = 0, lostRecent = 0;
        uint64_t lostTotal = 0; // since the driver started (the watch's "Dropped")
        double windowStart = 0;
    } m_autoRate;
    void OnStreamFeedback(const proto::StreamFeedback& fb);

    // "Find the best settings": raise the bitrate step by step until the headset starts
    // losing frames, to see where this Wi-Fi + PC tops out. Driven by StreamFeedback.
    struct Tune
    {
        std::mutex mutex;
        int state = 0;          // 0 idle, 1 running, 2 done, 3 failed (no headset)
        int run = 0;            // +1 per finished test, so the panel applies each result once
        int step = 0, period = 0;
        uint32_t lostInStep = 0, okInStep = 0;
        uint32_t maxOkMbps = 0, failedAtMbps = 0;
        double encodeMsSum = 0;
        int encodeSamples = 0;
        float rttMs = 0;
        uint32_t recommendedMbps = 0;
    } m_tune;
    bool TuneFeedback(const proto::StreamFeedback& fb); // true while a test owns the bitrate
    std::string HandleCommand(const std::string& cmd);
    std::string TuneLines();
    void ResetAutoRate(); // back to the full (maximum) bitrate
    void FoveaCenters(float out[4]);
    void* m_settingsApp = nullptr; // process handle
};

} // namespace fvr
