#include "device_provider.h"

#include "controller_device.h"
#include "direct_mode.h"
#include "frame_sink.h"
#include "hmd_device.h"
#include "log.h"
#include "network_server.h"
#include "preview_window.h"

namespace fvr {

DeviceProvider::DeviceProvider() = default;
DeviceProvider::~DeviceProvider() = default;

vr::EVRInitError DeviceProvider::Init(vr::IVRDriverContext* driverContext)
{
    VR_INIT_SERVER_DRIVER_CONTEXT(driverContext);

    m_config = LoadConfig();
    Log("driver starting");

    m_sink = std::make_unique<FrameSink>();
    if (!m_sink->Init(m_config))
        return vr::VRInitError_Driver_Failed;

    if (m_config.showPreviewWindow) {
        m_preview = std::make_unique<PreviewWindow>();
        if (m_preview->Start(m_config.outputWidth, m_config.outputHeight)) {
            m_sink->SetPreview(m_preview.get());
        } else {
            m_preview.reset();
        }
    }

    m_directMode = std::make_unique<DirectModeCompositor>();
    if (!m_directMode->Init(m_sink.get(), m_config.outputWidth, m_config.outputHeight))
        return vr::VRInitError_Driver_Failed;

    m_hmd = std::make_unique<HmdDevice>(m_config, m_sink.get(), m_preview.get(), m_directMode.get());
    HmdDevice* hmdForFrames = m_hmd.get();
    m_directMode->SetPoseMatcher([hmdForFrames](const vr::HmdMatrix34_t& pose) { return hmdForFrames->MatchRenderPose(pose); });
    m_directMode->SetFramePacer([hmdForFrames] { hmdForFrames->Vsync().WaitForNextVsync(); });

    // Network: discovery, the headset's control session, video out, tracking in.
    const proto::StreamConfig stream = BuildStreamConfig();
    m_directMode->SetFoveation(stream.foveation);

    NetworkServer::Callbacks cb;
    HmdDevice* hmd = m_hmd.get();
    FrameSink* sink = m_sink.get();
    cb.onHello = [this](const proto::Hello& hello) {
        m_hmd->OnHeadsetHello(hello);
        // The headset's exact lens FOV decides where each lens center sits in the image.
        const proto::StreamConfig updated = BuildStreamConfig();
        m_directMode->SetFoveation(updated.foveation);
        if (m_network)
            m_network->SetStreamConfig(updated);
    };
    cb.onKeyframeRequest = [sink] { sink->RequestKeyframe(); };
    m_controllers[0] = std::make_unique<ControllerDevice>(0, m_config);
    m_controllers[1] = std::make_unique<ControllerDevice>(1, m_config);
    ControllerDevice* left = m_controllers[0].get();
    ControllerDevice* right = m_controllers[1].get();
    cb.onTracking = [hmd, left, right](const proto::TrackingPacket& p) {
        hmd->OnHeadsetTracking(p);
        left->Update(p.controllers[0]);
        right->Update(p.controllers[1]);
    };
    cb.onDisconnect = [hmd, left, right] {
        hmd->OnHeadsetDisconnected();
        left->MarkDisconnected();
        right->MarkDisconnected();
    };

    m_network = std::make_unique<NetworkServer>();
    if (m_network->Start(stream, std::move(cb))) {
        NetworkServer* net = m_network.get();
        m_sink->SetFrameCallback([net](const EncodedFrame& f) { net->SendFrame(f); });
        m_hmd->SetStatusProvider([net] { return net->StatusLine(); });
    } else {
        Log("network unavailable; running preview-only");
        m_network.reset();
    }

    if (!vr::VRServerDriverHost()->TrackedDeviceAdded(m_hmd->Serial(), vr::TrackedDeviceClass_HMD, m_hmd.get())) {
        Log("SteamVR refused the headset device");
        return vr::VRInitError_Driver_Failed;
    }
    for (auto& c : m_controllers) {
        if (!vr::VRServerDriverHost()->TrackedDeviceAdded(c->Serial(), vr::TrackedDeviceClass_Controller, c.get()))
            Log("SteamVR refused controller %s", c->Serial());
    }
    return vr::VRInitError_None;
}

proto::StreamConfig DeviceProvider::BuildStreamConfig()
{
    proto::StreamConfig s{};
    s.width = m_config.outputWidth;
    s.height = m_config.outputHeight;
    s.codec = static_cast<uint32_t>(proto::Codec::Hevc);
    s.fps = m_config.refreshRate;
    s.bitrateBps = m_config.bitrateMbps * 1'000'000u;

    const float density = m_config.foveatedEncoding ? m_config.foveationDensity : 1.0f;
    const uint32_t eyeW = m_config.outputWidth / 2;
    const uint32_t eyeH = m_config.outputHeight;
    s.eyeDisplayWidth = (static_cast<uint32_t>(eyeW * density) + 1) & ~1u;
    s.eyeDisplayHeight = (static_cast<uint32_t>(eyeH * density) + 1) & ~1u;

    for (int eye = 0; eye < 2; ++eye) {
        // Lens center in image coordinates, from the projection's tangents
        // (left, right, top = -tan(down), bottom = tan(up)); image y runs from the top.
        float p[4];
        m_hmd->GetProjection(eye, p);
        const float centerX = -p[0] / (p[1] - p[0]);
        const float centerY = p[3] / (p[3] - p[2]);
        proto::EyeFoveation& f = s.foveation[eye];
        proto::MakeFoveationAxis(centerX, m_config.foveationCenterSize, density, &f.srcStartX, &f.srcEndX,
            &f.encStartX, &f.encEndX);
        proto::MakeFoveationAxis(centerY, m_config.foveationCenterSize, density, &f.srcStartY, &f.srcEndY,
            &f.encStartY, &f.encEndY);
    }
    Log("stream %ux%u, displayed at %ux%u per eye; left eye dense area x %.2f-%.2f -> %.2f-%.2f, y %.2f-%.2f -> %.2f-%.2f",
        s.width, s.height, s.eyeDisplayWidth, s.eyeDisplayHeight, s.foveation[0].srcStartX, s.foveation[0].srcEndX,
        s.foveation[0].encStartX, s.foveation[0].encEndX, s.foveation[0].srcStartY, s.foveation[0].srcEndY,
        s.foveation[0].encStartY, s.foveation[0].encEndY);
    return s;
}

void DeviceProvider::Cleanup()
{
    Log("driver shutting down");
    // Unhook in dependency order: encoder output -> network -> preview -> headset -> GPU.
    if (m_sink)
        m_sink->SetFrameCallback(nullptr);
    if (m_network)
        m_network->Stop();
    m_network.reset();
    if (m_sink)
        m_sink->SetPreview(nullptr);
    if (m_preview)
        m_preview->Stop();
    m_hmd.reset();
    m_controllers[0].reset();
    m_controllers[1].reset();
    m_preview.reset();
    if (m_directMode)
        m_directMode->Shutdown();
    m_directMode.reset();
    if (m_sink)
        m_sink->Shutdown();
    m_sink.reset();
    VR_CLEANUP_SERVER_DRIVER_CONTEXT();
}

void DeviceProvider::RunFrame()
{
    vr::VREvent_t event;
    while (vr::VRServerDriverHost()->PollNextEvent(&event, sizeof(event))) {
        if (event.eventType == vr::VREvent_Input_HapticVibration && m_network) {
            const vr::VREvent_HapticVibration_t& h = event.data.hapticVibration;
            for (auto& c : m_controllers) {
                if (c && c->OwnsHaptic(h.componentHandle))
                    m_network->SendHaptic(c->Hand(), h.fDurationSeconds, h.fFrequency, h.fAmplitude);
            }
        }
    }
}

} // namespace fvr
