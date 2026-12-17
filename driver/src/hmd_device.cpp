#include "hmd_device.h"

#include "direct_mode.h"
#include "frame_sink.h"
#include "log.h"
#include "preview_window.h"
#include "world_transform.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace fvr {

namespace {

using posemath::Multiply;

// "Quest 2 (FragmentsVR)" -> "quest2": a settings-key-safe id for one headset model.
std::string HeadsetId(const char* deviceName)
{
    std::string id;
    for (const char* p = deviceName; *p && *p != '('; ++p)
        if (std::isalnum(static_cast<unsigned char>(*p)))
            id += static_cast<char>(std::tolower(static_cast<unsigned char>(*p)));
    return id.empty() ? "headset" : id;
}

constexpr float kMouseRadiansPerPixel = 0.0035f;
constexpr float kWalkSpeed = 1.5f; // m/s
constexpr float kFastMultiplier = 4.0f;
constexpr float kMaxPitch = 1.5f;
constexpr float kStandingHeight = 1.6f;

} // namespace

HmdDevice::HmdDevice(const Config& config, FrameSink* sink, PreviewWindow* preview, DirectModeCompositor* directMode)
    : m_config(config), m_sink(sink), m_preview(preview), m_directMode(directMode)
{
    // Start with the display the last headset reported (saved in settings), so SteamVR
    // and games render the right field of view from the very first frame. Without one,
    // use Quest Pro's values. OpenVR raw tangents: left, right, "top" = -tan(down), "bottom" = tan(up).
    const float outer = 1.376f, inner = 0.839f, up = 0.900f, down = 1.376f;
    const float left[4] = { -outer, inner, -down, up };
    const float right[4] = { -inner, outer, -down, up };
    std::memcpy(m_projection[0], left, sizeof(left));
    std::memcpy(m_projection[1], right, sizeof(right));
    m_renderWidth = config.renderWidth;
    m_renderHeight = config.renderHeight;
    m_ipd = config.ipdMeters;

    // Saved display: "<w> <h> <ipd> <8 tangents: left eye L R top bottom, right eye L R top bottom>".
    struct Saved { uint32_t w = 0, h = 0; float ipd = 0, t[8] = {}; };
    auto parse = [](const std::string& text, Saved& s) {
        return sscanf_s(text.c_str(), "%u %u %f %f %f %f %f %f %f %f %f", &s.w, &s.h, &s.ipd, &s.t[0], &s.t[1], &s.t[2],
                   &s.t[3], &s.t[4], &s.t[5], &s.t[6], &s.t[7]) == 11 &&
               s.w >= 256 && s.h >= 256 && s.ipd > 0.04f && s.ipd < 0.09f;
    };
    Saved last;
    bool haveLast = parse(config.headsetDisplay, last);
    // SteamVR and the games keep the field of view they start with, so start with one wide enough
    // for every headset seen so far (the widest edge of each): the headset's own view then always
    // fits inside what the games render, and switching headsets needs no restart.
    float u[8];
    bool haveUnion = false;
    int headsets = 0;
    auto add = [&](const Saved& s) {
        for (int i = 0; i < 8; ++i) {
            const int k = i % 4; // 0 left, 1 right, 2 top (-tan down), 3 bottom (tan up)
            u[i] = !haveUnion ? s.t[i] : (k == 0 || k == 2) ? std::min(u[i], s.t[i]) : std::max(u[i], s.t[i]);
        }
        haveUnion = true;
        ++headsets;
    };
    for (const std::string& text : config.knownDisplays) {
        Saved s;
        if (parse(text, s)) {
            add(s);
            if (!haveLast) {
                last = s;
                haveLast = true;
            }
        }
    }
    if (haveLast) {
        if (!haveUnion)
            add(last);
        m_ipd = last.ipd;
        float scaleW = 1.0f, scaleH = 1.0f;
        if (headsets > 0) {
            for (int i = 0; i < 8; ++i)
                u[i] *= 1.02f; // a little room for the headset's own variation (IPD wheel positions)
            const float lastW = last.t[1] - last.t[0], lastH = last.t[3] - last.t[2];
            if (lastW > 0.5f && lastH > 0.5f) {
                scaleW = (u[1] - u[0]) / lastW; // keep the same pixels per degree as the last headset
                scaleH = (u[3] - u[2]) / lastH;
            }
        }
        std::memcpy(m_projection, u, sizeof(u));
        m_renderWidth = static_cast<uint32_t>(last.w * scaleW);
        m_renderHeight = static_cast<uint32_t>(last.h * scaleH);
        Log("starting with the saved display of %d headset(s): %ux%u per eye, IPD %.1f mm, left eye tan L%.2f R%.2f T%.2f B%.2f",
            headsets, m_renderWidth, m_renderHeight, m_ipd * 1000.0f, u[0], u[1], u[2], u[3]);
    }
}

