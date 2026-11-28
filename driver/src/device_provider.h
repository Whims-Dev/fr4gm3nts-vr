#pragma once

#include "config.h"

#include <fvr_protocol.h>

#include <openvr_driver.h>

#include <memory>

namespace fvr {

class FrameSink;
class ControllerDevice;
class DirectModeCompositor;
class HmdDevice;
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
    proto::StreamConfig BuildStreamConfig();

    Config m_config;
    std::unique_ptr<FrameSink> m_sink;
    std::unique_ptr<PreviewWindow> m_preview;
    std::unique_ptr<DirectModeCompositor> m_directMode;
    std::unique_ptr<HmdDevice> m_hmd;
    std::unique_ptr<ControllerDevice> m_controllers[2];
    std::unique_ptr<NetworkServer> m_network;
};

} // namespace fvr
