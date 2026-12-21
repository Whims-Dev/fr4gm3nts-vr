#include "device_provider.h"

#include "audio_bridge.h"
#include "controller_device.h"
#include "crash_report.h"
#include "virtual_display.h"
#include "direct_mode.h"
#include "frame_sink.h"
#include "hmd_device.h"
#include "world_transform.h"
#include "live_settings.h"
#include "log.h"
#include "network_server.h"
#include "preview_window.h"
#include "vrchat_osc.h"
#include "vsync_clock.h"

#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <filesystem>

namespace fvr {

namespace {
void ModuleAnchor() {} // any address inside this DLL, to find the DLL's own folder

std::filesystem::path DriverBinDir()
{
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&ModuleAnchor), &self);
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(self, buf, MAX_PATH);
    return std::filesystem::path(buf).parent_path();
}

// The Quest app the installer put next to the driver: <install>\quest\FragmentsVR.apk, with its
// Android versionCode in FragmentsVR.apk.version (written by quest\build.ps1). No version file,
// no updates: an APK of unknown version is never offered.
void FindQuestApp(std::wstring* apk, uint32_t* versionCode)
{
    *versionCode = 0;
    const std::filesystem::path dir = DriverBinDir().parent_path().parent_path().parent_path() / L"quest";
    *apk = (dir / L"FragmentsVR.apk").wstring();
    FILE* f = nullptr;
    if (_wfopen_s(&f, (dir / L"FragmentsVR.apk.version").c_str(), L"rb") != 0 || !f)
        return;
    unsigned v = 0;
    if (fscanf_s(f, "%u", &v) == 1 && std::filesystem::exists(*apk))
        *versionCode = v;
    fclose(f);
}
} // namespace

DeviceProvider::DeviceProvider() = default;
DeviceProvider::~DeviceProvider() = default;