uint32_t HmdDevice::ScaledRender(uint32_t size) const
{
    const float scale = (m_config.renderScale > 0.25f && m_config.renderScale < 4.0f) ? m_config.renderScale : 1.0f;
    return (static_cast<uint32_t>(size * scale) + 1) & ~1u;
}

void HmdDevice::GetProjection(int eye, float out[4])
{
    std::lock_guard l(m_displayMutex);
    std::memcpy(out, m_projection[eye == 0 ? 0 : 1], sizeof(float) * 4);
}

// ---- network headset ----

void HmdDevice::OnHeadsetHello(const proto::Hello& hello)
{
    {
        std::lock_guard l(m_displayMutex);
        // This headset's own field of view. It is NOT applied to SteamVR: games keep the field of
        // view they started with, so changing it mid-session leaves them out of step with the
        // headset. SteamVR keeps the (wide) one it started with (m_projection), the headset
        // places the picture with that (StreamConfig::videoFov), and this one is only saved,
        // so the next start covers this headset too.
        float headset[2][4];
        for (int eye = 0; eye < 2; ++eye) {
            const proto::EyeFov& f = hello.fov[eye];
            // OpenXR angles -> OpenVR raw tangents. OpenVR's "top" is the downward edge
            // (tan of angleDown, negative) and "bottom" the upward edge (tan of angleUp).
            // Getting this backwards swaps the up/down field of view, which on headsets
            // with uneven up/down FOV (Quest Pro: 42 up, 54 down) stretches the picture
            // when looking down and squeezes it when looking up.
            headset[eye][0] = std::tan(f.angleLeft);
            headset[eye][1] = std::tan(f.angleRight);
            headset[eye][2] = std::tan(f.angleDown);
            headset[eye][3] = std::tan(f.angleUp);
        }
        const uint32_t headsetW = hello.eyeWidth >= 256 ? hello.eyeWidth : m_renderWidth;
        const uint32_t headsetH = hello.eyeHeight >= 256 ? hello.eyeHeight : m_renderHeight;
        if (hello.ipdMeters > 0.04f && hello.ipdMeters < 0.09f)
            m_ipd = hello.ipdMeters; // eye offsets do follow the headset
        m_haveHeadsetDisplay = true;

        char saved[256];
        snprintf(saved, sizeof(saved), "%u %u %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f", headsetW, headsetH, m_ipd,
            headset[0][0], headset[0][1], headset[0][2], headset[0][3], headset[1][0], headset[1][1], headset[1][2],
            headset[1][3]);
        // One saved display per headset model, and the last headset used decides what SteamVR
        // starts with (so a Quest Pro and a Quest 2 don't overwrite each other).
        const std::string id = HeadsetId(hello.deviceName);
        vr::VRSettings()->SetString(kSettingsSection, ("headsetDisplayV3_" + id).c_str(), saved);
        vr::VRSettings()->SetString(kSettingsSection, "lastHeadset", id.c_str());
        // An older Quest app sends no flags (0 = unknown): show every setting again, so a
        // Quest Pro on an old app isn't left with the last headset's hidden eye/face settings.
        vr::VRSettings()->SetInt32(kSettingsSection, "lastHeadsetCaps", hello.caps);
        if (m_liveSettings)
            m_liveSettings->SetHeadsetCaps(hello.caps);
        vr::VRSettings()->RemoveKeyInSection(kSettingsSection, "headsetDisplay"); // old, up/down swapped

        // Only an edge of the headset's view that reaches past what SteamVR renders matters
        // (a black border there); a headset view that fits inside it just wastes a few pixels.
        float over = 0.0f;
        for (int eye = 0; eye < 2; ++eye) {
            over = std::max(over, m_projection[eye][0] - headset[eye][0]);  // left
            over = std::max(over, headset[eye][1] - m_projection[eye][1]);  // right
            over = std::max(over, m_projection[eye][2] - headset[eye][2]);  // top
            over = std::max(over, headset[eye][3] - m_projection[eye][3]);  // bottom
        }
        m_displayNeedsRestart = over > 0.03f;
        Log("this headset's view %s what SteamVR renders (widest overshoot %.2f tan)",
            m_displayNeedsRestart ? "reaches past, so it has black edges until SteamVR restarts (saved for next time):"
                                  : "fits inside",
            over);
    }
    if (std::abs(hello.refreshRate - m_config.refreshRate) > 0.5f)
        Log("headset runs at %.0f Hz but SteamVR is set to %.0f Hz (set refreshRate in settings to match)",
            hello.refreshRate, m_config.refreshRate);

    if (m_objectId != vr::k_unTrackedDeviceIndexInvalid)
        ApplyDisplayToSteamVR();
}

