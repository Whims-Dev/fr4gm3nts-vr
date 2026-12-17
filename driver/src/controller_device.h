#pragma once

#include "config.h"
#include "live_settings.h"

#include <fvr_protocol.h>
#include <openvr_driver.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <string>

namespace fvr {

// One Quest Pro controller as SteamVR sees it. It uses SteamVR's own Oculus Touch
// input profile and Quest Pro render model, so games treat it exactly like a Touch
// controller (existing bindings, button prompts, controller model).
class ControllerDevice final : public vr::ITrackedDeviceServerDriver
{
public:
    ControllerDevice(int hand, const Config& config, const LiveSettings* settings); // 0 left, 1 right

    const char* Serial() const { return m_serial.c_str(); }
    int Hand() const { return m_hand; }

    // Latest state from the headset (network thread).
    void Update(const proto::ControllerState& state);
    void MarkDisconnected();
    // 0..1 from the headset (when it can read it; < 0 = unknown): shown by SteamVR and overlays.
    void SetBattery(float level);

    // True if `handle` is this controller's vibration output.
    bool OwnsHaptic(vr::VRInputComponentHandle_t handle) const { return handle == m_haptic; }

    // ITrackedDeviceServerDriver
    vr::EVRInitError Activate(uint32_t objectId) override;
    void Deactivate() override;
    void EnterStandby() override {}
    void* GetComponent(const char*) override { return nullptr; }
    void DebugRequest(const char*, char* response, uint32_t size) override
    {
        if (size)
            response[0] = '\0';
    }
    vr::DriverPose_t GetPose() override
    {
        std::lock_guard l(m_poseMutex);
        return m_lastPose;
    }
    // The controller's latest pose in driver space (before the panel's world transform), as
    // SteamVR shows the device: position and rotation (w x y z). False when not tracked.
    bool DevicePose(float pos[3], float q[4]) const;

private:
    enum Bool { TriggerTouch, GripTouch, StickClick, StickTouch, AClick, ATouch, BClick, BTouch, SystemClick, SystemTouch, ThumbrestTouch, BoolCount };
    enum Scalar { Trigger, Grip, StickX, StickY, ScalarCount };

    int m_hand;
    Config m_config;
    const LiveSettings* m_settings;
    std::string m_serial;
    uint32_t m_objectId = vr::k_unTrackedDeviceIndexInvalid;
    vr::VRInputComponentHandle_t m_bools[BoolCount] = {};
    vr::VRInputComponentHandle_t m_scalars[ScalarCount] = {};
    vr::VRInputComponentHandle_t m_haptic = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t m_skeleton = vr::k_ulInvalidInputComponentHandle;
    float m_curl[5] = {}; // smoothed finger curls (thumb, index, middle, ring, pinky)

    void UpdateSkeleton(const proto::ControllerState& s);
    vr::DriverPose_t m_lastPose{};
    mutable std::mutex m_poseMutex; // m_lastPose: written by the network thread, read by the panel's requests
    std::atomic<bool> m_connected{ false };
    std::atomic<float> m_grip{ 0.0f };    // latest squeeze, for the settings panel (grab to move)
    std::atomic<float> m_trigger{ 0.0f }; // latest trigger, for the panel's wrist watch buttons
    std::atomic<float> m_stickX{ 0.0f }, m_stickY{ 0.0f }; // for moving the panel's floating panels
    std::atomic<uint32_t> m_buttons{ 0 };                  // proto::Button* bits
    // Inputs the settings panel is using right now (its floating panels, wrist watch):
    // hidden from games until these times. [0] stick, [1] trigger, [2] grip, [3] buttons.
    std::atomic<std::chrono::steady_clock::time_point> m_heldUntil[4] = {};
    bool Held(int i) const { return std::chrono::steady_clock::now() < m_heldUntil[i].load(); }

public:
    float GripValue() const { return m_connected ? m_grip.load() : 0.0f; }
    float TriggerValue() const { return m_connected ? m_trigger.load() : 0.0f; }
    float StickXValue() const { return m_connected ? m_stickX.load() : 0.0f; }
    float StickYValue() const { return m_connected ? m_stickY.load() : 0.0f; }
    uint32_t ButtonBits() const { return m_connected ? m_buttons.load() : 0u; }
    // Hide parts of this controller from games for a moment, while the settings panel uses
    // them: mask bits 1 stick, 2 trigger, 4 grip, 8 buttons (A/B/X/Y, stick click/touch; never
    // the system button). Renewed while in use; lapses by itself if the panel stops asking.
    void Hold(uint32_t mask, int milliseconds = 300)
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::clamp(milliseconds, 0, 2000));
        for (int i = 0; i < 4; ++i)
            if (mask & (1u << i))
                m_heldUntil[i] = until;
    }
};

} // namespace fvr
