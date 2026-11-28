#include "device_provider.h"

#include "audio_bridge.h"
#include "controller_device.h"
#include "direct_mode.h"
#include "frame_sink.h"
#include "hmd_device.h"
#include "live_settings.h"
#include "log.h"
#include "network_server.h"
#include "preview_window.h"
#include "vrchat_osc.h"
#include "vsync_clock.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>

namespace fvr {

DeviceProvider::DeviceProvider() = default;
DeviceProvider::~DeviceProvider() = default;

vr::EVRInitError DeviceProvider::Init(vr::IVRDriverContext* driverContext)
{
    VR_INIT_SERVER_DRIVER_CONTEXT(driverContext);

    m_config = LoadConfig();
    m_settings = std::make_unique<LiveSettings>();
    m_settings->Load();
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
    UpdateFoveation();

    NetworkServer::Callbacks cb;
    HmdDevice* hmd = m_hmd.get();
    FrameSink* sink = m_sink.get();
    cb.onHello = [this](const proto::Hello& hello) {
        m_hmd->OnHeadsetHello(hello);
        // The headset's exact lens FOV decides where each lens center sits in the image.
        const proto::StreamConfig updated = BuildStreamConfig();
        UpdateFoveation();
        if (m_network)
            m_network->SetStreamConfig(updated);
    };
    cb.onKeyframeRequest = [sink] { sink->RequestKeyframe(); };
    m_controllers[0] = std::make_unique<ControllerDevice>(0, m_config, m_settings.get());
    m_controllers[1] = std::make_unique<ControllerDevice>(1, m_config, m_settings.get());
    ControllerDevice* left = m_controllers[0].get();
    ControllerDevice* right = m_controllers[1].get();
    cb.onTracking = [hmd, left, right](const proto::TrackingPacket& p) {
        hmd->OnHeadsetTracking(p);
        left->Update(p.controllers[0]);
        right->Update(p.controllers[1]);
    };
    cb.onMic = [this](const proto::AudioPacketHeader& h, const int16_t* samples) {
        if (m_audio)
            m_audio->OnMicPacket(h, samples);
    };
    cb.onFace = [this](const proto::FacePacket& f) {
        {
            std::lock_guard l(m_gaze.mutex);
            for (int eye = 0; eye < 2; ++eye) {
                m_gaze.valid[eye] = (f.flags & (eye == 0 ? proto::FaceGazeLeftValid : proto::FaceGazeRightValid)) != 0;
                std::memcpy(m_gaze.q[eye], f.gaze[eye], sizeof(m_gaze.q[eye]));
            }
            m_gaze.time = VsyncClock::Now();
        }
        if (m_osc)
            m_osc->OnFace(f);
    };
    cb.onStatus = [hmd](const proto::HeadsetStatus& s) { hmd->OnHeadsetStatus(s); };
    cb.onDisconnect = [hmd, left, right] {
        hmd->OnHeadsetDisconnected();
        left->MarkDisconnected();
        right->MarkDisconnected();
    };

    m_network = std::make_unique<NetworkServer>();
    if (m_network->Start(stream, std::move(cb))) {
        NetworkServer* net = m_network.get();
        m_sink->SetFrameCallback([net](const EncodedFrame& f) { net->SendFrame(f); });

        // Sound both ways through Steam's virtual audio devices; SteamVR switches to them
        // while it runs because the headset names them as its own.
        m_audio = std::make_unique<AudioBridge>();
        m_audio->Start([net](const uint8_t* packet, size_t size) { net->SendAudio(packet, size); });
        m_hmd->SetAudioDevices(m_audio->PlaybackDeviceId(), m_audio->RecordingDeviceId());

        // Eye + face tracking to VRChat over OSC, on this PC (no network or firewall involved).
        m_osc = std::make_unique<VrchatOsc>();
        m_osc->Start();

        AudioBridge* audio = m_audio.get();
        VrchatOsc* osc = m_osc.get();
        m_hmd->SetLevelsProvider([audio] { return audio->LevelLines(); });
        m_hmd->SetStatsProvider([net, audio, osc] { return net->StatsLines() + audio->StatsLines() + osc->StatsLines(); });
        m_hmd->SetStatusProvider([net, audio, osc] {
            return net->StatusLine() + "\n" + audio->StatusLine() + "\n" + osc->StatusLine();
        });
    } else {
        Log("network unavailable; running preview-only");
        m_network.reset();
    }

    // Settings panel: changes made there arrive through the headset's debug channel and
    // are applied here; push every live setting once now so everything starts in sync.
    m_hmd->SetLiveSettings(m_settings.get());
    m_settings->AddListener([this](Setting s, float v) { ApplySetting(s, v); });
    for (int i = 0; i < static_cast<int>(Setting::Count); ++i)
        ApplySetting(static_cast<Setting>(i), m_settings->Get(static_cast<Setting>(i)));
    LaunchSettingsApp();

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

void DeviceProvider::ApplySetting(Setting s, float v)
{
    switch (s) {
    case Setting::MicGainDb:
        if (m_audio)
            m_audio->SetMicGain(std::pow(10.0f, v / 20.0f));
        break;
    case Setting::GameVolume:
        if (m_audio)
            m_audio->SetGameVolume(v / 100.0f);
        break;
    case Setting::BitrateMbps:
        m_sink->SetBitrate(static_cast<uint32_t>(v) * 1'000'000u);
        break;
    case Setting::Sharpening:
    case Setting::LocalDimming:
    case Setting::Gamma:
    case Setting::Brightness:
    case Setting::Contrast:
    case Setting::Saturation:
    case Setting::ShowFovea:
        if (m_network) { // the headset gets all of its settings in one message
            proto::HeadsetSettings hs{};
            hs.sharpening = m_settings->Get(Setting::Sharpening);
            hs.gamma = m_settings->Get(Setting::Gamma);
            hs.brightness = m_settings->Get(Setting::Brightness);
            hs.contrast = m_settings->Get(Setting::Contrast);
            hs.saturation = m_settings->Get(Setting::Saturation);
            hs.localDimming = static_cast<uint32_t>(m_settings->Get(Setting::LocalDimming));
            hs.debugFlags = m_settings->Get(Setting::ShowFovea) > 0.5f ? proto::DebugShowFovea : 0;
            m_network->SetHeadsetSettings(hs);
        }
        break;
    case Setting::VrchatFaceOsc:
        if (m_osc)
            m_osc->SetEnabled(v > 0.5f);
        break;
    case Setting::VrchatOscPort:
        if (m_osc)
            m_osc->SetPort(static_cast<uint16_t>(v));
        break;
    default:
        break; // controller offsets are read live; the rest apply after a restart
    }
}

namespace {
void ModuleAnchor() {} // any address inside this DLL, to find the DLL's own folder
}

// The settings panel (fvr_settings.exe, next to this DLL) runs alongside SteamVR and
// adds the FragmentsVR tab to the dashboard. It closes itself when SteamVR exits.
void DeviceProvider::LaunchSettingsApp()
{
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&ModuleAnchor), &self);
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(self, buf, MAX_PATH);
    const std::filesystem::path exe = std::filesystem::path(buf).parent_path() / L"fvr_settings.exe";
    if (!std::filesystem::exists(exe)) {
        Log("settings panel not found (%s)", exe.string().c_str());
        return;
    }
    std::wstring cmd = L"\"" + exe.wstring() + L"\"";
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS,
            nullptr, exe.parent_path().c_str(), &si, &pi)) {
        CloseHandle(pi.hThread);
        m_settingsApp = pi.hProcess;
        Log("settings panel started");
    } else {
        Log("couldn't start the settings panel (%lu)", GetLastError());
    }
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

    s.foveationSize = m_config.foveationCenterSize;
    s.foveationDensity = density;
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