void HmdDevice::ApplyDisplayToSteamVR()
{
    vr::HmdRect2_t eyes[2];
    vr::HmdMatrix34_t eyeToHead[2] = {};
    uint32_t w, h;
    float ipd;
    {
        std::lock_guard l(m_displayMutex);
        if (!m_haveHeadsetDisplay)
            return;
        for (int eye = 0; eye < 2; ++eye) {
            eyes[eye].vTopLeft = { { m_projection[eye][0], m_projection[eye][2] } };
            eyes[eye].vBottomRight = { { m_projection[eye][1], m_projection[eye][3] } };
        }
        w = ScaledRender(m_renderWidth);
        h = ScaledRender(m_renderHeight);
        ipd = m_ipd;
    }
    for (int eye = 0; eye < 2; ++eye) {
        eyeToHead[eye].m[0][0] = eyeToHead[eye].m[1][1] = eyeToHead[eye].m[2][2] = 1.0f;
        eyeToHead[eye].m[0][3] = (eye == 0 ? -0.5f : 0.5f) * ipd;
    }

    vr::IVRServerDriverHost* host = vr::VRServerDriverHost();
    host->SetDisplayProjectionRaw(m_objectId, eyes[0], eyes[1]);
    host->SetDisplayEyeToHead(m_objectId, eyeToHead[0], eyeToHead[1]);
    host->SetRecommendedRenderTargetSize(m_objectId, w, h);
    vr::VRProperties()->SetFloatProperty(vr::VRProperties()->TrackedDeviceToPropertyContainer(m_objectId),
        vr::Prop_UserIpdMeters_Float, ipd);

    Log("applied headset display: %ux%u per eye, IPD %.1f mm, left eye tan L%.2f R%.2f T%.2f B%.2f",
        w, h, ipd * 1000.0f, eyes[0].vTopLeft.v[0], eyes[0].vBottomRight.v[0], eyes[0].vTopLeft.v[1],
        eyes[0].vBottomRight.v[1]);
}

bool HmdDevice::NetworkTrackingActive() const
{
    return VsyncClock::Now() - m_lastNetworkPoseTime.load() < 0.5;
}

void HmdDevice::OnHeadsetTracking(const proto::TrackingPacket& packet)
{
    if (!(packet.flags & proto::TrackingHeadValid))
        return;

    const proto::Pose& p = packet.head;
    float qx = p.orientation[0], qy = p.orientation[1], qz = p.orientation[2], qw = p.orientation[3];
    const float len = std::sqrt(qx * qx + qy * qy + qz * qz + qw * qw);
    if (!(len > 0.5f && len < 1.5f))
        return; // garbage
    qx /= len; qy /= len; qz /= len; qw /= len;

    vr::DriverPose_t pose{};
    world::Apply(pose); // the panel's Space rotate (identity unless it is rotating the room)
    pose.qDriverFromHeadRotation = { 1, 0, 0, 0 };
    pose.qRotation = { qw, qx, qy, qz };
    // Velocities are deliberately left at zero. The headset already predicted this pose
    // for its display time; with velocities SteamVR would extrapolate it further and
    // render from a pose the headset doesn't know about, so its reprojection would
    // "correct" toward the wrong place (warping that changes with head tilt).
    for (int i = 0; i < 3; ++i)
        pose.vecPosition[i] = p.position[i];
    pose.poseIsValid = true;
    pose.deviceIsConnected = true;
    pose.result = vr::TrackingResult_Running_OK;

    {
        float wp[3];
        vr::HmdQuaternion_t wq;
        world::ToWorld(world::Get(), p.position, pose.qRotation, wp, &wq);
        std::lock_guard l(m_historyMutex);
        m_history[m_historyNext] = { packet.sampleTimeUs, { static_cast<float>(wq.w), static_cast<float>(wq.x), static_cast<float>(wq.y), static_cast<float>(wq.z) },
            { wp[0], wp[1], wp[2] } };
        m_lastHeadQ[0] = qw;
        m_lastHeadQ[1] = qx;
        m_lastHeadQ[2] = qy;
        m_lastHeadQ[3] = qz;
        std::copy(p.position, p.position + 3, m_lastHeadPos);
        m_historyNext = (m_historyNext + 1) % kPoseHistory;
    }

    m_lastNetworkPoseTime = VsyncClock::Now();
    if (!m_loggedNetworkTracking) {
        m_loggedNetworkTracking = true;
        Log("head tracking now comes from the headset");
    }
    if (m_objectId != vr::k_unTrackedDeviceIndexInvalid)
        vr::VRServerDriverHost()->TrackedDevicePoseUpdated(m_objectId, pose, sizeof(pose));
}

