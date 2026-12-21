// FragmentsVR for Quest: open the app, it finds the PC, and SteamVR appears.
//
// Every display frame:
//   1. ask OpenXR where the head will be, send that pose to the PC
//   2. take the newest decoded video frame (if any) and copy each eye's half into
//      that eye's swapchain
//   3. submit it at the head pose the PC rendered it with, so the Quest compositor
//      re-projects it to where the head actually is now (hides network latency)

#include "app_log.h"
#include "audio.h"
#include "common.h"
#include "controllers.h"
#include "face_tracking.h"
#include "net_client.h"
#include "renderer.h"
#include "video_decoder.h"

#include <android_native_app_glue.h>

#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_OPENGL_ES
#include <jni.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <sys/stat.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <string>
#include <vector>

namespace fvr {
namespace {

// Self-update (see TrySelfUpdate below).
enum class UpdateWhen
{
    Start,   // the app is starting
    Leaving, // the app was left (XR session stopping, or quitting)
    Now,     // the PC can't stream to this version: install right away
};
void TrySelfUpdate(android_app* app, UpdateWhen when);
uint32_t OwnVersionCode(android_app* app);

double NowSeconds() // steady clock
{
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

constexpr int64_t kGlSrgb8Alpha8 = 0x8C43;
constexpr int64_t kGlRgba8 = 0x8058;

#define XR_CHECK(call)                                                       \
    do {                                                                     \
        XrResult r_ = (call);                                                \
        if (XR_FAILED(r_)) {                                                 \
            LOGE("%s failed: %d (%s:%d)", #call, r_, __FILE__, __LINE__);    \
            return false;                                                    \
        }                                                                    \
    } while (0)

// ---- pose math (OpenXR and SteamVR share axes: +Y up, -Z forward) ----

XrQuaternionf Mul(const XrQuaternionf& a, const XrQuaternionf& b)
{
    return {
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
    };
}

XrVector3f Rotate(const XrQuaternionf& q, const XrVector3f& v)
{
    // v' = v + 2w(u x v) + 2(u x (u x v)), u = q.xyz
    const XrVector3f u{ q.x, q.y, q.z };
    const XrVector3f t{ 2 * (u.y * v.z - u.z * v.y), 2 * (u.z * v.x - u.x * v.z), 2 * (u.x * v.y - u.y * v.x) };
    return { v.x + q.w * t.x + (u.y * t.z - u.z * t.y), v.y + q.w * t.y + (u.z * t.x - u.x * t.z),
        v.z + q.w * t.z + (u.x * t.y - u.y * t.x) };
}

XrPosef Compose(const XrPosef& a, const XrPosef& b) // a then b (b expressed in a's frame)
{
    XrPosef r;
    r.orientation = Mul(a.orientation, b.orientation);
    const XrVector3f p = Rotate(a.orientation, b.position);
    r.position = { a.position.x + p.x, a.position.y + p.y, a.position.z + p.z };
    return r;
}

const XrPosef kIdentity{ { 0, 0, 0, 1 }, { 0, 0, 0 } };

// ---- the app ----

struct Swapchain
{
    XrSwapchain handle = XR_NULL_HANDLE;
    int32_t width = 0;
    int32_t height = 0;
    std::vector<XrSwapchainImageOpenGLESKHR> images;
};

class App
{
public:
    explicit App(android_app* app) : m_app(app) {}

    bool Init();
    void Run();
    void Shutdown();

private:
    bool InitOpenXr();
    bool CreateSession();
    bool CreateSwapchains(int32_t eyeWidth, int32_t eyeHeight);
    void DestroySwapchains();
    void PollXrEvents();
    void CheckWakeReturn();
    void RenderFrame();
    proto::Hello BuildHello();
    void HandleAndroidEvents(bool block);

    android_app* m_app;
    Renderer m_renderer;
    VideoDecoder m_decoder;
    NetClient m_net;
    ControllerInput m_controllers;
    AudioPlayer m_audioOut;
    MicRecorder m_mic;
    FaceTracking m_face;
    bool m_askedPermissions = false;

    // Vibration requests arrive on the network thread; played on the render thread.
    std::mutex m_hapticMutex;
    std::vector<proto::HapticPayload> m_pendingHaptics;

    XrInstance m_instance = XR_NULL_HANDLE;
    XrSystemId m_system = XR_NULL_SYSTEM_ID;
    XrSession m_session = XR_NULL_HANDLE;
    XrSpace m_baseSpace = XR_NULL_HANDLE;
    XrSpace m_viewSpace = XR_NULL_HANDLE;
    XrSessionState m_state = XR_SESSION_STATE_UNKNOWN;
    bool m_lite = false; // drawing small because the system menu has focus (see RenderFrame)
    bool m_sessionRunning = false;
    bool m_exit = false;
    // Coming back after the headset sleeps (see CheckWakeReturn).
    double m_stoppedAt = -1;      // when our session last stopped (-1 = it's running)
    double m_sleptAt = -1;        // the screen went off soon after that (-1 = it didn't)
    double m_awakeSince = -1;     // the screen is on again since
    double m_wakeCheckAt = 0;
    double m_spaceChangedAt = -1; // last XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING
    static constexpr int kDefaultEyeSizePercent = 0; // no cap: below full size the sharp center gets resampled and goes soft (2026-12-08)
    int m_eyeSizePercent = kDefaultEyeSizePercent; // eye image cap, % of the recommended size (RenderFrame)
    int m_returnTries = 0;
    bool m_interactive = true;
    std::atomic<bool> m_updateNow{ false }; // a required app update arrived (network thread -> Run)
    void* m_wifiLock = nullptr; // low-latency Wi-Fi lock (a JNI global ref)

    bool m_hasLocalFloor = false;
    bool m_hasRefreshRate = false;
    bool m_hasLayerSettings = false;
    bool m_hasEyeTracking = false;
    bool m_hasFaceTracking = false;
    bool m_hasLocalDimming = false;
    bool m_hasPerfSettings = false;
    // Headset load for the PC panel's Overview (XR_META_performance_metrics; SendPerfIfDue).
    bool m_hasPerfMetrics = false;
    PFN_xrQueryPerformanceMetricsCounterMETA m_queryPerf = nullptr;
    XrPath m_perfAppGpu = XR_NULL_PATH, m_perfAppCpu = XR_NULL_PATH, m_perfCompGpu = XR_NULL_PATH;
    XrPath m_perfGpuUtil = XR_NULL_PATH, m_perfCpuUtil = XR_NULL_PATH, m_perfDropped = XR_NULL_PATH;
    double m_perfAt = 0;
    uint64_t m_perfFrameStart = 0;
    uint32_t m_perfPictures = 0;
    int64_t m_lastDropped = -1;
    bool m_hasThreadSettings = false;
    bool m_hasBatteryState = false; // XR_EXT_interaction_profile_battery_state_display
    int m_compositorFilter = DefaultCompositorFilter(); // 0 none, 1 sharpening, 2 super sampling + sharpening
    // The Quest 2's compositor filters turn dark-area noise into white/red/blue/green dots and
    // streaks (user-confirmed 2026-12-03, gone with them off). On the Quest Pro, super sampling made
    // the picture tear (user-confirmed; the headset's Tear counter 5.6/s vs 0.4/s with filters off);
    // sharpening alone looks right to the user there, so that is the default everywhere else.
    static int DefaultCompositorFilter()
    {
        char device[PROP_VALUE_MAX] = {};
        __system_property_get("ro.product.device", device);
        return std::strcmp(device, "hollywood") == 0 ? 0 : 1;
    }
    void RequestPerformance();
    void SetPerfLevel(bool high);
    bool m_perfHigh = false;
    uint64_t m_lastHadVideoUs = 0; // (the levels drop 10 s after the video stops)
    double m_lastStatusTime = -1e9;
    void SendStatusIfDue();
    void StartPerfMetrics();
    void SendPerfIfDue(bool newPicture);
    float QueryPerf(XrPath path);
    float m_refreshRate = 90.0f;

    std::array<XrViewConfigurationView, 2> m_viewConfig{};
    std::array<Swapchain, 2> m_swapchains;
    int64_t m_swapchainFormat = 0;

    // Per-eye FOV we told the PC about; frames come back rendered with exactly these.
    std::array<XrFovf, 2> m_helloFov{};
    float m_viewSig[6] = {};      // eye x positions + left FOV last frame (see RenderFrame)
    bool m_viewSigValid = false;
    std::string m_lastViewsLine; // the last "views:" line logged (only changes are logged)
    int m_viewStableFrames = 0;   // frames in a row they held still
    // Eye position/orientation relative to the head (constant while IPD doesn't change).
    std::array<XrPosef, 2> m_eyeFromHead{ kIdentity, kIdentity };

    // Head poses we sent, by timestamp, to look up the pose a video frame was rendered at.
    struct SentPose
    {
        uint64_t timeUs;
        XrPosef pose;
    };
    static constexpr size_t kPoseHistory = 512;
    std::array<SentPose, kPoseHistory> m_sentPoses{};
    size_t m_sentPoseNext = 0;

    // Streaming delay: how old a frame's render pose is when we show it (smoothed).
    static constexpr double kMaxExtraPredictionUs = 80000.0; // beyond this, prediction overshoots
    double m_frameAgeEmaUs = 0.0;
    double m_ageSumUs = 0.0;
    double m_ageMaxUs = 0.0;
    uint32_t m_ageCount = 0;
    uint64_t m_latencyLogUs = 0;

    bool m_haveVideo = false;
    XrPosef m_videoHeadPose = kIdentity;
    uint64_t m_lastVideoFrameUs = 0;
    bool m_netStarted = false;

    // Debug capture (tools/quest_capture.py): the PC drops a "capture_request" file into
    // our own external files folder; we save both eye images + layer info next to it.
    void CheckCaptureRequest();
    void WriteCaptureInfo(const XrPosef& head, const std::array<XrView, 2>& views,
        const std::array<XrCompositionLayerProjectionView, 2>& projViews, size_t layerCount);
    std::string m_captureDir;
    bool m_capturing = false;
    int m_testHold = 3;          // test switches (see CheckCaptureRequest)
    bool m_rightEyeFirst = false;
    bool m_noSharpen = false; // test switch "nosharpen 1": skip our sharpening (measure its GPU cost)
    // Redrawing only when something changed (2026-12-09): a game at 45 fps sends a new picture every
    // other display frame, and redrawing the same one was half our GPU work for nothing. The headset
    // reuses a swapchain's last released image, so the layer is submitted again without drawing.
    // Test switch "redraw 1": draw every frame as before.
    bool m_redrawAlways = false;
    bool m_drawn = false, m_drawnLite = false, m_drawnHadVideo = false;
    XrSwapchain m_drawnSwapchain = XR_NULL_HANDLE;
    proto::HeadsetSettings m_drawnLook{};
    uint64_t m_redrawsSkipped = 0, m_redrawsDone = 0;
#ifdef FVR_TEST_CAPTURE
    bool m_bothSticksWere = false; // (the capture shortcut)
    int m_captureCount = 0;        // controller captures so far (names cycle _1 .. _6)
#endif
    std::string m_captureTag;      // "" = capture_eye0.rgba; "_3" = capture_3_eye0.rgba
    uint64_t m_frameCount = 0;
    uint32_t m_lastVideoIndex = 0;
    uint64_t m_lastVideoTrackingUs = 0; uint16_t m_videoFovea[4] = {}; // the shown picture's foveation centers
    bool m_lastPoseFound = false;
};

// The controllers' battery. Apps get no API for it, but the system's controller service
// lists it ("Type:  Right ... Battery: 100%") to apps allowed to read system dumps (the
// DUMP permission, granted once over USB). Without that the read just fails and the
// levels stay unknown. Last results, 0..1 or -1.
std::atomic<float> g_controllerBattery[2] = { -1.0f, -1.0f };
std::atomic<bool> g_controllerBatteryBusy{ false };

std::atomic<int> g_controllerBatteryMisses{ 0 }; // reads that found nothing in a row: past 3, it stops trying

void StartControllerBatteryRead()
{
    if (g_controllerBatteryMisses >= 3) // no permission (the usual case): a dumpsys process every 30 s for nothing
        return;
    if (g_controllerBatteryBusy.exchange(true))
        return;
    std::thread([] {
        float level[2] = { -1.0f, -1.0f };
        if (FILE* p = popen("dumpsys OVRRemoteService 2>/dev/null", "r")) {
            char line[512];
            while (std::fgets(line, sizeof(line), p)) {
                const char* type = std::strstr(line, "Type:");
                const char* battery = std::strstr(line, "Battery:");
                if (!type || !battery)
                    continue;
                const int hand = std::strstr(type, "Left") ? 0 : std::strstr(type, "Right") ? 1 : -1;
                const int pct = std::atoi(battery + 8);
                if (hand >= 0 && pct > 0 && pct <= 100)
                    level[hand] = pct / 100.0f;
            }
            pclose(p);
        }
        g_controllerBattery[0] = level[0];
        g_controllerBattery[1] = level[1];
        if (level[0] < 0 && level[1] < 0)
            ++g_controllerBatteryMisses;
        else
            g_controllerBatteryMisses = 0;
        g_controllerBatteryBusy = false;
    }).detach();
}

// Battery to the PC every 30 s (SteamVR and the settings panel show it).
void App::StartPerfMetrics()
{
    if (!m_hasPerfMetrics)
        return;
    PFN_xrSetPerformanceMetricsStateMETA setState = nullptr;
    xrGetInstanceProcAddr(m_instance, "xrSetPerformanceMetricsStateMETA", reinterpret_cast<PFN_xrVoidFunction*>(&setState));
    xrGetInstanceProcAddr(m_instance, "xrQueryPerformanceMetricsCounterMETA", reinterpret_cast<PFN_xrVoidFunction*>(&m_queryPerf));
    XrPerformanceMetricsStateMETA state{ XR_TYPE_PERFORMANCE_METRICS_STATE_META };
    state.enabled = XR_TRUE;
    const XrResult r = setState ? setState(m_session, &state) : XR_ERROR_FUNCTION_UNSUPPORTED;
    if (XR_FAILED(r)) {
        LOGW("performance metrics: not available (%d)", r);
        m_queryPerf = nullptr;
        return;
    }
    if (m_perfAppGpu == XR_NULL_PATH) {
        const auto path = [&](const char* s) {
            XrPath p = XR_NULL_PATH;
            xrStringToPath(m_instance, s, &p);
            return p;
        };
        m_perfAppGpu = path("/perfmetrics_meta/app/gpu_frametime");
        m_perfAppCpu = path("/perfmetrics_meta/app/cpu_frametime");
        m_perfCompGpu = path("/perfmetrics_meta/compositor/gpu_frametime");
        m_perfGpuUtil = path("/perfmetrics_meta/device/gpu_utilization");
        m_perfCpuUtil = path("/perfmetrics_meta/device/cpu_utilization_average");
        m_perfDropped = path("/perfmetrics_meta/compositor/dropped_frame_count");
        // Once: every counter this headset offers, for later additions.
        PFN_xrEnumeratePerformanceMetricsCounterPathsMETA enumPaths = nullptr;
        xrGetInstanceProcAddr(m_instance, "xrEnumeratePerformanceMetricsCounterPathsMETA", reinterpret_cast<PFN_xrVoidFunction*>(&enumPaths));
        uint32_t n = 0;
        if (enumPaths && XR_SUCCEEDED(enumPaths(m_instance, 0, &n, nullptr)) && n > 0) {
            std::vector<XrPath> paths(n);
            enumPaths(m_instance, n, &n, paths.data());
            std::string list;
            for (XrPath p : paths) {
                char name[XR_MAX_PATH_LENGTH];
                uint32_t len = 0;
                if (XR_SUCCEEDED(xrPathToString(m_instance, p, sizeof(name), &len, name)))
                    list += std::string(list.empty() ? "" : ", ") + name;
            }
            LOGI("performance metrics: %s", list.c_str());
        }
    }
}

// < 0 = not available. Percentages come as 0..100.
float App::QueryPerf(XrPath path)
{
    if (!m_queryPerf || path == XR_NULL_PATH)
        return -1.0f;
    XrPerformanceMetricsCounterMETA c{ XR_TYPE_PERFORMANCE_METRICS_COUNTER_META };
    if (XR_FAILED(m_queryPerf(m_session, path, &c)))
        return -1.0f;
    if (c.counterFlags & XR_PERFORMANCE_METRICS_COUNTER_FLOAT_VALUE_VALID_BIT_META)
        return c.floatValue;
    if (c.counterFlags & XR_PERFORMANCE_METRICS_COUNTER_UINT_VALUE_VALID_BIT_META)
        return static_cast<float>(c.uintValue);
    return -1.0f;
}

void App::SendPerfIfDue(bool newPicture)
{
    if (newPicture)
        ++m_perfPictures;
    const double now = NowUs() / 1e6;
    if (m_perfAt <= 0) {
        m_perfAt = now;
        m_perfFrameStart = m_frameCount;
        return;
    }
    const double elapsed = now - m_perfAt;
    if (elapsed < 1.0)
        return;
    proto::HeadsetPerf p{};
    p.displayHz = m_refreshRate;
    p.appFps = static_cast<float>((m_frameCount - m_perfFrameStart) / elapsed);
    p.videoFps = static_cast<float>(m_perfPictures / elapsed);
    p.appGpuMs = QueryPerf(m_perfAppGpu);
    p.appCpuMs = QueryPerf(m_perfAppCpu);
    p.compositorGpuMs = QueryPerf(m_perfCompGpu);
    p.gpuPercent = QueryPerf(m_perfGpuUtil);
    p.cpuPercent = QueryPerf(m_perfCpuUtil);
    p.decodeMs = m_decoder.IsStarted() ? m_decoder.DecodeMs() : -1.0f;
    p.poseAgeMs = m_frameAgeEmaUs > 0 ? static_cast<float>(m_frameAgeEmaUs / 1000.0) : -1.0f;
    // The compositor's count is a running total: send what's new since the last report.
    const float dropped = QueryPerf(m_perfDropped);
    if (dropped >= 0) {
        const int64_t total = static_cast<int64_t>(dropped);
        p.droppedFrames = m_lastDropped >= 0 && total >= m_lastDropped ? static_cast<uint32_t>(total - m_lastDropped) : 0;
        m_lastDropped = total;
    }
    if (m_frameCount % 900 < 90) // about every 10 s: the raw numbers, to check the units
        LOGV("perf: %.0f Hz, app %.1f fps, video %.1f fps, app GPU %.2f ms CPU %.2f ms, compositor GPU %.2f ms, GPU %.1f%%, CPU %.1f%%, decode %.1f ms, pose age %.1f ms, dropped %u",
            p.displayHz, p.appFps, p.videoFps, p.appGpuMs, p.appCpuMs, p.compositorGpuMs, p.gpuPercent, p.cpuPercent, p.decodeMs,
            p.poseAgeMs, p.droppedFrames);
    m_net.SendPerf(p);
    m_perfAt = now;
    m_perfFrameStart = m_frameCount;
    m_perfPictures = 0;
}

void App::SendStatusIfDue()
{
    const double now = NowUs() / 1e6;
    if (now - m_lastStatusTime < 30.0 || m_net.GetState() == NetClient::State::Searching)
        return;
    m_lastStatusTime = now;
    proto::HeadsetStatus status{ -1.0f, 0, {}, { -1.0f, -1.0f }, 0.0f, 0.0f, 0.0f };
    ReadWifi(m_app, &status.wifiLinkMbps, &status.wifiFrequencyMhz, &status.wifiRssiDbm);
    // Controller battery: OpenXR's battery extension when the headset has it; otherwise
    // the system's controller service, if the app was allowed to read it.
    for (int hand = 0; hand < 2; ++hand)
        status.controllerBattery[hand] = m_hasBatteryState ? m_controllers.Battery(hand) : -1.0f;
    if (status.controllerBattery[0] < 0.0f && status.controllerBattery[1] < 0.0f) {
        StartControllerBatteryRead(); // in the background: dumpsys takes a moment
        status.controllerBattery[0] = g_controllerBattery[0];
        status.controllerBattery[1] = g_controllerBattery[1];
    }
    float level = 0.0f;
    bool charging = false;
    if (ReadBattery(m_app, &level, &charging)) {
        status.headsetBattery = level;
        status.headsetCharging = charging ? 1 : 0;
    }
    m_net.SendStatus(status);
}

void App::CheckCaptureRequest()
{
    if (m_captureDir.empty() || (m_frameCount % 30) != 0)
        return;
    // Testing switch for the compositor's own filters (see EndFrame): a file holding
    // 0 = none, 1 = sharpening only, 2 = super sampling + sharpening. Without the file: 0 on the Quest 2, 1 elsewhere.
    if (m_frameCount % 180 == 0) {
        int mode = DefaultCompositorFilter();
        const uint32_t chosen = m_net.Settings().compositorFilter; // the panel's setting (0 = not sent)
        if (chosen >= 1 && chosen <= 3)
            mode = static_cast<int>(chosen) - 1;
        if (FILE* f = fopen((m_captureDir + "/compositor_filter").c_str(), "r")) {
            if (fscanf(f, "%d", &mode) != 1) // a test file overrides the panel
                mode = DefaultCompositorFilter();
            fclose(f);
        }
        mode = std::clamp(mode, 0, 2);
        if (mode != m_compositorFilter) {
            m_compositorFilter = mode;
            LOGI("compositor filter: %s", mode == 0 ? "none" : mode == 1 ? "sharpening" : "super sampling + sharpening");
        }
    }
    // Test switches for the left-eye seam (2026-12-07): a file "test_switches" with lines
    // "hold N" (pictures kept before handing one back, 1-4, default 3), "fences 0|1" (default 1; GPU fences
    // on the decoder handoff), "rightfirst 0|1" (draw the right eye first), "eyesize P" (eye images capped at P% of the
    // headset's recommended size, default 0 = no cap), "nosharpen 1", "rgbpass 0|1" (default
    // 1: convert each picture to RGB once, see Renderer::ConvertVideo). No file = defaults.
    if (m_frameCount % 90 == 0) {
        int hold = 3, fences = 1, rightFirst = 0, eyeSize = kDefaultEyeSizePercent, noSharpen = 0, rgbPass = 1, redraw = 0; // fences on by default (2026-12-08): they fixed the dark-area blocks
        if (FILE* f = fopen((m_captureDir + "/test_switches").c_str(), "r")) {
            char key[32];
            int value = 0;
            while (fscanf(f, "%31s %d", key, &value) == 2) {
                if (!strcmp(key, "hold"))
                    hold = value;
                else if (!strcmp(key, "fences"))
                    fences = value;
                else if (!strcmp(key, "rightfirst"))
                    rightFirst = value;
                else if (!strcmp(key, "eyesize"))
                    eyeSize = value;
                else if (!strcmp(key, "nosharpen"))
                    noSharpen = value;
                else if (!strcmp(key, "rgbpass"))
                    rgbPass = value;
                else if (!strcmp(key, "redraw"))
                    redraw = value;
            }
            fclose(f);
        }
        hold = std::clamp(hold, 1, 4);
        eyeSize = eyeSize <= 0 ? 0 : std::clamp(eyeSize, 50, 300);
        if ((rgbPass != 0) != m_renderer.RgbPass()) {
            m_renderer.SetRgbPass(rgbPass != 0);
            LOGI("test switches: RGB copy pass %s", rgbPass ? "on" : "off");
        }
        if ((redraw != 0) != m_redrawAlways) {
            m_redrawAlways = redraw != 0;
            LOGI("test switches: %s", m_redrawAlways ? "redraw every frame" : "redraw only for a new picture");
        }
        if ((noSharpen != 0) != m_noSharpen) {
            m_noSharpen = noSharpen != 0;
            LOGI("test switches: our sharpening %s", m_noSharpen ? "OFF" : "as set on the PC");
        }
        if (eyeSize != m_eyeSizePercent) {
            m_eyeSizePercent = eyeSize;
            LOGI("test switches: eye size cap %d%% of recommended%s", eyeSize, eyeSize ? "" : " (off)");
        }
        const bool useFences = fences != 0 && m_renderer.HasFences();
        if (hold != m_testHold || useFences != m_decoder.Fences() || (rightFirst != 0) != m_rightEyeFirst) {
            m_testHold = hold;
            m_decoder.SetHold(hold);
            m_decoder.SetFences(useFences);
            m_rightEyeFirst = rightFirst != 0;
            LOGI("test switches: hold %d, fences %s, %s eye drawn first", hold, useFences ? "on" : "off", m_rightEyeFirst ? "right" : "left");
        }
    }
    if (m_frameCount % 45 != 0) // (was a storage lookup every frame, on the render thread)
        return;
    const std::string req = m_captureDir + "/capture_request";
    if (access(req.c_str(), F_OK) == 0) {
        unlink(req.c_str());
        unlink((m_captureDir + "/capture_done").c_str());
        m_capturing = true;
        m_captureTag.clear();
        LOGI("capture requested");
    }
}

void App::WriteCaptureInfo(const XrPosef& head, const std::array<XrView, 2>& views,
    const std::array<XrCompositionLayerProjectionView, 2>& projViews, size_t layerCount)
{
    FILE* f = fopen((m_captureDir + "/capture" + m_captureTag + "_info.txt").c_str(), "w");
    if (!f)
        return;
    auto pose = [&](const char* name, const XrPosef& p) {
        fprintf(f, "%s: pos (%.3f, %.3f, %.3f) quat (%.4f, %.4f, %.4f, %.4f)\n", name, p.position.x, p.position.y,
            p.position.z, p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w);
    };
    auto fov = [&](const char* name, const XrFovf& v) {
        fprintf(f, "%s: L %.1f R %.1f U %.1f D %.1f deg\n", name, v.angleLeft * 57.2958f, v.angleRight * 57.2958f,
            v.angleUp * 57.2958f, v.angleDown * 57.2958f);
    };
    fprintf(f, "frame %llu, net %s, haveVideo %d, layers submitted %zu\n", static_cast<unsigned long long>(m_frameCount),
        m_net.GetState() == NetClient::State::Connected ? "connected" : "searching", m_haveVideo ? 1 : 0, layerCount);
    fprintf(f, "video: index %u, trackingTimeUs %llu, render pose found in history: %d\n", m_lastVideoIndex,
        static_cast<unsigned long long>(m_lastVideoTrackingUs), m_lastPoseFound ? 1 : 0);
    fprintf(f, "decoder %ux%u, swapchains %dx%d / %dx%d, format 0x%llx\n", m_decoder.Width(), m_decoder.Height(),
        m_swapchains[0].width, m_swapchains[0].height, m_swapchains[1].width, m_swapchains[1].height,
        static_cast<long long>(m_swapchainFormat));
    pose("head now", head);
    pose("head of video frame", m_videoHeadPose);
    for (int i = 0; i < 2; ++i) {
        char n[64];
        snprintf(n, sizeof(n), "eye%d from head", i);
        pose(n, m_eyeFromHead[i]);
        snprintf(n, sizeof(n), "eye%d fov (runtime)", i);
        fov(n, views[i].fov);
        snprintf(n, sizeof(n), "eye%d fov (sent to PC)", i);
        fov(n, m_helloFov[i]);
        snprintf(n, sizeof(n), "eye%d layer pose", i);
        pose(n, projViews[i].pose);
        snprintf(n, sizeof(n), "eye%d layer fov", i);
        fov(n, projViews[i].fov);
        fprintf(f, "eye%d layer rect %dx%d at (%d,%d), swapchain %p\n", i, projViews[i].subImage.imageRect.extent.width,
            projViews[i].subImage.imageRect.extent.height, projViews[i].subImage.imageRect.offset.x,
            projViews[i].subImage.imageRect.offset.y, static_cast<void*>(projViews[i].subImage.swapchain));
    }
    fclose(f);
}

bool App::Init()
{
    if (m_app->activity->externalDataPath) {
        m_captureDir = m_app->activity->externalDataPath;
        mkdir(m_captureDir.c_str(), 0770);
    }
    if (!m_renderer.Init())
        return false;
    m_wifiLock = AcquireWifiLock(m_app);
    return InitOpenXr() && CreateSession();
}

bool App::InitOpenXr()
{
    // The Android loader needs the app's JVM and context before anything else.
    PFN_xrInitializeLoaderKHR initLoader = nullptr;
    XR_CHECK(xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR",
        reinterpret_cast<PFN_xrVoidFunction*>(&initLoader)));
    XrLoaderInitInfoAndroidKHR loaderInfo{ XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR };
    loaderInfo.applicationVM = m_app->activity->vm;
    loaderInfo.applicationContext = m_app->activity->clazz;
    XR_CHECK(initLoader(reinterpret_cast<XrLoaderInitInfoBaseHeaderKHR*>(&loaderInfo)));

    uint32_t extCount = 0;
    XR_CHECK(xrEnumerateInstanceExtensionProperties(nullptr, 0, &extCount, nullptr));
    std::vector<XrExtensionProperties> exts(extCount, { XR_TYPE_EXTENSION_PROPERTIES });
    XR_CHECK(xrEnumerateInstanceExtensionProperties(nullptr, extCount, &extCount, exts.data()));
    auto has = [&](const char* name) {
        return std::any_of(exts.begin(), exts.end(), [&](const XrExtensionProperties& e) { return std::strcmp(e.extensionName, name) == 0; });
    };
    {
        std::string all; // every extension the runtime offers, for finding new features
        for (const XrExtensionProperties& e : exts)
            all += std::string(all.empty() ? "" : " ") + e.extensionName;
        for (size_t i = 0; i < all.size(); i += 900) // logcat cuts long lines
            LOGI("runtime extensions: %s", all.substr(i, 900).c_str());
    }

    std::vector<const char*> enabled = { XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME,
        XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME };
    m_hasLocalFloor = has(XR_EXT_LOCAL_FLOOR_EXTENSION_NAME);
    m_hasRefreshRate = has(XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME);
    if (m_hasLocalFloor)
        enabled.push_back(XR_EXT_LOCAL_FLOOR_EXTENSION_NAME);
    if (m_hasRefreshRate)
        enabled.push_back(XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME);
    m_hasLayerSettings = has(XR_FB_COMPOSITION_LAYER_SETTINGS_EXTENSION_NAME);
    if (m_hasLayerSettings)
        enabled.push_back(XR_FB_COMPOSITION_LAYER_SETTINGS_EXTENSION_NAME);
    m_hasEyeTracking = has(XR_FB_EYE_TRACKING_SOCIAL_EXTENSION_NAME);
    if (m_hasEyeTracking)
        enabled.push_back(XR_FB_EYE_TRACKING_SOCIAL_EXTENSION_NAME);
    m_hasLocalDimming = has(XR_META_LOCAL_DIMMING_EXTENSION_NAME);
    if (m_hasLocalDimming)
        enabled.push_back(XR_META_LOCAL_DIMMING_EXTENSION_NAME);
    m_hasFaceTracking = has(XR_FB_FACE_TRACKING2_EXTENSION_NAME);
    if (m_hasFaceTracking)
        enabled.push_back(XR_FB_FACE_TRACKING2_EXTENSION_NAME);
    m_hasPerfMetrics = has(XR_META_PERFORMANCE_METRICS_EXTENSION_NAME);
    if (m_hasPerfMetrics)
        enabled.push_back(XR_META_PERFORMANCE_METRICS_EXTENSION_NAME);
    m_hasPerfSettings = has(XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME);
    if (m_hasPerfSettings)
        enabled.push_back(XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME);
    m_hasThreadSettings = has(XR_KHR_ANDROID_THREAD_SETTINGS_EXTENSION_NAME);
    if (m_hasThreadSettings)
        enabled.push_back(XR_KHR_ANDROID_THREAD_SETTINGS_EXTENSION_NAME);
    m_hasBatteryState = has(XR_EXT_INTERACTION_PROFILE_BATTERY_STATE_DISPLAY_EXTENSION_NAME);
    if (m_hasBatteryState)
        enabled.push_back(XR_EXT_INTERACTION_PROFILE_BATTERY_STATE_DISPLAY_EXTENSION_NAME);
    LOGI("extensions: local floor %d, refresh rate %d, layer sharpening %d, eye tracking %d, face tracking %d, controller battery %d",
        m_hasLocalFloor, m_hasRefreshRate, m_hasLayerSettings, m_hasEyeTracking, m_hasFaceTracking, m_hasBatteryState);

    XrInstanceCreateInfoAndroidKHR androidInfo{ XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR };
    androidInfo.applicationVM = m_app->activity->vm;
    androidInfo.applicationActivity = m_app->activity->clazz;

    XrInstanceCreateInfo ci{ XR_TYPE_INSTANCE_CREATE_INFO };
    ci.next = &androidInfo;
    std::strcpy(ci.applicationInfo.applicationName, "FragmentsVR");
    ci.applicationInfo.applicationVersion = 1;
    std::strcpy(ci.applicationInfo.engineName, "FragmentsVR");
    ci.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    ci.enabledExtensionCount = static_cast<uint32_t>(enabled.size());
    ci.enabledExtensionNames = enabled.data();
    XR_CHECK(xrCreateInstance(&ci, &m_instance));

    XrInstanceProperties props{ XR_TYPE_INSTANCE_PROPERTIES };
    xrGetInstanceProperties(m_instance, &props);
    LOGI("OpenXR runtime: %s %u.%u.%u", props.runtimeName, XR_VERSION_MAJOR(props.runtimeVersion),
        XR_VERSION_MINOR(props.runtimeVersion), XR_VERSION_PATCH(props.runtimeVersion));

    XrSystemGetInfo sys{ XR_TYPE_SYSTEM_GET_INFO };
    sys.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    XR_CHECK(xrGetSystem(m_instance, &sys, &m_system));

    uint32_t viewCount = 2;
    for (auto& v : m_viewConfig)
        v = { XR_TYPE_VIEW_CONFIGURATION_VIEW };
    XR_CHECK(xrEnumerateViewConfigurationViews(m_instance, m_system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2,
        &viewCount, m_viewConfig.data()));
    LOGI("recommended per-eye size %ux%u", m_viewConfig[0].recommendedImageRectWidth,
        m_viewConfig[0].recommendedImageRectHeight);
    return true;
}

bool App::CreateSession()
{
    PFN_xrGetOpenGLESGraphicsRequirementsKHR getReqs = nullptr;
    XR_CHECK(xrGetInstanceProcAddr(m_instance, "xrGetOpenGLESGraphicsRequirementsKHR",
        reinterpret_cast<PFN_xrVoidFunction*>(&getReqs)));
    XrGraphicsRequirementsOpenGLESKHR reqs{ XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR };
    XR_CHECK(getReqs(m_instance, m_system, &reqs));

    XrGraphicsBindingOpenGLESAndroidKHR binding{ XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR };
    binding.display = m_renderer.Display();
    binding.config = m_renderer.Config();
    binding.context = m_renderer.Context();

    XrSessionCreateInfo sci{ XR_TYPE_SESSION_CREATE_INFO };
    sci.next = &binding;
    sci.systemId = m_system;
    XR_CHECK(xrCreateSession(m_instance, &sci, &m_session));

    XrReferenceSpaceCreateInfo space{ XR_TYPE_REFERENCE_SPACE_CREATE_INFO };
    space.poseInReferenceSpace = kIdentity;
    // Floor-level space so SteamVR gets real standing height.
    space.referenceSpaceType = m_hasLocalFloor ? XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR_EXT : XR_REFERENCE_SPACE_TYPE_STAGE;
    if (XR_FAILED(xrCreateReferenceSpace(m_session, &space, &m_baseSpace))) {
        space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
        XR_CHECK(xrCreateReferenceSpace(m_session, &space, &m_baseSpace));
        LOGW("no floor-level space; using LOCAL (height will be off)");
    }
    space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    XR_CHECK(xrCreateReferenceSpace(m_session, &space, &m_viewSpace));

    uint32_t formatCount = 0;
    XR_CHECK(xrEnumerateSwapchainFormats(m_session, 0, &formatCount, nullptr));
    std::vector<int64_t> formats(formatCount);
    XR_CHECK(xrEnumerateSwapchainFormats(m_session, formatCount, &formatCount, formats.data()));
    m_swapchainFormat = std::find(formats.begin(), formats.end(), kGlSrgb8Alpha8) != formats.end() ? kGlSrgb8Alpha8 : kGlRgba8;
    LOGI("session created (swapchain format 0x%llx)", static_cast<long long>(m_swapchainFormat));
    m_controllers.Init(m_instance, m_session); // without controllers we still stream; logged inside
    m_face.Init(m_instance, m_session, m_hasEyeTracking, m_hasFaceTracking);
    return true;
}

bool App::CreateSwapchains(int32_t eyeWidth, int32_t eyeHeight)
{
    DestroySwapchains();
    for (auto& sc : m_swapchains) {
        XrSwapchainCreateInfo ci{ XR_TYPE_SWAPCHAIN_CREATE_INFO };
        ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        ci.format = m_swapchainFormat;
        ci.sampleCount = 1;
        ci.width = static_cast<uint32_t>(eyeWidth);
        ci.height = static_cast<uint32_t>(eyeHeight);
        ci.faceCount = 1;
        ci.arraySize = 1;
        ci.mipCount = 1;
        XR_CHECK(xrCreateSwapchain(m_session, &ci, &sc.handle));
        sc.width = eyeWidth;
        sc.height = eyeHeight;
        uint32_t n = 0;
        XR_CHECK(xrEnumerateSwapchainImages(sc.handle, 0, &n, nullptr));
        sc.images.assign(n, { XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR });
        XR_CHECK(xrEnumerateSwapchainImages(sc.handle, n, &n,
            reinterpret_cast<XrSwapchainImageBaseHeader*>(sc.images.data())));
    }
    LOGI("swapchains %dx%d per eye", eyeWidth, eyeHeight);
    return true;
}

void App::DestroySwapchains()
{
    m_renderer.ForgetTargets();
    for (auto& sc : m_swapchains) {
        if (sc.handle != XR_NULL_HANDLE)
            xrDestroySwapchain(sc.handle);
        sc = Swapchain{};
    }
}

proto::Hello App::BuildHello()
{
    proto::Hello h{};
    h.version = proto::kVersion;
    // Face tracking's extension is also listed on headsets without the hardware (Quest 2), so
    // only count it together with eye tracking, which is only listed where it exists.
    h.caps = proto::CapKnown | (m_hasEyeTracking ? proto::CapEyeTracking : 0) |
             (m_hasEyeTracking && m_hasFaceTracking ? proto::CapFaceTracking : 0) |
             (m_hasLocalDimming ? proto::CapLocalDimming : 0);
    h.eyeWidth = m_viewConfig[0].recommendedImageRectWidth;
    h.eyeHeight = m_viewConfig[0].recommendedImageRectHeight;
    h.refreshRate = m_refreshRate;
    for (int i = 0; i < 2; ++i) {
        h.fov[i] = { m_helloFov[i].angleLeft, m_helloFov[i].angleRight, m_helloFov[i].angleUp, m_helloFov[i].angleDown };
    }
    const XrVector3f& l = m_eyeFromHead[0].position;
    const XrVector3f& r = m_eyeFromHead[1].position;
    h.ipdMeters = std::sqrt((r.x - l.x) * (r.x - l.x) + (r.y - l.y) * (r.y - l.y) + (r.z - l.z) * (r.z - l.z));
    // Name it after the real headset (ro.product.device: hollywood = Quest 2, seacliff = Pro, eureka = 3).
    char device[PROP_VALUE_MAX] = {};
    __system_property_get("ro.product.device", device);
    const char* model = "Quest";
    if (!std::strcmp(device, "hollywood")) model = "Quest 2";
    else if (!std::strcmp(device, "seacliff")) model = "Quest Pro";
    else if (!std::strcmp(device, "eureka")) model = "Quest 3";
    else if (!std::strcmp(device, "stinson")) model = "Quest 3S";
    std::snprintf(h.deviceName, sizeof(h.deviceName), "%s (FragmentsVR)", model);
    h.appVersionCode = OwnVersionCode(m_app); // the PC sends a newer app if it has one
    return h;
}

void App::PollXrEvents()
{
    XrEventDataBuffer ev{ XR_TYPE_EVENT_DATA_BUFFER };
    while (xrPollEvent(m_instance, &ev) == XR_SUCCESS) {
        if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            const auto* sc = reinterpret_cast<const XrEventDataSessionStateChanged*>(&ev);
            m_state = sc->state;
            LOGI("session state %d", m_state);
            if (m_state == XR_SESSION_STATE_READY) {
                if (m_returnTries > 0)
                    LOGI("wake: back in front after %d tr%s", m_returnTries, m_returnTries == 1 ? "y" : "ies");
                m_stoppedAt = -1;
                XrSessionBeginInfo bi{ XR_TYPE_SESSION_BEGIN_INFO };
                bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                if (XR_SUCCEEDED(xrBeginSession(m_session, &bi))) {
                    m_sessionRunning = true;
                    StartPerfMetrics();
                    if (m_hasRefreshRate) {
                        PFN_xrRequestDisplayRefreshRateFB setRate = nullptr;
                        xrGetInstanceProcAddr(m_instance, "xrRequestDisplayRefreshRateFB",
                            reinterpret_cast<PFN_xrVoidFunction*>(&setRate));
                        if (setRate && XR_SUCCEEDED(setRate(m_session, 90.0f)))
                            m_refreshRate = 90.0f;
                    }
                    RequestPerformance();
                }
            } else if (m_state == XR_SESSION_STATE_STOPPING) {
                xrEndSession(m_session);
                m_sessionRunning = false;
                m_stoppedAt = NowSeconds();
                m_sleptAt = m_awakeSince = -1;
                m_returnTries = 0;
                // Seen 2026-12-08: the headset sleeps with us still running; on wake it re-sends the
                // play space, then ~3 s later stops us and puts its black placeholder in front. So a
                // stop right after a play-space change means "sent away by a wake", not "the user left".
                if (m_spaceChangedAt >= 0 && m_stoppedAt - m_spaceChangedAt < 6.0) {
                    LOGI("wake: stopped %.1f s after a play-space change: coming back if not given the display",
                        m_stoppedAt - m_spaceChangedAt);
                    m_sleptAt = m_awakeSince = m_stoppedAt;
                }
                TrySelfUpdate(m_app, UpdateWhen::Leaving); // the app was left: a waiting silent update goes in now
            } else if (m_state == XR_SESSION_STATE_EXITING || m_state == XR_SESSION_STATE_LOSS_PENDING) {
                m_exit = true;
            }
        } else if (ev.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
            m_exit = true;
        } else if (ev.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
            // The floor / boundary was edited (or the view recentered). If that happened while
            // we were sent away, the editor may drop the user at Home: come back like after a wake.
            LOGI("wake: play space changed (%s)", m_sessionRunning ? "while in front" : "while away");
            m_spaceChangedAt = NowSeconds();
            if (!m_sessionRunning && m_stoppedAt >= 0) {
                m_sleptAt = m_awakeSince = NowSeconds();
                m_returnTries = 0;
            }
        } else {
            LOGI("xr event %d", static_cast<int>(ev.type));
        }
        ev = { XR_TYPE_EVENT_DATA_BUFFER };
    }
}

// Without these the headset runs its GPU at a low default clock and treats our drawing like
// any background work, so a frame now and then isn't finished when the headset's compositor
// shows it: that frame tears (a thin line where old and new picture meet).
// Sustained high while there's video (the most the headset holds without heating up); sustained low on the
// status screen (no PC, paused): it held high clocks for hours with nothing to show.
void App::SetPerfLevel(bool high)
{
    m_perfHigh = high;
    if (!m_hasPerfSettings)
        return;
    PFN_xrPerfSettingsSetPerformanceLevelEXT setLevel = nullptr;
    xrGetInstanceProcAddr(m_instance, "xrPerfSettingsSetPerformanceLevelEXT", reinterpret_cast<PFN_xrVoidFunction*>(&setLevel));
    if (!setLevel)
        return;
    const XrPerfSettingsLevelEXT level = high ? XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT : XR_PERF_SETTINGS_LEVEL_SUSTAINED_LOW_EXT;
    const XrResult cpu = setLevel(m_session, XR_PERF_SETTINGS_DOMAIN_CPU_EXT, level);
    const XrResult gpu = setLevel(m_session, XR_PERF_SETTINGS_DOMAIN_GPU_EXT, level);
    LOGI("performance level %s: CPU %d, GPU %d (0 = ok)", high ? "sustained high" : "sustained low (no video)", cpu, gpu);
}

void App::RequestPerformance()
{
    m_lastHadVideoUs = NowUs();
    SetPerfLevel(true);
    if (m_hasThreadSettings) {
        PFN_xrSetAndroidApplicationThreadKHR setThread = nullptr;
        xrGetInstanceProcAddr(m_instance, "xrSetAndroidApplicationThreadKHR",
            reinterpret_cast<PFN_xrVoidFunction*>(&setThread));
        if (setThread)
            setThread(m_session, XR_ANDROID_THREAD_TYPE_RENDERER_MAIN_KHR, static_cast<uint32_t>(gettid()));
    }
}

void App::RenderFrame()
{
    XrFrameState fs{ XR_TYPE_FRAME_STATE };
    if (XR_FAILED(xrWaitFrame(m_session, nullptr, &fs)))
        return;
    xrBeginFrame(m_session, nullptr);

    // Eye offsets and FOV (head-relative), then the head itself in floor space.
    XrViewLocateInfo li{ XR_TYPE_VIEW_LOCATE_INFO };
    li.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    li.displayTime = fs.predictedDisplayTime;
    li.space = m_viewSpace;
    XrViewState vs{ XR_TYPE_VIEW_STATE };
    std::array<XrView, 2> views{ { { XR_TYPE_VIEW }, { XR_TYPE_VIEW } } };
    uint32_t viewCount = 2;
    xrLocateViews(m_session, &li, &vs, 2, &viewCount, views.data());
    for (int i = 0; i < 2; ++i)
        m_eyeFromHead[i] = views[i].pose;
    if (m_frameCount % 270 == 0) { // every ~3 s: what the headset says its IPD is right now (logged when it changes)
        const XrVector3f& l = views[0].pose.position;
        const XrVector3f& r = views[1].pose.position;
        char line[128];
        snprintf(line, sizeof(line), "views: IPD %.1f mm, left fov %.1f..%.1f deg, state flags 0x%x",
            1000.0f * std::sqrt((r.x - l.x) * (r.x - l.x) + (r.y - l.y) * (r.y - l.y) + (r.z - l.z) * (r.z - l.z)),
            views[0].fov.angleLeft * 57.29578f, views[0].fov.angleRight * 57.29578f, static_cast<unsigned>(vs.viewStateFlags));
        if (m_lastViewsLine != line) {
            m_lastViewsLine = line;
            LOGI("%s", line);
        }
    }

    XrSpaceVelocity vel{ XR_TYPE_SPACE_VELOCITY };
    XrSpaceLocation head{ XR_TYPE_SPACE_LOCATION, &vel };
    xrLocateSpace(m_viewSpace, m_baseSpace, fs.predictedDisplayTime, &head);
    const bool headValid = (head.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) &&
                           (head.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT);

    // First frame with real view data: now we can introduce ourselves to the PC.
    // For the first seconds after launch the runtime reports a stale IPD and field of view
    // (Quest 2: 64.9 mm, then 67.8 mm a few seconds later), and the hello saves them. Wait
    // until eye positions and FOV hold still for a full second.
    {
        float sig[6] = { views[0].pose.position.x, views[1].pose.position.x, views[0].fov.angleLeft, views[0].fov.angleRight,
            views[0].fov.angleUp, views[0].fov.angleDown };
        bool same = m_viewSigValid;
        for (int i = 0; i < 6 && same; ++i)
            same = std::fabs(sig[i] - m_viewSig[i]) < (i < 2 ? 0.00005f : 0.0005f); // 0.05 mm, ~0.03 deg
        m_viewStableFrames = same ? m_viewStableFrames + 1 : 0;
        std::copy(sig, sig + 6, m_viewSig);
        m_viewSigValid = true;
    }
    if (!m_netStarted && m_viewStableFrames >= 90 && (vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT)) {
        for (int i = 0; i < 2; ++i)
            m_helloFov[i] = views[i].fov;
        m_net.SetAudioHandler([this](const proto::AudioPacketHeader& h, const int16_t* samples) {
            m_audioOut.Push(h, samples);
        });
        if (m_app->activity->externalDataPath)
            m_net.SetAppUpdate(m_app->activity->externalDataPath, [this](bool required) {
                if (required)
                    m_updateNow = true; // installed from the main thread (Run)
            });
        m_net.Start(
            BuildHello(), [this](ReceivedFrame&& f) { m_decoder.Submit(std::move(f)); },
            [this](const proto::HapticPayload& h) {
                std::lock_guard l(m_hapticMutex);
                if (m_pendingHaptics.size() < 32)
                    m_pendingHaptics.push_back(h);
            });
        m_netStarted = true;
    }

    // Send the head pose for when the PC's frame will actually be on screen: this frame's
    // display time plus the measured streaming delay. The PC renders exactly that pose,
    // so the Quest only has to correct for the small prediction error, not 40+ ms of motion.
    m_controllers.Sync();
    {
        std::vector<proto::HapticPayload> haptics;
        {
            std::lock_guard l(m_hapticMutex);
            haptics.swap(m_pendingHaptics);
        }
        for (const proto::HapticPayload& h : haptics)
            m_controllers.Vibrate(h.hand, h.durationSeconds, h.frequency, h.amplitude);
    }

    XrSpaceVelocity sendVel{ XR_TYPE_SPACE_VELOCITY };
    XrSpaceLocation sendLoc{ XR_TYPE_SPACE_LOCATION, &sendVel };
    const double extraUs = std::clamp(m_frameAgeEmaUs, 0.0, kMaxExtraPredictionUs);
    const XrTime sendTime = fs.predictedDisplayTime + static_cast<XrDuration>(extraUs * 1000.0);
    bool sendValid = headValid;
    if (extraUs > 1000.0) {
        xrLocateSpace(m_viewSpace, m_baseSpace, fs.predictedDisplayTime + static_cast<XrDuration>(extraUs * 1000.0), &sendLoc);
        sendValid = (sendLoc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) &&
                    (sendLoc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT);
    } else {
        sendLoc = head;
        sendVel = vel;
        sendLoc.next = nullptr;
    }

    if (sendValid && m_net.GetState() == NetClient::State::Connected) {
        proto::TrackingPacket tp{};
        tp.type = static_cast<uint8_t>(proto::StreamType::Tracking);
        tp.flags = proto::TrackingHeadValid;
        tp.sampleTimeUs = NowUs();
        const XrPosef& p = sendLoc.pose;
        const XrSpaceVelocity& vel = sendVel;
        tp.head = { { p.position.x, p.position.y, p.position.z },
            { p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w },
            { vel.linearVelocity.x, vel.linearVelocity.y, vel.linearVelocity.z },
            { vel.angularVelocity.x, vel.angularVelocity.y, vel.angularVelocity.z } };
        m_controllers.Read(m_baseSpace, sendTime, tp.controllers);
#ifdef FVR_TEST_CAPTURE // (test builds only; releases leave it out: some games use both stick clicks)
        // Test build: both thumbsticks clicked at once saves both eye images (like
        // tools/quest_capture.py), so a picture problem that comes and goes can be caught the
        // moment it's seen. A short buzz in both hands says it's taken.
        const bool bothSticks = (tp.controllers[0].buttons & proto::ButtonStickClick) && (tp.controllers[1].buttons & proto::ButtonStickClick);
        if (bothSticks && !m_bothSticksWere && !m_captureDir.empty()) {
            // Numbered, so quick presses in a row don't overwrite each other (the last 6 are kept).
            m_captureCount = m_captureCount % 6 + 1;
            m_captureTag = "_" + std::to_string(m_captureCount);
            m_capturing = true;
            unlink((m_captureDir + "/capture_done").c_str());
            LOGI("capture %d requested from the controllers (both sticks)", m_captureCount);
            m_controllers.Vibrate(0, 0.08f, 0.0f, 0.6f);
            m_controllers.Vibrate(1, 0.08f, 0.0f, 0.6f);
        }
        m_bothSticksWere = bothSticks;
#endif
        m_net.SendTracking(tp);
        proto::FacePacket face;
        if (m_face.Read(m_viewSpace, sendTime, &face))
            m_net.SendFace(face);
        m_sentPoses[m_sentPoseNext] = { tp.sampleTimeUs, p };
        m_sentPoseNext = (m_sentPoseNext + 1) % kPoseHistory;
    }

    // Video plumbing follows the stream config the PC sent.
    proto::StreamConfig cfg{};
    const bool haveCfg = m_net.GetStreamConfig(&cfg);
    if (haveCfg) {
        if (!m_decoder.IsStarted() || m_decoder.Width() != cfg.width || m_decoder.Height() != cfg.height) {
            m_decoder.Stop();
            m_decoder.Start(cfg.width, cfg.height, [this] { m_net.RequestKeyframe(); });
            m_haveVideo = false;
        }
    }
    // With foveated encoding the eye images are unpacked to a larger size than their
    // share of the video, so the dense center keeps its extra detail.
    int32_t eyeW = 1024, eyeH = 1024;
    if (haveCfg && cfg.eyeDisplayWidth >= 256 && cfg.eyeDisplayHeight >= 256) {
        eyeW = static_cast<int32_t>(cfg.eyeDisplayWidth);
        eyeH = static_cast<int32_t>(cfg.eyeDisplayHeight);
    } else if (m_decoder.IsStarted()) {
        eyeW = static_cast<int32_t>(m_decoder.Width() / 2);
        eyeH = static_cast<int32_t>(m_decoder.Height());
    }
    // Never draw bigger than the panel: the compositor scales anything larger down anyway, so the
    // extra pixels are only GPU work, and that load makes the Quest Pro's compositor show its
    // diagonal "X" seam (2026-12-08: 2122x2246 per eye from a 1.3 foveation density; our draw took
    // 5.5 ms of 11.1). The runtime's recommended size is 0.8 of the panel (Pro: 1440x1584 vs
    // 1800x1920; Quest 2 and 3 alike), so the cap is 1.25x recommended.
    {
        const float k = m_eyeSizePercent / 100.0f; // (test switch "eyesize"; 0 = no cap)
        const float recW = k * static_cast<float>(m_viewConfig[0].recommendedImageRectWidth);
        const float recH = k * static_cast<float>(m_viewConfig[0].recommendedImageRectHeight);
        const float fit = k <= 0 ? 1.0f : std::min({ 1.0f, recW > 0 ? recW / eyeW : 1.0f, recH > 0 ? recH / eyeH : 1.0f });
        if (fit < 1.0f) {
            eyeW = (static_cast<int32_t>(eyeW * fit) + 1) & ~1;
            eyeH = (static_cast<int32_t>(eyeH * fit) + 1) & ~1;
        }
        // Nor bigger than the runtime can make at all (even with the cap off): the swapchain would fail.
        const float maxW = static_cast<float>(m_viewConfig[0].maxImageRectWidth), maxH = static_cast<float>(m_viewConfig[0].maxImageRectHeight);
        const float fitMax = std::min({ 1.0f, maxW > 0 ? maxW / eyeW : 1.0f, maxH > 0 ? maxH / eyeH : 1.0f });
        if (fitMax < 1.0f) {
            eyeW = static_cast<int32_t>(eyeW * fitMax) & ~1;
            eyeH = static_cast<int32_t>(eyeH * fitMax) & ~1;
        }
    }
    static const proto::EyeFoveation kNoFoveation{ 0.25f, 0.75f, 0.25f, 0.75f, 0.25f, 0.75f, 0.25f, 0.75f };
    if (m_swapchains[0].handle == XR_NULL_HANDLE || m_swapchains[0].width != eyeW || m_swapchains[0].height != eyeH)
        CreateSwapchains(eyeW, eyeH);

    VideoDecoder::Image img;
    const bool gotPicture = m_decoder.IsStarted() && m_decoder.AcquireLatest(&img);
    m_renderer.GpuWait(img.acquireFence); // (fences on: drawing waits until the decoder has finished it)
    bool newPicture = false;
    if (gotPicture && m_renderer.SetVideoBuffer(img.buffer)) {
        newPicture = true;
        // The RGB copy only pays off for sharpening (3 reads per eye pixel). Without it the eye shader
        // reads each pixel once: straight from the video is one full-size pass less.
        if (!m_noSharpen && m_net.Settings().sharpening > 0.0f)
            m_renderer.ConvertVideo(static_cast<int>(m_decoder.Width()), static_cast<int>(m_decoder.Height()));
        else
            m_renderer.SkipRgb();
        m_haveVideo = true;
        m_lastVideoFrameUs = NowUs();
        m_lastVideoIndex = img.frameIndex;
        m_lastVideoTrackingUs = img.trackingTimeUs;
        std::memcpy(m_videoFovea, img.foveaCenter, sizeof(m_videoFovea));
        // Find the head pose this frame was rendered for.
        m_videoHeadPose = head.pose;
        m_lastPoseFound = false;
        for (const SentPose& sp : m_sentPoses) {
            if (sp.timeUs != 0 && sp.timeUs == img.trackingTimeUs) {
                m_videoHeadPose = sp.pose;
                m_lastPoseFound = true;
                break;
            }
        }
        // How old the pose behind this frame is now: the delay to predict ahead by.
        if (m_lastPoseFound) {
            const double ageUs = static_cast<double>(NowUs() - img.trackingTimeUs);
            m_frameAgeEmaUs = (m_frameAgeEmaUs <= 0.0) ? ageUs : m_frameAgeEmaUs * 0.95 + ageUs * 0.05;
            m_ageSumUs += ageUs;
            m_ageMaxUs = std::max(m_ageMaxUs, ageUs);
            ++m_ageCount;
        }
    }
    if (m_frameCount % 90 == 0) {
        // Ask once, in a single prompt, for everything not granted yet.
        const char* kMic = "android.permission.RECORD_AUDIO";
        const char* kEye = "com.oculus.permission.EYE_TRACKING";
        const char* kFace = "com.oculus.permission.FACE_TRACKING";
        if (!m_askedPermissions) {
            std::vector<const char*> missing;
            for (const char* p : { kMic, kEye, kFace }) {
                if (!HasPermission(m_app, p))
                    missing.push_back(p);
            }
            RequestPermissions(m_app, missing);
            m_askedPermissions = true;
        }
        if (m_mic.Stalled()) {
            LOGW("microphone stalled (no audio for 2 s or an error): reopening");
            m_mic.Stop();
        }
        const uint32_t micBits = (m_net.Settings().debugFlags & proto::kMicModeMask) >> proto::kMicModeShift;
        const auto micMode = micBits <= static_cast<uint32_t>(proto::MicMode::Raw) ? static_cast<proto::MicMode>(micBits) : proto::MicMode::VoiceCall;
        if (m_mic.IsRunning() && m_mic.Mode() != micMode)
            m_mic.Stop(); // changed on the PC: opened again below
        if (!m_mic.IsRunning() && HasPermission(m_app, kMic))
            m_mic.Start([this](const uint8_t* packet, size_t size) { m_net.SendMic(packet, size); }, micMode);
        if ((m_hasEyeTracking && !m_face.EyesActive() && HasPermission(m_app, kEye)) ||
            (m_hasFaceTracking && !m_face.FaceActive() && HasPermission(m_app, kFace)))
            m_face.TryCreateTrackers();
    }
    if (NowUs() - m_latencyLogUs > 5000000) {
        m_audioOut.LogStats();
        m_mic.LogLevels();
        if (m_ageCount > 0)
            LOGV("latency: pose age at display %.1f ms avg / %.1f ms max, predicting +%.1f ms", m_ageSumUs / m_ageCount / 1000.0,
                m_ageMaxUs / 1000.0, std::clamp(m_frameAgeEmaUs, 0.0, kMaxExtraPredictionUs) / 1000.0);
        if (m_redrawsDone + m_redrawsSkipped > 0 && !m_redrawAlways)
            LOGV("drawing: %llu frames drawn, %llu reused the last picture (%.0f%%)", static_cast<unsigned long long>(m_redrawsDone),
                static_cast<unsigned long long>(m_redrawsSkipped), 100.0 * m_redrawsSkipped / (m_redrawsDone + m_redrawsSkipped));
        m_redrawsDone = m_redrawsSkipped = 0;
        m_latencyLogUs = NowUs();
        m_ageSumUs = m_ageMaxUs = 0.0;
        m_ageCount = 0;
    }
    if (m_haveVideo && NowUs() - m_lastVideoFrameUs > 1000000)
        m_haveVideo = false; // stream stalled: fall back to the status screen
    if (m_net.GetState() != NetClient::State::Connected)
        m_haveVideo = false;
    {
        const uint64_t nowUs = NowUs();
        if (m_haveVideo)
            m_lastHadVideoUs = nowUs;
        const bool wantHigh = m_haveVideo || nowUs - m_lastHadVideoUs < 10000000;
        if (wantHigh != m_perfHigh)
            SetPerfLevel(wantHigh);
    }

    std::vector<XrCompositionLayerBaseHeader*> layers;
    XrCompositionLayerProjection layer{ XR_TYPE_COMPOSITION_LAYER_PROJECTION };
    std::array<XrCompositionLayerProjectionView, 2> projViews{};

    // The Quest menu (or another system panel) in front of us: the session is VISIBLE, not
    // FOCUSED. Our picture only shows dimmed behind it, so draw it at half size each way (a
    // quarter of the pixels) and skip the compositor's extra filtering, leaving the GPU to the
    // menu, which otherwise stutters (2026-12-06: 28-80 fps with us at full size).
    const bool lite = m_state != XR_SESSION_STATE_FOCUSED;
    if (lite != m_lite) {
        m_lite = lite;
        LOGI("%s", lite ? "not focused (system menu open): drawing at half size" : "focused: drawing at full size");
    }

    if (fs.shouldRender) {
        // Searching: deep blue. Connected, waiting for picture: deep teal. A new app arriving
        // from the PC: deep purple.
        const float searching[3] = { 0.005f, 0.005f, 0.03f };
        const float waiting[3] = { 0.0f, 0.02f, 0.015f };
        const float updating[3] = { 0.02f, 0.0f, 0.03f };
        const bool connected = m_net.GetState() == NetClient::State::Connected;
        const float* idle = m_net.ReceivingUpdate() || m_updateNow ? updating : (connected ? waiting : searching);

        proto::HeadsetSettings look = m_net.Settings(); // sharpening + color from the PC
        if (m_noSharpen)
            look.sharpening = 0.0f;
        // Undo this picture's packing exactly as the PC did it: rebuilt from the centers it
        // sent with the frame (the sharp area follows the eyes, so it changes per frame).
        proto::EyeFoveation frameFov[2] = { kNoFoveation, kNoFoveation };
        const bool hasCenters = m_videoFovea[0] | m_videoFovea[1] | m_videoFovea[2] | m_videoFovea[3];
        for (int eye = 0; eye < 2 && haveCfg; ++eye) {
            frameFov[eye] = hasCenters ? proto::MakeEyeFoveation(proto::DequantizeCenter(m_videoFovea[eye * 2]),
                                             proto::DequantizeCenter(m_videoFovea[eye * 2 + 1]), cfg.foveationSize,
                                             cfg.foveationDensity)
                                       : cfg.foveation[eye];
        }
        // Draw only when the picture would differ from the last one drawn (see m_redrawAlways).
        const bool draw = m_redrawAlways || !m_drawn || newPicture || !m_haveVideo || m_capturing || lite != m_drawnLite ||
                          m_haveVideo != m_drawnHadVideo || m_swapchains[0].handle != m_drawnSwapchain ||
                          std::memcmp(&look, &m_drawnLook, sizeof(look)) != 0;
        if (draw) {
            m_drawn = true;
            m_drawnLite = lite;
            m_drawnHadVideo = m_haveVideo;
            m_drawnSwapchain = m_swapchains[0].handle;
            m_drawnLook = look;
            ++m_redrawsDone;
        } else {
            ++m_redrawsSkipped;
        }
        for (int pass = 0; pass < 2; ++pass) {
            const int eye = m_rightEyeFirst ? 1 - pass : pass; // (test switch: which eye is drawn first)
            Swapchain& sc = m_swapchains[eye];
            const int32_t drawW = lite ? sc.width / 2 : sc.width, drawH = lite ? sc.height / 2 : sc.height;
            if (draw) {
                uint32_t index = 0;
                if (sc.handle == XR_NULL_HANDLE || XR_FAILED(xrAcquireSwapchainImage(sc.handle, nullptr, &index)) || index >= sc.images.size())
                    continue; // (no image to draw into: CreateSwapchains failed, and said so)
                XrSwapchainImageWaitInfo wi{ XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
                wi.timeout = XR_INFINITE_DURATION;
                xrWaitSwapchainImage(sc.handle, &wi);
                m_renderer.DrawEye(sc.images[index].image, drawW, drawH, eye, m_haveVideo,
                    idle, m_swapchainFormat == kGlSrgb8Alpha8,
                    frameFov[eye], static_cast<int>(m_decoder.Width()),
                    static_cast<int>(m_decoder.Height()), look);
                if (m_capturing) {
                    std::vector<uint8_t> rgba;
                    if (m_renderer.ReadTarget(sc.images[index].image, sc.width, sc.height, &rgba)) {
                        char path[512];
                        snprintf(path, sizeof(path), "%s/capture%s_eye%d.rgba", m_captureDir.c_str(), m_captureTag.c_str(), eye);
                        if (FILE* f = fopen(path, "wb")) {
                            const uint32_t header[3] = { 0x43525646u /* "FVRC" */, static_cast<uint32_t>(sc.width),
                                static_cast<uint32_t>(sc.height) };
                            fwrite(header, sizeof(header), 1, f);
                            fwrite(rgba.data(), 1, rgba.size(), f);
                            fclose(f);
                        }
                    }
                }
                xrReleaseSwapchainImage(sc.handle, nullptr);
            }

            XrCompositionLayerProjectionView& pv = projViews[eye];
            pv = { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW };
            if (m_haveVideo) {
                // Exactly the view the PC rendered: its head pose and the FOV we gave it.
                pv.pose = Compose(m_videoHeadPose, m_eyeFromHead[eye]);
                // The field of view the PC rendered with (SteamVR keeps the one it started with, which
                // can differ from this headset's own), so the picture lands where the PC drew it.
                const proto::EyeFov& vf = cfg.videoFov[eye];
                if (haveCfg && vf.angleRight > vf.angleLeft && vf.angleUp > vf.angleDown)
                    pv.fov = { vf.angleLeft, vf.angleRight, vf.angleUp, vf.angleDown };
                else
                    pv.fov = m_helloFov[eye];
            } else {
                pv.pose = Compose(head.pose, m_eyeFromHead[eye]);
                pv.fov = views[eye].fov;
            }
            pv.subImage.swapchain = sc.handle;
            pv.subImage.imageRect = { { 0, 0 }, { drawW, drawH } };
        }
        if (draw && m_decoder.Fences()) // old pictures go back to the decoder once this frame's drawing is done
            m_decoder.SetDrawFence(m_renderer.MakeDrawFence());
        layer.space = m_baseSpace;
        layer.viewCount = 2;
        layer.views = projViews.data();
        // The compositor resamples our image through the lens correction onto the panels.
        // By default that softens fine detail; ask for its high-quality filter + sharpening.
        static XrCompositionLayerSettingsFB settings{ XR_TYPE_COMPOSITION_LAYER_SETTINGS_FB };
        settings.layerFlags = (m_compositorFilter >= 2 ? XR_COMPOSITION_LAYER_SETTINGS_QUALITY_SUPER_SAMPLING_BIT_FB : 0) |
                              (m_compositorFilter >= 1 ? XR_COMPOSITION_LAYER_SETTINGS_QUALITY_SHARPENING_BIT_FB : 0);
        if (m_hasLayerSettings && m_haveVideo && settings.layerFlags && !lite)
            layer.next = &settings;
        if (headValid || m_haveVideo)
            layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&layer));
    }