vr::EVRInitError DeviceProvider::Init(vr::IVRDriverContext* driverContext)
{
    VR_INIT_SERVER_DRIVER_CONTEXT(driverContext);
    InstallCrashRecorder(); // (after the context: it logs)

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
    if (m_settings->Get(Setting::SteamVrCompositor) > 0.5f) {
        // SteamVR composites (and reprojects when a game is late); we pack and encode.
        m_virtualDisplay = std::make_unique<VirtualDisplay>(m_directMode.get(), &m_hmd->Vsync(),
            [hmdForFrames] { return hmdForFrames->NewestPoseTime(); });
        m_hmd->UseVirtualDisplay(m_virtualDisplay.get());
    }
    m_directMode->SetPoseMatcher([hmdForFrames](const vr::HmdMatrix34_t& pose) { return hmdForFrames->MatchRenderPose(pose); });
    m_directMode->SetFramePacer([hmdForFrames] {
        // SteamVR expects PostPresent to return at the vsync: skipping the wait (tried
        // 2026-11-28) made it flag every frame as a failed present. Still note frames handed
        // over early in the interval, for the timing log.
        const VsyncClock& vsync = hmdForFrames->Vsync();
        float sinceVsync = 0;
        vsync.Query(&sinceVsync, nullptr);
        vsync.WaitForNextVsync();
        return sinceVsync >= 0.3f * vsync.PeriodSeconds();
    });

    // Network: discovery, the headset's control session, video out, tracking in.
    const proto::StreamConfig stream = BuildStreamConfig();
    UpdateFoveation();

    NetworkServer::Callbacks cb;
    HmdDevice* hmd = m_hmd.get();
    FrameSink* sink = m_sink.get();
    // Nothing to stream to until a headset says hello: the preview window still shows the
    // game, but the encoder stays idle (it used to run all night after the headset slept).
    sink->SetPaused(true);
    cb.onHello = [this, sink](const proto::Hello& hello) {
        sink->SetPaused(false); // a new connection starts streaming right away, from a keyframe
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
    cb.onStatus = [hmd, left, right](const proto::HeadsetStatus& s) {
        hmd->OnHeadsetStatus(s);
        left->SetBattery(s.controllerBattery[0]);
        right->SetBattery(s.controllerBattery[1]);
    };
    cb.onFeedback = [this](const proto::StreamFeedback& fb) { OnStreamFeedback(fb); };
    cb.onDisconnect = [hmd, left, right, sink] {
        sink->SetPaused(true); // no one to send video to; onHello starts it again
        hmd->OnHeadsetDisconnected();
        left->MarkDisconnected();
        right->MarkDisconnected();
    };

    m_network = std::make_unique<NetworkServer>();
    {
        std::wstring apk;
        uint32_t apkVersion = 0;
        FindQuestApp(&apk, &apkVersion);
        Log("Quest app for updates: %s", apkVersion ? std::to_string(apkVersion).c_str() : "none (no FragmentsVR.apk.version)");
        m_network->SetAppUpdate(apk, apkVersion);
    }
    if (m_network->Start(stream, std::move(cb))) {
        NetworkServer* net = m_network.get();
        m_sink->SetFrameCallback([net](const EncodedFrame& f) { net->SendFrame(f); });

        // Sound both ways through Steam's virtual audio devices; SteamVR switches to them
        // while it runs because the headset names them as its own.
        m_audio = std::make_unique<AudioBridge>();
        m_audio->Start([net](const uint8_t* packet, size_t size) { net->SendAudio(packet, size); },
            [hmd](const std::string& playback, const std::string& recording) { hmd->UpdateAudioDevices(playback, recording); });
        m_hmd->SetAudioDevices(m_audio->PlaybackDeviceId(), m_audio->RecordingDeviceId());
        {
            // The voice changer as the panel last set it (it works without the panel running).
            char voice[1024] = {};
            vr::EVRSettingsError err = vr::VRSettingsError_None;
            vr::VRSettings()->GetString(kSettingsSection, "voice", voice, sizeof voice, &err);
            if (err == vr::VRSettingsError_None && voice[0]) {
                m_audio->SetVoice(voicefx::Params::FromText(voice));
                m_voiceSaved = voice;
                Log("voice: %s", voice);
            }
        }

        // Eye + face tracking to VRChat over OSC, on this PC (no network or firewall involved).
        m_osc = std::make_unique<VrchatOsc>();
        m_osc->Start();

        AudioBridge* audio = m_audio.get();
        VrchatOsc* osc = m_osc.get();
        m_hmd->SetLevelsProvider([audio] { return audio->LevelLines(); });
        m_hmd->SetCommandHandler([this](const std::string& cmd) { return HandleCommand(cmd); });
        m_hmd->SetStatsProvider([this, net, audio, osc] {
            uint32_t target, lost;
            uint64_t lostTotal;
            {
                std::lock_guard l(m_autoRate.mutex);
                target = m_autoRate.currentMbps;
                lost = std::max(m_autoRate.lostRecent, m_autoRate.lostWindow);
                lostTotal = m_autoRate.lostTotal;
            }
            char b[192];
            snprintf(b, sizeof(b), "autoBitrate=%d\nbitrateTargetMbps=%u\nbitrateMaxMbps=%.0f\nvideoLostRecent=%u\nvideoLostTotal=%llu\n",
                m_settings->Get(Setting::AutoBitrate) > 0.5f ? 1 : 0, target, m_settings->Get(Setting::BitrateMbps), lost,
                static_cast<unsigned long long>(lostTotal));
            return net->StatsLines() + audio->StatsLines() + osc->StatsLines() + b + TuneLines();
        });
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
    case Setting::MicMuted:
        if (m_audio)
            m_audio->SetMicMuted(v >= 0.5f);
        break;
    case Setting::GameVolume:
        if (m_audio)
            m_audio->SetGameVolume(v / 100.0f);
        break;
    case Setting::BitrateMbps:
    case Setting::AutoBitrate:
        ResetAutoRate(); // a new maximum, or auto switched: start from the full bitrate
        break;
    case Setting::MicMode:
        if (m_audio)
            m_audio->SetMicMode(static_cast<int>(v));
        [[fallthrough]];
    case Setting::Sharpening:
    case Setting::LocalDimming:
    case Setting::Gamma:
    case Setting::Brightness:
    case Setting::Contrast:
    case Setting::Saturation:
    case Setting::CompositorFilter:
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
            hs.debugFlags |= static_cast<uint32_t>(m_settings->Get(Setting::MicMode)) << proto::kMicModeShift;
            hs.compositorFilter = static_cast<uint32_t>(m_settings->Get(Setting::CompositorFilter)) + 1;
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

// The settings panel (fvr_settings.exe, next to this DLL) runs alongside SteamVR and
// adds the FragmentsVR tab to the dashboard. It closes itself when SteamVR exits.
void DeviceProvider::LaunchSettingsApp()
{
    const std::filesystem::path exe = DriverBinDir() / L"fvr_settings.exe";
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
        // The same projection as angles: the headset places the picture with the field of
        // view the games rendered with, whatever its own optics are.
        s.videoFov[eye] = { std::atan(p[0]), std::atan(p[1]), std::atan(p[3]), std::atan(p[2]) };
    }
    Log("stream %ux%u, displayed at %ux%u per eye; left eye dense area x %.2f-%.2f -> %.2f-%.2f, y %.2f-%.2f -> %.2f-%.2f",
        s.width, s.height, s.eyeDisplayWidth, s.eyeDisplayHeight, s.foveation[0].srcStartX, s.foveation[0].srcEndX,
        s.foveation[0].encStartX, s.foveation[0].encEndX, s.foveation[0].srcStartY, s.foveation[0].srcEndY,
        s.foveation[0].encStartY, s.foveation[0].encEndY);
    return s;
}

void DeviceProvider::ResetAutoRate()
{
    const uint32_t max = static_cast<uint32_t>(m_settings->Get(Setting::BitrateMbps));
    {
        std::lock_guard l(m_autoRate.mutex);
        m_autoRate.currentMbps = max;
        m_autoRate.lastLoss = m_autoRate.lastRaise = -1e9;
    }
    m_sink->SetBitrate(max * 1'000'000u);
}

namespace {
const uint32_t kTuneSteps[] = { 60, 90, 120, 150, 180, 200 }; // Mbps, ~2 s each
constexpr int kTunePeriodsPerStep = 4; // feedback arrives every 0.5 s; the first one settles
}

std::string DeviceProvider::HandleCommand(const std::string& cmd)
{
    if (cmd == "questapp") // the panel polls this even with the dashboard closed (its desktop notice)
        return m_network ? m_network->QuestAppLines() : "questAppNeedsUsb=0\nquestAppNewer=0\n";
    if (cmd == "grips") {
        // The panel reads these to let you grab its wrist display: overlay apps don't get
        // controller input while the SteamVR menu has it.
        // Everything the panel's wrist watch and floating panels use, in one go (fields only
        // ever get added at the end, so older panels keep working):
        //   gripL gripR trigL trigR stickLx stickLy stickRx stickRy buttonsL buttonsR
        // buttons = proto::Button* bits (A/X, B/Y, stick click/touch, menu, thumbrest...).
        //   then the head and each controller in driver space (before the world transform below),
        //   for Space rotate: valid x y z qw qx qy qz, three times (head, left, right).
        char b[512];
        auto v = [&](int hand, float (ControllerDevice::*get)() const) {
            return m_controllers[hand] ? (m_controllers[hand].get()->*get)() : 0.0f;
        };
        snprintf(b, sizeof(b), "%.2f %.2f %.2f %.2f %.2f %.2f %.2f %.2f %u %u", v(0, &ControllerDevice::GripValue),
            v(1, &ControllerDevice::GripValue), v(0, &ControllerDevice::TriggerValue), v(1, &ControllerDevice::TriggerValue),
            v(0, &ControllerDevice::StickXValue), v(0, &ControllerDevice::StickYValue), v(1, &ControllerDevice::StickXValue),
            v(1, &ControllerDevice::StickYValue), m_controllers[0] ? m_controllers[0]->ButtonBits() : 0u,
            m_controllers[1] ? m_controllers[1]->ButtonBits() : 0u);
        std::string r = b;
        auto pose = [&](bool valid, const float* pos, const float* q) {
            snprintf(b, sizeof(b), " %d %.4f %.4f %.4f %.5f %.5f %.5f %.5f", valid ? 1 : 0, pos[0], pos[1], pos[2], q[0], q[1], q[2], q[3]);
            r += b;
        };
        float pos[3] = {}, q[4] = { 1, 0, 0, 0 };
        if (m_hmd)
            m_hmd->DriverHeadPose(pos, q);
        pose(m_hmd != nullptr, pos, q);
        for (int h = 0; h < 2; ++h) {
            float cp[3] = {}, cq[4] = { 1, 0, 0, 0 };
            const bool ok = m_controllers[h] && m_controllers[h]->DevicePose(cp, cq);
            pose(ok, cp, cq);
        }
        // Then where the eyes look: valid x y z, a unit direction in head space (-z ahead, +x right,
        // +y up), both eyes averaged (or the one that's tracked); 0 when there's no fresh gaze.
        {
            float g[2][4];
            bool ok[2];
            double age;
            {
                std::lock_guard l(m_gaze.mutex);
                std::memcpy(g, m_gaze.q, sizeof(g));
                ok[0] = m_gaze.valid[0];
                ok[1] = m_gaze.valid[1];
                age = m_gaze.time < 0 ? 1e9 : VsyncClock::Now() - m_gaze.time;
            }
            float d[3] = {};
            int n = 0;
            for (int eye = 0; eye < 2 && age < 0.25; ++eye) {
                if (!ok[eye])
                    continue;
                const float* e = g[eye]; // look direction = the gaze rotation applied to (0, 0, -1)
                d[0] += -2.0f * (e[0] * e[2] + e[3] * e[1]);
                d[1] += -2.0f * (e[1] * e[2] - e[3] * e[0]);
                d[2] += -(1.0f - 2.0f * (e[0] * e[0] + e[1] * e[1]));
                ++n;
            }
            const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (n > 0 && len > 1e-3f)
                snprintf(b, sizeof(b), " 1 %.4f %.4f %.4f", d[0] / len, d[1] / len, d[2] / len);
            else
                snprintf(b, sizeof(b), " 0 0 0 0");
            r += b;
        }
        return r;
    }
    if (cmd.rfind("world", 0) == 0) {
        // "world m00 m01 m02 m03 m10 ... m23": the panel's Space rotate, a rigid transform put on
        // every device (driver space -> world). "world" alone: reply with the current one as
        // "qw qx qy qz tx ty tz".
        float m[3][4];
        if (sscanf_s(cmd.c_str() + 5, "%f %f %f %f %f %f %f %f %f %f %f %f", &m[0][0], &m[0][1], &m[0][2], &m[0][3], &m[1][0], &m[1][1],
                &m[1][2], &m[1][3], &m[2][0], &m[2][1], &m[2][2], &m[2][3]) == 12) {
            world::SetFromMatrix(m);
            return "ok";
        }
        const world::Transform x = world::Get();
        char w[160];
        snprintf(w, sizeof(w), "%.6f %.6f %.6f %.6f %.5f %.5f %.5f", x.q.w, x.q.x, x.q.y, x.q.z, x.t[0], x.t[1], x.t[2]);
        return w;
    }
    if (cmd.rfind("hold ", 0) == 0) {
        // "hold <hand> <mask> [ms]": hide parts of a controller from games for a moment while
        // the panel uses them (mask: 1 stick, 2 trigger, 4 grip, 8 buttons; default 300 ms,
        // renewed while in use; see ControllerDevice::Hold).
        int hand = 0, ms = 300;
        unsigned mask = 0;
        if (sscanf_s(cmd.c_str() + 5, "%d %u %d", &hand, &mask, &ms) >= 2 && hand >= 0 && hand <= 1 && m_controllers[hand])
            m_controllers[hand]->Hold(mask, ms);
        return "ok";
    }
    if (cmd.rfind("buzz ", 0) == 0) {
        // "buzz <hand> [seconds frequency amplitude]": a vibration on that hand for the
        // panel's wrist watch and floating panels. Default: a short tick.
        int hand = 0;
        float seconds = 0.03f, frequency = 160.0f, amplitude = 0.6f;
        sscanf_s(cmd.c_str() + 5, "%d %f %f %f", &hand, &seconds, &frequency, &amplitude);
        if (m_network && (hand == 0 || hand == 1))
            m_network->SendHaptic(hand, std::clamp(seconds, 0.0f, 2.0f), std::max(frequency, 0.0f), std::clamp(amplitude, 0.0f, 1.0f));
        return "ok";
    }
    if (cmd == "pacing" || cmd.rfind("pacing ", 0) == 0) {
        // "pacing [percent]": how much of the frame interval each frame's video packets are spread
        // over (0 = all at once, as before 2026-12-10; default 25). For trying it in VR; not saved.
        if (!m_network)
            return "error: no network";
        if (cmd.size() > 7) {
            m_network->SetPacing(std::atoi(cmd.c_str() + 7));
            Log("network: pacing set to %d%%", m_network->Pacing());
        }
        return m_network->SendInfo();
    }
    if (cmd.rfind("voice ", 0) == 0) { // the panel's voice changer: "voice on=1;L=-6,3,0,1;..." (voice_fx.h)
        const voicefx::Params p = voicefx::Params::FromText(cmd.substr(6));
        if (m_audio)
            m_audio->SetVoice(p);
        const std::string text = p.ToText();
        if (text != m_voiceSaved) { // (saved, so it's back after a restart without the panel)
            m_voiceSaved = text;
            vr::VRSettings()->SetString(kSettingsSection, "voice", text.c_str());
        }
        return "ok";
    }
    if (cmd.rfind("hearself ", 0) == 0) { // "hearself <0|1> <volume 0..1>": your own voice live in the headset
        char* rest = nullptr;
        const long on = std::strtol(cmd.c_str() + 9, &rest, 10);
        const float volume = rest ? std::strtof(rest, nullptr) : 0.7f;
        if (m_audio)
            m_audio->SetMonitor(on != 0, std::clamp(volume, 0.0f, 1.0f));
        return "ok";
    }
    if (cmd == "voicetest") {
        if (m_audio)
            m_audio->StartVoiceTest();
        return "ok";
    }
    if (cmd == "restart") {
        // SteamVR's own restart flow (it asks the user and restarts cleanly).
        vr::VRServerDriverHost()->RequestRestart("FragmentsVR settings changed: restart SteamVR to apply them.", "", "", "");
        return "ok";
    }
    if (cmd == "tune start") {
        std::lock_guard l(m_tune.mutex);
        if (!m_network || !m_network->HasClient()) {
            m_tune.state = 3;
            return "error: no headset connected";
        }
        m_tune.state = 1;
        m_tune.step = m_tune.period = 0;
        m_tune.lostInStep = m_tune.okInStep = 0;
        m_tune.maxOkMbps = m_tune.failedAtMbps = 0;
        m_tune.encodeMsSum = 0;
        m_tune.encodeSamples = 0;
        m_tune.recommendedMbps = 0;
        m_sink->SetBitrate(kTuneSteps[0] * 1'000'000u);
        Log("connection test: starting at %u Mbps", kTuneSteps[0]);
        return "ok";
    }
    return {};
}

bool DeviceProvider::TuneFeedback(const proto::StreamFeedback& fb)
{
    std::lock_guard l(m_tune.mutex);
    if (m_tune.state != 1)
        return false;
    if (fb.rttMs > 0)
        m_tune.rttMs = fb.rttMs;
    const double enc = m_sink->LastEncodeMs();
    if (enc > 0) {
        m_tune.encodeMsSum += enc;
        ++m_tune.encodeSamples;
    }
    if (m_tune.period++ > 0) { // the first half second after a change just settles
        m_tune.lostInStep += fb.framesLost;
        m_tune.okInStep += fb.framesOk;
    }
    if (m_tune.period < kTunePeriodsPerStep)
        return true;

    const uint32_t mbps = kTuneSteps[m_tune.step];
    const uint32_t max = static_cast<uint32_t>(m_settings->Get(Setting::BitrateMbps)); // the slider's limit
    // Pass = nothing lost and the headset kept decoding at ~full rate (3 x 0.5 s windows).
    const bool pass = m_tune.lostInStep == 0 && m_tune.okInStep >= 120;
    Log("connection test: %u Mbps %s (%u lost, %u ok)", mbps, pass ? "ok" : "failed", m_tune.lostInStep, m_tune.okInStep);
    if (pass)
        m_tune.maxOkMbps = mbps;
    else
        m_tune.failedAtMbps = mbps;
    const bool last = m_tune.step + 1 >= static_cast<int>(std::size(kTuneSteps));
    if (!pass || last) {
        // Leave headroom below what held up: busy moments and other Wi-Fi users vary.
        const uint32_t best = m_tune.maxOkMbps ? m_tune.maxOkMbps : 40;
        uint32_t rec = pass && last ? best * 9 / 10 : best * 85 / 100;
        rec = std::clamp<uint32_t>((rec + 2) / 5 * 5, 40, 200);
        m_tune.recommendedMbps = rec;
        m_tune.state = 2;
        ++m_tune.run;
        Log("connection test: done, recommending %u Mbps", rec);
        m_sink->SetBitrate(std::min(rec, max) * 1'000'000u); // until the panel applies it
        return true;
    }
    ++m_tune.step;
    m_tune.period = 0;
    m_tune.lostInStep = m_tune.okInStep = 0;
    m_sink->SetBitrate(kTuneSteps[m_tune.step] * 1'000'000u);
    return true;
}

std::string DeviceProvider::TuneLines()
{
    std::lock_guard l(m_tune.mutex);
    const int stepsTotal = static_cast<int>(std::size(kTuneSteps));
    const float progress = m_tune.state == 1
        ? (m_tune.step + std::min(m_tune.period, kTunePeriodsPerStep) / float(kTunePeriodsPerStep)) / stepsTotal
        : m_tune.state == 2 ? 1.0f : 0.0f;
    char b[320];
    snprintf(b, sizeof(b),
        "tuneState=%d\ntuneRun=%d\ntuneProgress=%.2f\ntuneStepMbps=%u\ntuneMaxOkMbps=%u\ntuneFailedAtMbps=%u\n"
        "tuneRecommendedMbps=%u\ntuneEncodeMs=%.1f\ntuneRttMs=%.1f\n",
        m_tune.state, m_tune.run, progress, m_tune.state == 1 ? kTuneSteps[m_tune.step] : 0u, m_tune.maxOkMbps,
        m_tune.failedAtMbps, m_tune.recommendedMbps, m_tune.encodeSamples ? m_tune.encodeMsSum / m_tune.encodeSamples : 0.0,
        m_tune.rttMs);
    return b;
}

void DeviceProvider::OnStreamFeedback(const proto::StreamFeedback& fb)
{
    const bool background = (fb.flags & proto::FeedbackInBackground) != 0;
    if (background != m_sink->Paused()) {
        m_sink->SetPaused(background);
        Log("headset %s: %s", background ? "left our app (its menu, boundary editor or asleep)" : "is back in our app",
            background ? "encoding paused" : "encoding again from a keyframe");
    }
    if (background)
        return; // no frames on purpose: not a reason to change the bitrate
    {
        std::lock_guard l(m_autoRate.mutex);
        const double t = VsyncClock::Now();
        if (t - m_autoRate.windowStart > 10.0) {
            m_autoRate.lostRecent = m_autoRate.lostWindow;
            m_autoRate.lostWindow = 0;
            m_autoRate.windowStart = t;
        }
        m_autoRate.lostWindow += fb.framesLost;
        m_autoRate.lostTotal += fb.framesLost;
    }
    if (TuneFeedback(fb))
        return; // a connection test is steering the bitrate
    if (m_settings->Get(Setting::AutoBitrate) < 0.5f)
        return;
    const uint32_t max = static_cast<uint32_t>(m_settings->Get(Setting::BitrateMbps));
    const uint32_t floor = std::max(20u, max * 2 / 5); // never below 40% of the maximum
    const double now = VsyncClock::Now();
    uint32_t next;
    {
        std::lock_guard l(m_autoRate.mutex);
        uint32_t& cur = m_autoRate.currentMbps;
        if (cur == 0 || cur > max)
            cur = max;
        next = cur;
        if (fb.framesLost > 0) {
            // Losing frames: Wi-Fi can't carry this much right now. Back off quickly,
            // at most once a second so one burst doesn't drive it to the floor.
            if (now - m_autoRate.lastLoss > 1.0)
                next = std::max(floor, cur * 4 / 5);
            m_autoRate.lastLoss = now;
        } else if (now - m_autoRate.lastLoss > 3.0 && now - m_autoRate.lastRaise > 1.0 && cur < max) {
            next = std::min(max, cur + std::max(1u, max / 20)); // clean for 3 s: creep back up
            m_autoRate.lastRaise = now;
        }
        if (next == cur)
            return;
        cur = next;
    }
    Log("auto bitrate: %u Mbps (%u lost, %u ok in the last report)", next, fb.framesLost, fb.framesOk);
    m_sink->SetBitrate(next * 1'000'000u);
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
    MarkCleanShutdown();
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
    // Audio stops first (its capture thread sends through the network), then the network (its threads hand the
    // headset's mic to the audio bridge, which stays safe to call once stopped), then both go.
    if (m_audio)
        m_audio->Stop();
    if (m_network)
        m_network->Stop();
    m_network.reset();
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
    m_virtualDisplay.reset();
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
                if (c && c->OwnsHaptic(h.componentHandle)) {
                    // Quest motors need help to feel like games intend (the same fixes ALVR
                    // and Virtual Desktop make): a stronger push, pulses long enough to spin
                    // up, and the frequency left to the headset. Games' frequencies are tuned
                    // for other controllers' motors and land off the Quest's sweet spot.
                    const float strength = m_settings->Get(Setting::HapticStrength);
                    const float minSeconds = m_settings->Get(Setting::HapticMinMs) / 1000.0f;
                    const float amplitude = std::clamp(h.fAmplitude * strength, 0.0f, 1.0f);
                    if (amplitude <= 0.0f)
                        continue;
                    m_network->SendHaptic(c->Hand(), std::max(h.fDurationSeconds, minSeconds), 0.0f, amplitude);
                }
            }
        }
    }
}

} // namespace fvr