void HmdDevice::OnHeadsetDisconnected()
{
    m_lastNetworkPoseTime = 0.0;
    m_loggedNetworkTracking = false;
    Log("head tracking back on the preview window");
}

void HmdDevice::UpdateAudioDevices(const std::string& playback, const std::string& recording)
{
    if (m_objectId == vr::k_unTrackedDeviceIndexInvalid)
        return SetAudioDevices(playback, recording);
    vr::CVRPropertyHelpers* props = vr::VRProperties();
    const vr::PropertyContainerHandle_t c = props->TrackedDeviceToPropertyContainer(m_objectId);
    if (!playback.empty() && playback != m_audioPlayback)
        props->SetStringProperty(c, vr::Prop_Audio_DefaultPlaybackDeviceId_String, playback.c_str());
    if (!recording.empty() && recording != m_audioRecording)
        props->SetStringProperty(c, vr::Prop_Audio_DefaultRecordingDeviceId_String, recording.c_str());
    SetAudioDevices(playback, recording);
    Log("audio devices for SteamVR updated");
}

vr::EVRInitError HmdDevice::Activate(uint32_t objectId)
{
    m_objectId = objectId;

    vr::CVRPropertyHelpers* props = vr::VRProperties();
    const vr::PropertyContainerHandle_t c = props->TrackedDeviceToPropertyContainer(objectId);

    props->SetStringProperty(c, vr::Prop_ManufacturerName_String, "FragmentsVR");
    props->SetStringProperty(c, vr::Prop_ModelNumber_String, "FragmentsVR Headset");
    props->SetStringProperty(c, vr::Prop_TrackingSystemName_String, "fragments");
    props->SetStringProperty(c, vr::Prop_SerialNumber_String, m_serial.c_str());

    props->SetFloatProperty(c, vr::Prop_UserIpdMeters_Float, m_config.ipdMeters);
    props->SetFloatProperty(c, vr::Prop_UserHeadToEyeDepthMeters_Float, 0.0f);
    props->SetFloatProperty(c, vr::Prop_DisplayFrequency_Float, m_config.refreshRate);
    // SteamVR must not predict ahead on its own: the headset already sends poses predicted
    // for its display, and frames must be rendered from exactly those poses.
    props->SetFloatProperty(c, vr::Prop_SecondsFromVsyncToPhotons_Float, 0.0f);

    props->SetBoolProperty(c, vr::Prop_IsOnDesktop_Bool, false);
    props->SetBoolProperty(c, vr::Prop_HasDisplayComponent_Bool, true);
    props->SetBoolProperty(c, vr::Prop_HasDriverDirectModeComponent_Bool, m_virtualDisplay == nullptr);
    props->SetBoolProperty(c, vr::Prop_DriverDirectModeSendsVsyncEvents_Bool, m_virtualDisplay == nullptr);
    props->SetBoolProperty(c, vr::Prop_HasVirtualDisplayComponent_Bool, m_virtualDisplay != nullptr);
    props->SetBoolProperty(c, vr::Prop_DisplayAllowNightMode_Bool, false);
    props->SetBoolProperty(c, vr::Prop_DeviceProvidesBatteryStatus_Bool, true); // values arrive with HeadsetStatus
    props->SetUint64Property(c, vr::Prop_CurrentUniverseId_Uint64, kUniverseId);
    // Status-window icons: SteamVR's own Quest headset pictures from its Oculus driver
    // (without these it draws a plain "H").
    props->SetStringProperty(c, vr::Prop_NamedIconPathDeviceOff_String, "{oculus}/icons/quest_headset_off.png");
    props->SetStringProperty(c, vr::Prop_NamedIconPathDeviceSearching_String, "{oculus}/icons/quest_headset_searching.gif");
    props->SetStringProperty(c, vr::Prop_NamedIconPathDeviceSearchingAlert_String, "{oculus}/icons/quest_headset_alert_searching.gif");
    props->SetStringProperty(c, vr::Prop_NamedIconPathDeviceReady_String, "{oculus}/icons/quest_headset_ready.png");
    props->SetStringProperty(c, vr::Prop_NamedIconPathDeviceReadyAlert_String, "{oculus}/icons/quest_headset_ready_alert.png");
    props->SetStringProperty(c, vr::Prop_NamedIconPathDeviceNotReady_String, "{oculus}/icons/quest_headset_error.png");
    props->SetStringProperty(c, vr::Prop_NamedIconPathDeviceStandby_String, "{oculus}/icons/quest_headset_standby.png");
    props->SetStringProperty(c, vr::Prop_NamedIconPathDeviceAlertLow_String, "{oculus}/icons/quest_headset_ready_alert.png");
    props->SetUint64Property(c, vr::Prop_GraphicsAdapterLuid_Uint64, m_sink->AdapterLuid());
    if (!m_audioPlayback.empty())
        props->SetStringProperty(c, vr::Prop_Audio_DefaultPlaybackDeviceId_String, m_audioPlayback.c_str());
    if (!m_audioRecording.empty())
        props->SetStringProperty(c, vr::Prop_Audio_DefaultRecordingDeviceId_String, m_audioRecording.c_str());

    m_vsync.Start(m_config.refreshRate);
    ApplyDisplayToSteamVR(); // in case the headset connected before SteamVR activated us

    m_running = true;
    m_poseThread = std::thread(&HmdDevice::PoseThreadMain, this);
    m_vsyncThread = std::thread(&HmdDevice::VsyncThreadMain, this);

    Log("headset active (render %ux%u per eye, output %ux%u @ %.0f Hz)",
        m_config.renderWidth, m_config.renderHeight, m_config.outputWidth, m_config.outputHeight,
        m_config.refreshRate);
    return vr::VRInitError_None;
}