void DeviceProvider::UpdateFoveation()
{
    const float density = m_config.foveatedEncoding ? m_config.foveationDensity : 1.0f;
    m_directMode->SetFoveation(m_config.foveationCenterSize, density, [this](float c[4]) { FoveaCenters(c); });
}

// Where each eye's sharp area should be this frame (render thread). Follows the eyes when
// eye tracking is on and fresh, otherwise sits on the lens centers. It doesn't drift with
// every small eye movement: shifting the packing moves every pixel of the encoded video,
// which defeats the encoder's frame-to-frame prediction. Instead it stays put while you
// look inside the sharp area and jumps (one frame, like a scene cut) when you look away.
void DeviceProvider::FoveaCenters(float out[4])
{
    float proj[2][4];
    float lens[2][2];
    for (int eye = 0; eye < 2; ++eye) {
        // Tangents (left, right, down, up) as SetDisplayProjectionRaw got them.
        m_hmd->GetProjection(eye, proj[eye]);
        const float* p = proj[eye];
        lens[eye][0] = -p[0] / (p[1] - p[0]);
        lens[eye][1] = p[3] / (p[3] - p[2]);
    }
    float q[2][4];
    bool valid[2];
    double age;
    {
        std::lock_guard l(m_gaze.mutex);
        std::memcpy(q, m_gaze.q, sizeof(q));
        valid[0] = m_gaze.valid[0];
        valid[1] = m_gaze.valid[1];
        age = m_gaze.time < 0 ? 1e9 : VsyncClock::Now() - m_gaze.time;
    }
    const bool follow = m_settings->Get(Setting::FollowEyes) > 0.5f && age < 0.25;

    float target[4];
    bool haveGaze = false;
    for (int eye = 0; eye < 2; ++eye) {
        target[eye * 2] = lens[eye][0];
        target[eye * 2 + 1] = lens[eye][1];
        // One eye's tracking dropped? Use the other's direction.
        const int src = valid[eye] ? eye : valid[1 - eye] ? 1 - eye : -1;
        if (!follow || src < 0)
            continue;
        const float* g = q[src];
        // Look direction = gaze rotation applied to (0, 0, -1).
        const float dx = -2.0f * (g[0] * g[2] + g[3] * g[1]);
        const float dy = -2.0f * (g[1] * g[2] - g[3] * g[0]);
        const float dz = -(1.0f - 2.0f * (g[0] * g[0] + g[1] * g[1]));
        if (dz > -0.2f)
            continue; // looking way off to the side: nothing sensible to center on
        const float tx = dx / -dz, ty = dy / -dz; // tangents, right and up positive
        const float* p = proj[eye];
        target[eye * 2] = std::clamp((tx - p[0]) / (p[1] - p[0]), 0.0f, 1.0f);
        target[eye * 2 + 1] = std::clamp((p[3] - ty) / (p[3] - p[2]), 0.0f, 1.0f);
        haveGaze = true;
    }

    float maxMove = 0.0f;
    for (int i = 0; i < 4; ++i)
        maxMove = std::max(maxMove, std::fabs(target[i] - m_fovea[i]));
    // Jump when the gaze leaves the middle of the sharp area, or straight back to the lens
    // centers when tracking stops. Small movements inside it don't move anything.
    // The setting is in degrees; the centers are fractions of the image width.
    const float fovDeg = (std::atan(proj[0][1]) - std::atan(proj[0][0])) * 57.29578f;
    const float threshold = haveGaze ? m_settings->Get(Setting::FollowDistanceDeg) / std::max(fovDeg, 30.0f) : 0.0f;
    static uint64_t jumps = 0;
    static double lastLog = 0.0;
    if (!m_foveaInit || maxMove > threshold) {
        std::memcpy(m_fovea, target, sizeof(m_fovea));
        m_foveaInit = true;
        ++jumps;
    }
    const double now = VsyncClock::Now();
    if (now - lastLog > 10.0) {
        lastLog = now;
        Log("foveation: %s, left eye centered at %.2f, %.2f, %llu moves so far", haveGaze ? "following the eyes" : "at the lens centers",
            m_fovea[0], m_fovea[1], static_cast<unsigned long long>(jumps));
    }
    std::memcpy(out, m_fovea, sizeof(m_fovea));
}

void DeviceProvider::Cleanup()
{
    Log("driver shutting down");
    if (m_settingsApp) {
        // It normally exits on SteamVR's quit event; make sure it doesn't linger.
        if (WaitForSingleObject(m_settingsApp, 2000) == WAIT_TIMEOUT)
            TerminateProcess(m_settingsApp, 0);
        CloseHandle(m_settingsApp);
        m_settingsApp = nullptr;
    }
    // Unhook in dependency order: encoder output -> network -> preview -> headset -> GPU.
    if (m_sink)
        m_sink->SetFrameCallback(nullptr);
    if (m_network)
        m_network->Stop();
    m_network.reset();
    if (m_audio)
        m_audio->Stop();
    m_audio.reset();
    if (m_osc)
        m_osc->Stop();
    m_osc.reset();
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