    if (m_capturing) {
        WriteCaptureInfo(head.pose, views, projViews, layers.size());
        if (FILE* f = fopen((m_captureDir + "/capture_done").c_str(), "w"))
            fclose(f);
        m_capturing = false;
        LOGI("capture written to %s", m_captureDir.c_str());
    }
    ++m_frameCount;
    CheckCaptureRequest();
    SendStatusIfDue();
    SendPerfIfDue(gotPicture);

    XrFrameEndInfo ei{ XR_TYPE_FRAME_END_INFO };
    // Local dimming is decided per frame. Auto asks for nothing and leaves it to the headset.
    XrLocalDimmingFrameEndInfoMETA dimming{ XR_TYPE_LOCAL_DIMMING_FRAME_END_INFO_META };
    const uint32_t dimMode = m_net.Settings().localDimming;
    if (m_hasLocalDimming && dimMode != static_cast<uint32_t>(proto::LocalDimming::Auto)) {
        dimming.localDimmingMode = dimMode == static_cast<uint32_t>(proto::LocalDimming::On) ? XR_LOCAL_DIMMING_MODE_ON_META
                                                                                              : XR_LOCAL_DIMMING_MODE_OFF_META;
        ei.next = &dimming;
    }
    ei.displayTime = fs.predictedDisplayTime;
    ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    ei.layerCount = static_cast<uint32_t>(layers.size());
    ei.layers = layers.data();
    xrEndFrame(m_session, &ei);
}

void App::HandleAndroidEvents(bool block)
{
    int events = 0;
    android_poll_source* source = nullptr;
    while (ALooper_pollOnce(block ? 100 : 0, nullptr, &events, reinterpret_cast<void**>(&source)) >= 0) {
        if (source)
            source->process(m_app, source);
        if (m_app->destroyRequested) {
            m_exit = true;
            return;
        }
        block = false;
    }
}

// Sometimes when the headset wakes up, the system leaves its own black placeholder
// (com.oculus.os.clearactivity) in front and never hands us the display again: our session sits
// stopped while the stream keeps arriving, and the view stays black until another sleep / wake
// (seen 2026-12-07; launching our activity again fixed it at once). So: if our session stopped
// and the screen went off within a few seconds (= the headset slept while we were in front), and
// 2.5 s after the screen is back on we still haven't been given the display, bring our activity
// to the front again (twice at most). Leaving us for Home / another app doesn't turn the screen
// off, so that's left alone.
void App::CheckWakeReturn()
{
    const double now = NowSeconds();
    if (m_stoppedAt < 0 || now < m_wakeCheckAt)
        return;
    m_wakeCheckAt = now + 0.5;
    JNIEnv* env = nullptr;
    if (m_app->activity->vm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env)
        return;
    jobject act = m_app->activity->clazz;
    jclass actCls = env->GetObjectClass(act);
    bool interactive = true;
    jstring power = env->NewStringUTF("power");
    jobject pm = env->CallObjectMethod(act, env->GetMethodID(actCls, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;"), power);
    env->DeleteLocalRef(power);
    if (pm && !env->ExceptionCheck()) {
        jclass pmCls = env->GetObjectClass(pm);
        interactive = env->CallBooleanMethod(pm, env->GetMethodID(pmCls, "isInteractive", "()Z"));
        env->DeleteLocalRef(pmCls);
        env->DeleteLocalRef(pm);
    }
    if (env->ExceptionCheck())
        env->ExceptionClear();
    if (interactive != m_interactive) {
        m_interactive = interactive;
        LOGI("wake: screen %s (%.1f s after our session stopped)", interactive ? "on" : "off", now - m_stoppedAt);
    }
    if (!interactive) {
        if (m_sleptAt < 0 && now - m_stoppedAt < 6.0)
            m_sleptAt = now;
        m_awakeSince = -1;
    } else if (m_sleptAt >= 0) {
        if (m_awakeSince < 0)
            m_awakeSince = now;
        const double wait = m_returnTries == 0 ? 2.5 : 8.0;
        if (m_returnTries < 2 && now - m_awakeSince > wait) {
            ++m_returnTries;
            // new Intent(activity, activity.getClass()).addFlags(REORDER_TO_FRONT); activity.startActivity(it)
            jclass intentCls = env->FindClass("android/content/Intent");
            jobject intent = env->NewObject(intentCls, env->GetMethodID(intentCls, "<init>", "(Landroid/content/Context;Ljava/lang/Class;)V"), act, actCls);
            env->CallObjectMethod(intent, env->GetMethodID(intentCls, "addFlags", "(I)Landroid/content/Intent;"), 0x00020000 /* FLAG_ACTIVITY_REORDER_TO_FRONT */);
            env->CallVoidMethod(act, env->GetMethodID(actCls, "startActivity", "(Landroid/content/Intent;)V"), intent);
            const bool failed = env->ExceptionCheck();
            if (failed)
                env->ExceptionClear();
            // Android silently ignores the request from a paused app unless it may draw overlays
            // (the system log then says "Background activity launch blocked"/"Abort background activity starts").
            jclass settingsCls = env->FindClass("android/provider/Settings");
            bool overlay = false;
            if (settingsCls && !env->ExceptionCheck()) {
                jmethodID can = env->GetStaticMethodID(settingsCls, "canDrawOverlays", "(Landroid/content/Context;)Z");
                if (can && !env->ExceptionCheck())
                    overlay = env->CallStaticBooleanMethod(settingsCls, can, act);
                env->DeleteLocalRef(settingsCls);
            }
            if (env->ExceptionCheck())
                env->ExceptionClear();
            LOGI("wake: still not given the display %.1f s after waking: asked to come back to the front (try %d%s, overlay permission %s)",
                now - m_awakeSince, m_returnTries, failed ? ", refused" : "", overlay ? "yes" : "NO");
            env->DeleteLocalRef(intent);
            env->DeleteLocalRef(intentCls);
        }
    }
    env->DeleteLocalRef(actCls);
}

void App::Run()
{
    while (!m_exit) {
        HandleAndroidEvents(!m_sessionRunning);
        if (m_exit)
            break;
        PollXrEvents();
        // The PC stops encoding while we aren't shown at all (asleep, sent away, another app or
        // editor): the headset needs its power for those. Behind the Quest menu (VISIBLE) we keep
        // streaming: the picture stays live there, drawn at half size (see RenderFrame).
        m_net.SetBackground(!m_sessionRunning);
        if (!m_sessionRunning)
            CheckWakeReturn();
        if (m_updateNow.exchange(false))
            TrySelfUpdate(m_app, UpdateWhen::Now);
        if (m_sessionRunning)
            RenderFrame();
    }
}

void App::Shutdown()
{
    m_face.Shutdown();
    m_mic.Stop();
    m_net.Stop();
    ReleaseWifiLock(m_app, m_wifiLock);
    m_wifiLock = nullptr;
    m_audioOut.Stop();
    m_controllers.Shutdown();
    m_decoder.Stop();
    DestroySwapchains();
    if (m_viewSpace != XR_NULL_HANDLE)
        xrDestroySpace(m_viewSpace);
    if (m_baseSpace != XR_NULL_HANDLE)
        xrDestroySpace(m_baseSpace);
    if (m_session != XR_NULL_HANDLE)
        xrDestroySession(m_session);
    if (m_instance != XR_NULL_HANDLE)
        xrDestroyInstance(m_instance);
    m_renderer.Shutdown();
}

// Self-update: a newer copy of this app at <app files>/update.apk (sent by the PC, NetClient) is
// installed by the app itself (java/.../SelfUpdate.java).
//  - The first time Android needs taps ("install unknown apps", then Install), so that happens
//    while the app is open: at its start. Installing closes it; open it again once.
//  - After that Android installs without asking, so it waits until the app is left (its XR
//    session stops: back to Home, another app, headset asleep, or quit). Nobody sees it close,
//    and the next launch is already the new version.
//  - Now: the PC can't stream to this version at all, so it goes in at once (silently, or with
//    Android's prompts the first time).

namespace {
// SelfUpdate (the app's own Java class; FindClass can't see it from a native thread), or null.
jclass SelfUpdateClass(android_app* app, JNIEnv** envOut)
{
    JNIEnv* env = nullptr;
    if (app->activity->vm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env) // no-op if already attached
        return nullptr;
    *envOut = env;
    jobject act = app->activity->clazz;
    jclass actCls = env->GetObjectClass(act);
    jobject loader = env->CallObjectMethod(act, env->GetMethodID(actCls, "getClassLoader", "()Ljava/lang/ClassLoader;"));
    jclass loaderCls = env->FindClass("java/lang/ClassLoader");
    jstring name = env->NewStringUTF("com.fragmentsvr.client.SelfUpdate");
    jclass su = static_cast<jclass>(env->CallObjectMethod(loader, env->GetMethodID(loaderCls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;"), name));
    if (env->ExceptionCheck() || !su) {
        env->ExceptionClear();
        LOGE("self-update: SelfUpdate class not found");
        return nullptr;
    }
    return su;
}

unsigned ReadVersionFile(const std::string& path)
{
    unsigned v = 0;
    if (FILE* f = fopen(path.c_str(), "rb")) {
        if (fscanf(f, "%u", &v) != 1)
            v = 0;
        fclose(f);
    }
    return v;
}
} // namespace

uint32_t OwnVersionCode(android_app* app)
{
    static uint32_t cached = 0;
    if (cached)
        return cached;
    JNIEnv* env = nullptr;
    jclass su = SelfUpdateClass(app, &env);
    if (!su)
        return 0;
    jmethodID m = env->GetStaticMethodID(su, "versionCode", "(Landroid/app/Activity;)I");
    const jint v = m ? env->CallStaticIntMethod(su, m, app->activity->clazz) : 0;
    if (env->ExceptionCheck())
        env->ExceptionClear();
    cached = v > 0 ? static_cast<uint32_t>(v) : 0;
    return cached;
}

void TrySelfUpdate(android_app* app, UpdateWhen when)
{
    const char* dir = app->activity->externalDataPath;
    if (!dir)
        return;
    const std::string apk = std::string(dir) + "/update.apk";
    const std::string sent = apk + ".sent";
    if (when == UpdateWhen::Start)
        unlink(sent.c_str()); // an update handed over earlier (installed, or declined)
    struct stat st{};
    if (stat(apk.c_str(), &st) != 0)
        return;
    const unsigned code = ReadVersionFile(apk + ".version");
    const uint32_t own = OwnVersionCode(app);
    if (code != 0 && own != 0 && code <= own) {
        LOGI("self-update: dropping update %u (this app is already %u)", code, own);
        unlink(apk.c_str());
        unlink((apk + ".version").c_str());
        return;
    }
    JNIEnv* env = nullptr;
    jclass su = SelfUpdateClass(app, &env);
    if (!su)
        return;
    jobject act = app->activity->clazz;
    jmethodID silentId = env->GetStaticMethodID(su, "canInstallSilently", "(Landroid/app/Activity;)Z");
    const bool silent = silentId && env->CallStaticBooleanMethod(su, silentId, act);
    if (env->ExceptionCheck())
        env->ExceptionClear();
    const bool go = when == UpdateWhen::Now || (silent ? when == UpdateWhen::Leaving : when == UpdateWhen::Start);
    if (!go) {
        LOGI("self-update: %u waits (%s)", code, silent ? "silent: installs when the app is left" : "needs taps: installs at the next start");
        return;
    }
    jmethodID install = env->GetStaticMethodID(su, "install", "(Landroid/app/Activity;Ljava/lang/String;)I");
    jstring path = env->NewStringUTF(apk.c_str());
    int r = env->CallStaticIntMethod(su, install, act, path);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        r = 2;
    }
    LOGI("self-update: %u -> %u (%lld bytes, %s) -> %d (0 handed to Android, 2 failed)", own, code,
        static_cast<long long>(st.st_size), silent ? "silent" : "with Android's prompts", r);
    if (r == 0) {
        rename(apk.c_str(), sent.c_str());
        LogCleanExit("installing an update"); // (Android stops the app to install it: not a crash)
    }
}
} // namespace
} // namespace fvr

void android_main(android_app* app)
{
    fvr::LogInit(app->activity->internalDataPath);
    LOGI("FragmentsVR starting");
    fvr::TrySelfUpdate(app, fvr::UpdateWhen::Start);
    fvr::App fvrApp(app);
    if (fvrApp.Init()) {
        fvrApp.Run();
    } else {
        LOGE("startup failed; see errors above");
    }
    fvrApp.Shutdown();
    fvr::TrySelfUpdate(app, fvr::UpdateWhen::Leaving);
    ANativeActivity_finish(app->activity);
    LOGI("FragmentsVR exited");
    fvr::LogCleanExit("normal exit");
}