void HmdDevice::Deactivate()
{
    m_running = false;
    if (m_poseThread.joinable())
        m_poseThread.join();
    if (m_vsyncThread.joinable())
        m_vsyncThread.join();
    m_objectId = vr::k_unTrackedDeviceIndexInvalid;
}

void* HmdDevice::GetComponent(const char* name)
{
    if (std::strcmp(name, vr::IVRDisplayComponent_Version) == 0)
        return static_cast<vr::IVRDisplayComponent*>(this);
    if (m_virtualDisplay)
        return std::strcmp(name, vr::IVRVirtualDisplay_Version) == 0 ? m_virtualDisplay : nullptr;
    if (std::strcmp(name, vr::IVRDriverDirectModeComponent_Version) == 0)
        return static_cast<vr::IVRDriverDirectModeComponent*>(m_directMode);
    return nullptr;
}

void HmdDevice::UseVirtualDisplay(vr::IVRVirtualDisplay* display)
{
    m_virtualDisplay = display;
    std::lock_guard l(m_displayMutex);
    m_compositeWidth = ScaledRender(m_renderWidth);
    m_compositeHeight = ScaledRender(m_renderHeight);
    Log("presenting through SteamVR's compositor (reprojection on), %ux%u per eye", m_compositeWidth, m_compositeHeight);
}

uint64_t HmdDevice::NewestPoseTime()
{
    std::lock_guard l(m_historyMutex);
    return m_history[(m_historyNext + kPoseHistory - 1) % kPoseHistory].sampleTimeUs;
}

// Control channel for tools/fvrctl:  "status", "keyframe", "record <seconds>".
void HmdDevice::DebugRequest(const char* request, char* response, uint32_t responseSize)
{
    if (responseSize == 0)
        return;

    std::string reply;
    const std::string req = request ? request : "";
    if (req == "status") {
        reply = m_sink->StatusLine();
        if (m_statusProvider)
            reply += "\n" + m_statusProvider();
    } else if (req == "levels") { // audio meters, polled ~20x a second while the Audio page is open
        reply = m_levelsProvider ? m_levelsProvider() : std::string();
    } else if (req == "stats") {
        reply = m_sink->StatsLines() + (m_statsProvider ? m_statsProvider() : std::string());
    } else if (req == "settings" && m_liveSettings) {
        reply = m_liveSettings->Describe();
        // A hidden row (group "_internal", on no page): the panel counts it as a pending
        // restart and says why. See OnHeadsetHello.
        if (m_displayNeedsRestart)
            reply += "headsetDisplay|_internal|Headset display||bool|0|1|1|0|0|"
                     "This headset's field of view differs from what SteamVR started with.|1\n";
    } else if (req.rfind("set ", 0) == 0 && m_liveSettings) {
        // set <key> <value>
        const size_t space = req.find(' ', 4);
        if (space == std::string::npos) {
            reply = "error: usage: set <key> <value>";
        } else {
            const std::string err = m_liveSettings->Set(req.substr(4, space - 4), std::strtof(req.c_str() + space + 1, nullptr));
            reply = err.empty() ? "ok" : "error: " + err;
        }
    } else if (req == "keyframe") {
        m_sink->RequestKeyframe();
        reply = "ok";
    } else if (req.rfind("record", 0) == 0) {
        double seconds = 5.0;
        if (req.size() > 7)
            seconds = std::atof(req.c_str() + 7);
        reply = m_sink->StartRecording(seconds > 0 ? seconds : 5.0);
    } else if (m_commandHandler && !(reply = m_commandHandler(req)).empty()) {
        // handled by the device provider (restart, tune, ...)
    } else {
        reply = "unknown command; try: status | keyframe | record <seconds>";
    }

    const size_t n = std::min<size_t>(reply.size(), responseSize - 1);
    std::memcpy(response, reply.data(), n);
    response[n] = '\0';
}

vr::DriverPose_t HmdDevice::GetPose()
{
    return BuildPose();
}

void HmdDevice::DriverHeadPose(float pos[3], float q[4])
{
    if (NetworkTrackingActive()) {
        std::lock_guard l(m_historyMutex);
        std::copy(m_lastHeadPos, m_lastHeadPos + 3, pos);
        std::copy(m_lastHeadQ, m_lastHeadQ + 4, q);
        return;
    }
    const vr::DriverPose_t p = BuildPose(); // the simulated head
    for (int i = 0; i < 3; ++i)
        pos[i] = static_cast<float>(p.vecPosition[i]);
    q[0] = static_cast<float>(p.qRotation.w);
    q[1] = static_cast<float>(p.qRotation.x);
    q[2] = static_cast<float>(p.qRotation.y);
    q[3] = static_cast<float>(p.qRotation.z);
}

// ---- simulated head tracking ----

vr::DriverPose_t HmdDevice::BuildPose()
{
    vr::DriverPose_t pose{};
    world::Apply(pose);
    pose.qDriverFromHeadRotation = { 1, 0, 0, 0 };

    {
        std::lock_guard l(m_poseMutex);
        const vr::HmdQuaternion_t yaw = { std::cos(m_yaw * 0.5f), 0, std::sin(m_yaw * 0.5f), 0 };
        const vr::HmdQuaternion_t pitch = { std::cos(m_pitch * 0.5f), std::sin(m_pitch * 0.5f), 0, 0 };
        pose.qRotation = Multiply(yaw, pitch);
        pose.vecPosition[0] = m_pos[0];
        pose.vecPosition[1] = m_pos[1];
        pose.vecPosition[2] = m_pos[2];
    }

    pose.poseIsValid = true;
    pose.deviceIsConnected = true;
    pose.result = vr::TrackingResult_Running_OK;
    return pose;
}

void HmdDevice::PoseThreadMain()
{
    using clock = std::chrono::steady_clock;
    auto last = clock::now();

    while (m_running) {
        std::this_thread::sleep_for(std::chrono::milliseconds(4)); // ~250 Hz
        const auto now = clock::now();
        const float dt = std::min(std::chrono::duration<float>(now - last).count(), 0.1f);
        last = now;

        if (m_preview) {
            const PreviewWindow::Input in = m_preview->ConsumeInput();

            std::lock_guard l(m_poseMutex);
            if (in.reset) {
                m_yaw = m_pitch = 0.0f;
                m_pos[0] = 0.0f; m_pos[1] = kStandingHeight; m_pos[2] = 0.0f;
            }
            m_yaw -= in.mouseDx * kMouseRadiansPerPixel;
            m_pitch = std::clamp(m_pitch - in.mouseDy * kMouseRadiansPerPixel, -kMaxPitch, kMaxPitch);

            // Move relative to where the head is facing (yaw only, so W doesn't fly you upward).
            float fwd = 0, side = 0, up = 0;
            if (in.keys & PreviewWindow::KeyForward) fwd += 1;
            if (in.keys & PreviewWindow::KeyBack) fwd -= 1;
            if (in.keys & PreviewWindow::KeyRight) side += 1;
            if (in.keys & PreviewWindow::KeyLeft) side -= 1;
            if (in.keys & PreviewWindow::KeyUp) up += 1;
            if (in.keys & PreviewWindow::KeyDown) up -= 1;
            const float speed = kWalkSpeed * ((in.keys & PreviewWindow::KeyFast) ? kFastMultiplier : 1.0f) * dt;
            const float s = std::sin(m_yaw), c = std::cos(m_yaw);
            // forward = (-sin, 0, -cos), right = (cos, 0, -sin) in OpenVR's -Z-forward space
            m_pos[0] += (-s * fwd + c * side) * speed;
            m_pos[2] += (-c * fwd - s * side) * speed;
            m_pos[1] += up * speed;
        }

        // While the headset streams its own poses, those go straight to SteamVR as they arrive.
        if (m_objectId != vr::k_unTrackedDeviceIndexInvalid && !NetworkTrackingActive()) {
            const vr::DriverPose_t pose = BuildPose();
            vr::VRServerDriverHost()->TrackedDevicePoseUpdated(m_objectId, pose, sizeof(pose));
        }
    }
}

// ---- display description ----

void HmdDevice::GetWindowBounds(int32_t* x, int32_t* y, uint32_t* width, uint32_t* height)
{
    *x = 0;
    *y = 0;
    if (m_virtualDisplay) {
        // SteamVR's compositor renders into a backbuffer this size: both eyes side by side.
        *width = m_compositeWidth * 2;
        *height = m_compositeHeight;
        return;
    }
    *width = m_config.outputWidth;
    *height = m_config.outputHeight;
}

void HmdDevice::GetRecommendedRenderTargetSize(uint32_t* width, uint32_t* height)
{
    std::lock_guard l(m_displayMutex);
    *width = ScaledRender(m_renderWidth);
    *height = ScaledRender(m_renderHeight);
}

void HmdDevice::GetEyeOutputViewport(vr::EVREye eye, uint32_t* x, uint32_t* y, uint32_t* width, uint32_t* height)
{
    const uint32_t eyeWidth = m_virtualDisplay ? m_compositeWidth : m_config.outputWidth / 2;
    *x = (eye == vr::Eye_Left) ? 0 : eyeWidth;
    *y = 0;
    *width = eyeWidth;
    *height = m_virtualDisplay ? m_compositeHeight : m_config.outputHeight;
}

void HmdDevice::GetProjectionRaw(vr::EVREye eye, float* left, float* right, float* top, float* bottom)
{
    std::lock_guard l(m_displayMutex);
    const float* p = m_projection[eye == vr::Eye_Left ? 0 : 1];
    *left = p[0];
    *right = p[1];
    *top = p[2];
    *bottom = p[3];
}

vr::DistortionCoordinates_t HmdDevice::ComputeDistortion(vr::EVREye, float u, float v)
{
    // No lens correction here: the Quest's own compositor handles its lenses.
    vr::DistortionCoordinates_t d{};
    d.rfRed[0] = d.rfGreen[0] = d.rfBlue[0] = u;
    d.rfRed[1] = d.rfGreen[1] = d.rfBlue[1] = v;
    return d;
}

bool HmdDevice::ComputeInverseDistortion(vr::HmdVector2_t* result, vr::EVREye, uint32_t, float u, float v)
{
    result->v[0] = u;
    result->v[1] = v;
    return true;
}

// ---- frame timing and pose matching ----

// In direct mode SteamVR paces itself on vsync events from the driver.
void HmdDevice::VsyncThreadMain()
{
    // SteamVR paces games off this: a late wake-up under a CPU-heavy game is a late frame. It sleeps
    // almost all the time (and spins at most ~0.5 ms per frame), so the top priority costs nothing.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    SetThreadDescription(GetCurrentThread(), L"FragmentsVR vsync");
    while (m_running) {
        if (m_virtualDisplay) { // it reports timing through GetTimeSinceLastVsync: nothing to do here (was a spin per frame)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        m_vsync.WaitForNextVsync();
        vr::VRServerDriverHost()->VsyncEvent(0.0);
    }
}

uint64_t HmdDevice::MatchRenderPose(const vr::HmdMatrix34_t& m)
{
    // Rotation matrix -> quaternion (w, x, y, z).
    float q[4];
    const float trace = m.m[0][0] + m.m[1][1] + m.m[2][2];
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q[0] = 0.25f * s;
        q[1] = (m.m[2][1] - m.m[1][2]) / s;
        q[2] = (m.m[0][2] - m.m[2][0]) / s;
        q[3] = (m.m[1][0] - m.m[0][1]) / s;
    } else if (m.m[0][0] > m.m[1][1] && m.m[0][0] > m.m[2][2]) {
        const float s = std::sqrt(1.0f + m.m[0][0] - m.m[1][1] - m.m[2][2]) * 2.0f;
        q[0] = (m.m[2][1] - m.m[1][2]) / s;
        q[1] = 0.25f * s;
        q[2] = (m.m[0][1] + m.m[1][0]) / s;
        q[3] = (m.m[0][2] + m.m[2][0]) / s;
    } else if (m.m[1][1] > m.m[2][2]) {
        const float s = std::sqrt(1.0f + m.m[1][1] - m.m[0][0] - m.m[2][2]) * 2.0f;
        q[0] = (m.m[0][2] - m.m[2][0]) / s;
        q[1] = (m.m[0][1] + m.m[1][0]) / s;
        q[2] = 0.25f * s;
        q[3] = (m.m[1][2] + m.m[2][1]) / s;
    } else {
        const float s = std::sqrt(1.0f + m.m[2][2] - m.m[0][0] - m.m[1][1]) * 2.0f;
        q[0] = (m.m[1][0] - m.m[0][1]) / s;
        q[1] = (m.m[0][2] + m.m[2][0]) / s;
        q[2] = (m.m[1][2] + m.m[2][1]) / s;
        q[3] = 0.25f * s;
    }

    // Score each sample by how far it is from the render pose: rotation error (radians)
    // plus position error (meters). SteamVR used one of our samples unchanged, so the
    // right one scores ~0. When the head is still, many samples score ~0; the newest of
    // those is the right answer (and the only one that gives a true latency figure).
    const double px = m.m[0][3], py = m.m[1][3], pz = m.m[2][3];
    std::lock_guard l(m_historyMutex);
    double scores[kPoseHistory];
    double best = 1e9;
    for (int i = 0; i < kPoseHistory; ++i) {
        const PoseSample& s = m_history[i];
        scores[i] = 1e9;
        if (s.sampleTimeUs == 0)
            continue;
        const double dot = std::abs(double(q[0]) * s.q[0] + double(q[1]) * s.q[1] + double(q[2]) * s.q[2] +
                                    double(q[3]) * s.q[3]);
        const double angle = 2.0 * std::acos(std::min(1.0, dot));
        const double dist = std::sqrt((px - s.pos[0]) * (px - s.pos[0]) + (py - s.pos[1]) * (py - s.pos[1]) +
                                      (pz - s.pos[2]) * (pz - s.pos[2]));
        scores[i] = angle + dist;
        best = std::min(best, scores[i]);
    }
    if (best > 0.01) // more than ~0.5 degrees / 1 cm off: not one of ours
        return 0;
    uint64_t newest = 0;
    for (int i = 0; i < kPoseHistory; ++i) {
        if (scores[i] <= best + 0.0005 && m_history[i].sampleTimeUs > newest)
            newest = m_history[i].sampleTimeUs;
    }
    return newest;
}

void HmdDevice::OnHeadsetStatus(const proto::HeadsetStatus& status)
{
    if (m_objectId == vr::k_unTrackedDeviceIndexInvalid || status.headsetBattery < 0.0f)
        return;
    vr::CVRPropertyHelpers* props = vr::VRProperties();
    const vr::PropertyContainerHandle_t c = props->TrackedDeviceToPropertyContainer(m_objectId);
    props->SetFloatProperty(c, vr::Prop_DeviceBatteryPercentage_Float, std::clamp(status.headsetBattery, 0.0f, 1.0f));
    props->SetBoolProperty(c, vr::Prop_DeviceIsCharging_Bool, status.headsetCharging != 0);
}

} // namespace fvr
