// SteamVR mode: the dashboard tab, the wrist display and card overlays, pointers and input (RunOverlay).

#include "panel.h"
#include "dock.h"
#include "thumbs.h"
#include "notify.h"
#include "photo.h"
#include "alerts.h"

namespace panel {

// SteamVR needs a calibrated play space for our universe (see kUniverseId in the driver):
// without one it keeps asking for Room Setup and space drag (OVR Advanced Settings) has
// nothing to move. The Quest already tracks the floor and Guardian, so set up the same
// thing SteamVR's "Standing only" room setup makes: standing origin = the Quest's own
// floor origin. SteamVR refuses a space with no boundary at all, so the boundary is a
// 20 x 20 m square: its walls are always far away and never fade in on top of Guardian,
// which does the real safety work. Only when no calibration exists; never overwrites one.
static void EnsurePlaySpace()
{
    vr::IVRChaperoneSetup* setup = vr::VRChaperoneSetup();
    if (!setup)
        return;
    setup->RevertWorkingCopy(); // load what's saved for the current universe
    vr::HmdMatrix34_t standing{};
    if (setup->GetWorkingStandingZeroPoseToRawTrackingPose(&standing)) {
        Log("play space: already calibrated");
        return;
    }
    const vr::HmdMatrix34_t identity = { { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 } } };
    vr::HmdMatrix34_t seated = identity;
    seated.m[1][3] = 1.2f; // seated apps' origin: roughly a seated head height above the floor
    setup->SetWorkingStandingZeroPoseToRawTrackingPose(&identity);
    setup->SetWorkingSeatedZeroPoseToRawTrackingPose(&seated);
    setup->SetWorkingPlayAreaSize(2.0f, 2.0f);
    const float half = 10.0f, top = 2.4f;
    const float xs[4] = { -half, half, half, -half }, zs[4] = { -half, -half, half, half };
    vr::HmdQuad_t walls[4];
    for (int i = 0; i < 4; ++i) {
        const int j = (i + 1) % 4;
        walls[i].vCorners[0] = { { xs[i], 0, zs[i] } };
        walls[i].vCorners[1] = { { xs[i], top, zs[i] } };
        walls[i].vCorners[2] = { { xs[j], top, zs[j] } };
        walls[i].vCorners[3] = { { xs[j], 0, zs[j] } };
    }
    setup->SetWorkingCollisionBoundsInfo(walls, 4);
    const bool ok = setup->CommitWorkingCopy(vr::EChaperoneConfigFile_Live);
    Log("play space: created a standing space with far-away walls (%s)", ok ? "saved" : "commit failed");
}

// ---------------------------------------------------------------- the watch

// Now, the way Windows is set to show it: "21:55" (or "9:55 PM"), "29/11/2026 Sunday".
static void FormatClock(std::string* time, std::string* date)
{
    wchar_t t[64] = {}, d[64] = {}, day[32] = {};
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, nullptr, nullptr, t, 64);
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, nullptr, nullptr, d, 64, nullptr);
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, nullptr, L"dddd", day, 32, nullptr);
    *time = Utf8(t);
    *date = Utf8(d) + "\n" + Utf8(day);
}

// How far ahead the frame being made now will be on screen (the usual OpenVR estimate:
// the rest of this frame plus the display's own delay).
// The headset's refresh rate and vsync-to-photons delay. They hardly ever change, so they're read
// from SteamVR at most every 2 s instead of twice per call (each read is a call into vrserver).
static void DisplayTiming(vr::IVRSystem* sys, float* hz, float* toPhotons)
{
    static float cachedHz = 0, cachedToPhotons = 0;
    static std::chrono::steady_clock::time_point readAt{};
    const auto now = std::chrono::steady_clock::now();
    if (readAt == std::chrono::steady_clock::time_point{} || now - readAt > std::chrono::seconds(2)) {
        readAt = now;
        cachedHz = sys->GetFloatTrackedDeviceProperty(vr::k_unTrackedDeviceIndex_Hmd, vr::Prop_DisplayFrequency_Float);
        cachedToPhotons = sys->GetFloatTrackedDeviceProperty(vr::k_unTrackedDeviceIndex_Hmd, vr::Prop_SecondsFromVsyncToPhotons_Float);
    }
    *hz = cachedHz;
    *toPhotons = cachedToPhotons;
}

static float SecondsToPhotons()
{
    vr::IVRSystem* sys = vr::VRSystem();
    if (!sys)
        return 0.0f;
    float sinceVsync = 0;
    uint64_t frame = 0;
    if (!sys->GetTimeSinceLastVsync(&sinceVsync, &frame))
        return 0.0f;
    float hz = 0, toPhotons = 0;
    DisplayTiming(sys, &hz, &toPhotons);
    const float frameTime = hz > 1 ? 1.0f / hz : 1.0f / 90.0f;
    return std::clamp(frameTime - sinceVsync + toPhotons, 0.0f, 0.1f);
}

// Where a controller's laser starts and points, relative to the controller: its render
// model's "tip" component (-Z = the pointing direction), as SteamVR's own pointer uses.
static bool ControllerTip(vr::TrackedDeviceIndex_t device, bool right, vr::HmdMatrix34_t* out)
{
    vr::IVRSystem* sys = vr::VRSystem();
    vr::IVRRenderModels* models = vr::VRRenderModels();
    if (!sys || !models)
        return false;
    char model[256] = {};
    sys->GetStringTrackedDeviceProperty(device, vr::Prop_RenderModelName_String, model, sizeof(model));
    if (!model[0])
        return false;
    vr::RenderModel_ControllerMode_State_t mode{};
    vr::RenderModel_ComponentState_t state{};
    vr::VRInputValueHandle_t hand = vr::k_ulInvalidInputValueHandle;
    if (vr::VRInput() && vr::VRInput()->GetInputSourceHandle(right ? "/user/hand/right" : "/user/hand/left", &hand) == vr::VRInputError_None &&
        models->GetComponentStateForDevicePath(model, vr::k_pch_Controller_Component_Tip, hand, &mode, &state)) {
        *out = state.mTrackingToComponentLocal;
        return true;
    }
    vr::VRControllerState_t controller{}; // (the tip doesn't move with buttons: any state does)
    if (models->GetComponentState(model, vr::k_pch_Controller_Component_Tip, &controller, &mode, &state)) {
        *out = state.mTrackingToComponentLocal;
        return true;
    }
    return false;
}

// When this SteamVR session began: vrserver's start time (the panel itself can restart
// mid-session). 0 if it can't be found.
static uint64_t SteamVrStartTime()
{
    uint64_t start = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return 0;
    PROCESSENTRY32W e{ sizeof(e) };
    for (BOOL ok = Process32FirstW(snap, &e); ok && !start; ok = Process32NextW(snap, &e)) {
        if (_wcsicmp(e.szExeFile, L"vrserver.exe") != 0)
            continue;
        if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID)) {
            FILETIME created, exited, kernel, user;
            if (GetProcessTimes(h, &created, &exited, &kernel, &user))
                start = (uint64_t(created.dwHighDateTime) << 32) | created.dwLowDateTime;
            CloseHandle(h);
        }
    }
    CloseHandle(snap);
    return start;
}

// "23m", "1h 05m".
static std::string SessionLength(uint64_t startFileTime)
{
    if (!startFileTime)
        return {};
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    const uint64_t n = (uint64_t(now.dwHighDateTime) << 32) | now.dwLowDateTime;
    const uint64_t minutes = n > startFileTime ? (n - startFileTime) / 600000000ull : 0; // 100 ns units
    char b[32];
    if (minutes < 60)
        snprintf(b, sizeof(b), "%llum", static_cast<unsigned long long>(minutes));
    else
        snprintf(b, sizeof(b), "%lluh %02llum", static_cast<unsigned long long>(minutes / 60), static_cast<unsigned long long>(minutes % 60));
    return b;
}

// Every SteamVR device that reports a battery: headset first, then left and right
// controllers, then trackers.
static std::vector<Ui::Battery> ReadBatteries()
{
    std::vector<Ui::Battery> out;
    vr::IVRSystem* sys = vr::VRSystem();
    if (!sys)
        return out;
    for (vr::TrackedDeviceIndex_t i = 0; i < vr::k_unMaxTrackedDeviceCount; ++i) {
        if (!sys->IsTrackedDeviceConnected(i))
            continue;
        const vr::ETrackedDeviceClass cls = sys->GetTrackedDeviceClass(i);
        if (cls != vr::TrackedDeviceClass_HMD && cls != vr::TrackedDeviceClass_Controller && cls != vr::TrackedDeviceClass_GenericTracker)
            continue;
        vr::ETrackedPropertyError err = vr::TrackedProp_Success;
        if (!sys->GetBoolTrackedDeviceProperty(i, vr::Prop_DeviceProvidesBatteryStatus_Bool, &err) || err != vr::TrackedProp_Success)
            continue;
        const float level = sys->GetFloatTrackedDeviceProperty(i, vr::Prop_DeviceBatteryPercentage_Float, &err);
        if (err != vr::TrackedProp_Success)
            continue;
        Ui::Battery b;
        b.level = std::clamp(level, 0.0f, 1.0f);
        b.charging = sys->GetBoolTrackedDeviceProperty(i, vr::Prop_DeviceIsCharging_Bool);
        if (cls == vr::TrackedDeviceClass_HMD) {
            b.kind = 0;
        } else if (cls == vr::TrackedDeviceClass_Controller) {
            const vr::ETrackedControllerRole role = sys->GetControllerRoleForTrackedDeviceIndex(i);
            b.kind = role == vr::TrackedControllerRole_LeftHand ? 1 : role == vr::TrackedControllerRole_RightHand ? 2 : 3;
        } else {
            b.kind = 3;
        }
        out.push_back(b);
    }
    std::stable_sort(out.begin(), out.end(), [](const Ui::Battery& a, const Ui::Battery& b) { return a.kind < b.kind; });
    return out;
}

// ---------------------------------------------------------------- SteamVR dashboard tab

// A body tracker's role from its SteamVR names: "vive_tracker_left_knee", "human://LEFT_KNEE",
// "TrackerRole_Waist"... Compared without case, spaces or underscores. Thigh and upper-leg
// trackers report as knees (SteamVR has no thigh role), upper arms as shoulders.
// Sleep that is accurate to about a millisecond (plain Sleep rounds up to the 15.6 ms timer tick).
static void PanelSleep(int ms)
{
    static HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    LARGE_INTEGER due;
    due.QuadPart = -static_cast<LONGLONG>(ms) * 10000; // relative, in 100 ns units
    if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE))
        WaitForSingleObject(timer, INFINITE);
    else
        Sleep(static_cast<DWORD>(ms));
}

static int TrackerRoleFromName(const std::string& names)
{
    std::string n;
    for (const char ch : names)
        if (std::isalnum(static_cast<unsigned char>(ch)))
            n += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    auto has = [&](std::initializer_list<const char*> words) {
        for (const char* w : words)
            if (n.find(w) != std::string::npos)
                return true;
        return false;
    };
    for (int side = 0; side < 2; ++side) {
        const std::string s = side ? "right" : "left";
        auto sided = [&](std::initializer_list<const char*> parts) {
            for (const char* p : parts)
                if (n.find(s + p) != std::string::npos)
                    return true;
            return false;
        };
        if (sided({ "foot", "ankle", "lowerleg", "calf", "shin" }))
            return side ? Ui::RightFoot : Ui::LeftFoot;
        if (sided({ "knee", "thigh", "upperleg" }))
            return side ? Ui::RightKnee : Ui::LeftKnee;
        if (sided({ "elbow", "lowerarm", "forearm" }))
            return side ? Ui::RightElbow : Ui::LeftElbow;
        if (sided({ "shoulder", "upperarm" }))
            return side ? Ui::RightShoulder : Ui::LeftShoulder;
    }
    if (has({ "waist", "hip", "pelvis" }))
        return Ui::Hip;
    if (has({ "chest", "spine", "torso" }))
        return Ui::Chest;
    return Ui::Unknown;
}

// Every connected headset, controller and tracker, for add-ons (fvr.devices()).
static std::vector<addons::DeviceInfo> ReadDevices()
{
    std::vector<addons::DeviceInfo> out;
    vr::IVRSystem* sys = vr::VRSystem();
    if (!sys)
        return out;
    vr::TrackedDevicePose_t poses[vr::k_unMaxTrackedDeviceCount];
    sys->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding, 0, poses, vr::k_unMaxTrackedDeviceCount);
    static const char* kRoles[Ui::RoleCount] = { "hips", "left_foot", "right_foot", "", "chest", "left_knee", "right_knee", "left_elbow",
        "right_elbow", "left_shoulder", "right_shoulder" };
    for (vr::TrackedDeviceIndex_t i = 0; i < vr::k_unMaxTrackedDeviceCount; ++i) {
        if (!sys->IsTrackedDeviceConnected(i))
            continue;
        const vr::ETrackedDeviceClass cls = sys->GetTrackedDeviceClass(i);
        if (cls != vr::TrackedDeviceClass_HMD && cls != vr::TrackedDeviceClass_Controller && cls != vr::TrackedDeviceClass_GenericTracker)
            continue;
        addons::DeviceInfo d;
        vr::ETrackedPropertyError err = vr::TrackedProp_Success;
        auto str = [&](vr::ETrackedDeviceProperty prop) {
            char s[128] = {};
            sys->GetStringTrackedDeviceProperty(i, prop, s, sizeof(s), &err);
            return std::string(s);
        };
        d.model = str(vr::Prop_ModelNumber_String);
        d.id = str(vr::Prop_SerialNumber_String);
        if (cls == vr::TrackedDeviceClass_HMD) {
            d.kind = "headset";
        } else if (cls == vr::TrackedDeviceClass_Controller) {
            d.kind = "controller";
            const vr::ETrackedControllerRole role = sys->GetControllerRoleForTrackedDeviceIndex(i);
            d.role = role == vr::TrackedControllerRole_LeftHand ? "left" : role == vr::TrackedControllerRole_RightHand ? "right" : "";
        } else {
            d.kind = "tracker";
            d.role = kRoles[TrackerRoleFromName(str(vr::Prop_ControllerType_String) + " " + d.id)];
        }
        if (sys->GetBoolTrackedDeviceProperty(i, vr::Prop_DeviceProvidesBatteryStatus_Bool, &err) && err == vr::TrackedProp_Success) {
            const float level = sys->GetFloatTrackedDeviceProperty(i, vr::Prop_DeviceBatteryPercentage_Float, &err);
            if (err == vr::TrackedProp_Success)
                d.battery = std::clamp(level, 0.0f, 1.0f);
            d.charging = sys->GetBoolTrackedDeviceProperty(i, vr::Prop_DeviceIsCharging_Bool);
        }
        d.tracking = poses[i].bPoseIsValid && poses[i].eTrackingResult == vr::TrackingResult_Running_OK;
        out.push_back(std::move(d));
    }
    return out;
}

// Eye mode: where the pop-up waits, from the headset: centred 23 degrees left (1 m out) and 0.06 m up, 0.35 m
// wide. The opened card (956 of 1000 px) then spans ~13.5-32.5 degrees and the chip (the middle 600 px) ~17-29.
// The Quest Pro shows both eyes only out to ~40.7 degrees (left eye tan 1.40 / 0.86) and is only sharp well inside
// that. History (2026-12-09, user): 0.5 m at 33 degrees was half off screen; 0.375 m at 29 degrees still went
// off screen when it opened and the chip was barely visible, tucked in the corner; keep it out of the middle third.
constexpr float kEyePopSide = -0.391f, kEyePopUp = 0.06f, kEyePopAhead = 0.921f, kEyePopWidth = 0.35f;

// Who's talking in Discord (kCardTalk): the top right of your view (the eye-mode pop-up has the top left), riding the
// headset. Its right edge (the chip, the rows hug it) ~27 degrees right of the middle (0.47 m at 0.92 m; both eyes
// see to ~40.7 degrees); rows start ~6 degrees above eye level. History (2026-12-10, user): -0.34 m on the left was
// too close to the middle; +0.44 (edge at ~30 degrees) put the chip too far into the corner.
constexpr float kTalkSide = 0.37f, kTalkUp = -0.05f, kTalkAhead = 0.92f, kTalkWidth = 0.2f;
// Looking at that list for a second turns it into the Voice card in the same spot (smaller than the one the watch
// opens: ~13 to ~27 degrees right, ~9 above to ~15 below eye level); looking away 1.2 s turns it back.
constexpr float kVoiceLookSide = 0.35f, kVoiceLookUp = -0.05f, kVoiceLookWidth = 0.26f;

// A spot riding the headset (side, up, ahead in meters), turned to face the eyes.
static vr::HmdMatrix34_t HeadOffset(float side, float up, float ahead)
{
    const float p[3] = { side, up, -ahead };
    float z[3] = { -p[0], -p[1], -p[2] };
    const float zl = std::sqrt(z[0] * z[0] + z[1] * z[1] + z[2] * z[2]);
    for (float& v : z)
        v /= zl;
    float x[3] = { z[2], 0, -z[0] }; // x = up x z, kept level
    const float xl = std::sqrt(x[0] * x[0] + x[2] * x[2]);
    x[0] /= xl, x[2] /= xl;
    const float y[3] = { z[1] * x[2] - z[2] * x[1], z[2] * x[0] - z[0] * x[2], z[0] * x[1] - z[1] * x[0] }; // y = z x x
    vr::HmdMatrix34_t m{};
    for (int r = 0; r < 3; ++r) {
        m.m[r][0] = x[r];
        m.m[r][1] = y[r];
        m.m[r][2] = z[r];
        m.m[r][3] = p[r];
    }
    return m;
}

// Eye mode with "Follow my head": the pop-up's spot above.
static vr::HmdMatrix34_t EyePopupOffset()
{
    return HeadOffset(kEyePopSide, kEyePopUp, kEyePopAhead);
}

// What of the crop frame a spot on the photo card (its pixels) is on: 1 left, 2 right, 4 top, 8 bottom edge
// (two of them: a corner), 16 inside it (all of it moves), 0 nothing.
static int CropGrab(const Ui::PhotoView& pv, float u, float v)
{
    const ImVec4& r = pv.picture;
    const float w = r.z - r.x, h = r.w - r.y, reach = 34;
    const float x0 = r.x + pv.part.x0 * w, x1 = r.x + pv.part.x1 * w, y0 = r.y + pv.part.y0 * h, y1 = r.y + pv.part.y1 * h;
    if (w <= 0 || h <= 0 || u < x0 - reach || u > x1 + reach || v < y0 - reach || v > y1 + reach)
        return 0;
    const float inX = std::min(reach, (x1 - x0) * 0.3f), inY = std::min(reach, (y1 - y0) * 0.3f); // (a small one keeps a middle)
    const int on = (u < x0 + inX ? 1 : u > x1 - inX ? 2 : 0) | (v < y0 + inY ? 4 : v > y1 - inY ? 8 : 0);
    return on ? on : 16;
}

static caption::Part DragCrop(caption::Part p, int grab, float dx, float dy)
{
    constexpr float kLeast = 0.08f;
    auto snap = [](float f) { return f < 0.008f ? 0.0f : f > 0.992f ? 1.0f : f; };
    if (grab & 16) {
        dx = std::clamp(dx, -p.x0, 1 - p.x1), dy = std::clamp(dy, -p.y0, 1 - p.y1);
        return { p.x0 + dx, p.y0 + dy, p.x1 + dx, p.y1 + dy };
    }
    if (grab & 1)
        p.x0 = snap(std::clamp(p.x0 + dx, 0.0f, p.x1 - kLeast));
    if (grab & 2)
        p.x1 = snap(std::clamp(p.x1 + dx, p.x0 + kLeast, 1.0f));
    if (grab & 4)
        p.y0 = snap(std::clamp(p.y0 + dy, 0.0f, p.y1 - kLeast));
    if (grab & 8)
        p.y1 = snap(std::clamp(p.y1 + dy, p.y0 + kLeast, 1.0f));
    return p;
}

// Our drawing is small, but with a game filling the PC it was last in line: the driver starts us below
// normal (and a panel started by hand gets its starter's priority, once Idle), and at normal GPU priority
// our pictures wait behind the game's. Cards then move smoothly (SteamVR does that) but redraw late.
static void RaisePriority(ID3D11Device* device)
{
    const bool cpu = SetPriorityClass(GetCurrentProcess(), NORMAL_PRIORITY_CLASS) != 0;
    PROCESS_POWER_THROTTLING_STATE full{ PROCESS_POWER_THROTTLING_CURRENT_VERSION, PROCESS_POWER_THROTTLING_EXECUTION_SPEED, 0 };
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &full, sizeof(full)); // (no efficiency mode)
    // D3DKMTSetProcessSchedulingPriorityClass (gdi32): 5 = REALTIME, 4 = HIGH. Realtime, like the driver: measured
    // next to a full GPU (RTX 2060 SUPER, VRChat), high did no better than normal and both had pictures held up for
    // 0.1 to 6 s at times, while the driver's kept coming.
    using SetGpuClassFn = LONG(APIENTRY*)(HANDLE, int);
    const char* gpu = "unchanged";
    if (HMODULE gdi = LoadLibraryW(L"gdi32.dll"))
        if (auto set = reinterpret_cast<SetGpuClassFn>(GetProcAddress(gdi, "D3DKMTSetProcessSchedulingPriorityClass")))
            gpu = set(GetCurrentProcess(), 5) == 0 ? "realtime" : set(GetCurrentProcess(), 4) == 0 ? "high" : gpu;
    ComPtr<IDXGIDevice> dxgi;
    const bool thread = SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) && SUCCEEDED(dxgi->SetGPUThreadPriority(7));
    Log("priority: CPU %s, GPU %s, GPU thread %s", cpu ? "normal" : "unchanged", gpu, thread ? "raised" : "unchanged");
}

// Where the loop's time goes. Says so in the log (at most twice a minute) when the cards redraw late.
class SlowLog
{
public:
    enum Part { Events, Addons, Driver, Cards, Draw, HandOver, Waking, kParts };

    void Init(ID3D11Device* device)
    {
        const D3D11_QUERY_DESC qd{ D3D11_QUERY_EVENT, 0 };
        device->CreateQuery(&qd, m_query.ReleaseAndGetAddressOf());
    }
    void Start() // a new turn of the loop
    {
        const Clock::time_point now = Clock::now();
        if (m_turns++ && Ms(now - m_start) > kSlowTurnMs)
            ++m_slow;
        if (now - m_since > std::chrono::seconds(30)) {
            if (m_slow >= 10 || m_gpuLate >= 10)
                Log("slow: %d of %d turns over %.0f ms, %d of %d pictures over %.0f ms on the GPU (worst %.0f); worst ms: events %.0f, "
                    "add-ons %.0f, driver %.0f, cards %.0f, draw %.0f, hand over %.0f, waking late %.0f",
                    m_slow, m_turns, kSlowTurnMs, m_gpuLate, m_pictures, kSlowGpuMs, m_gpuWorst, m_worst[Events], m_worst[Addons],
                    m_worst[Driver], m_worst[Cards], m_worst[Draw], m_worst[HandOver], m_worst[Waking]);
            m_since = now;
            m_turns = 1, m_slow = m_gpuLate = m_pictures = 0;
            m_gpuWorst = 0;
            std::fill(std::begin(m_worst), std::end(m_worst), 0.0);
        }
        m_start = m_mark = now;
    }
    void Done(Part part) // everything since the last mark was this
    {
        const Clock::time_point now = Clock::now();
        m_worst[part] = std::max(m_worst[part], Ms(now - m_mark));
        m_mark = now;
    }
    void Slept(int askedMs) // since the last mark we slept, asking for this long
    {
        const Clock::time_point now = Clock::now();
        m_worst[Waking] = std::max(m_worst[Waking], Ms(now - m_mark) - askedMs);
        m_mark = now;
    }
    void Drawn(ID3D11DeviceContext* context) // a picture was handed over: when does the GPU finish it?
    {
        if (!m_query || m_waiting)
            return;
        context->End(m_query.Get());
        context->Flush();
        m_drawnAt = Clock::now();
        m_waiting = true;
    }
    void CheckGpu(ID3D11DeviceContext* context) // once a turn (so a time is right to one turn); never waits
    {
        if (!m_waiting || context->GetData(m_query.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_FALSE)
            return;
        m_waiting = false;
        const double ms = Ms(Clock::now() - m_drawnAt);
        ++m_pictures;
        m_gpuLate += ms > kSlowGpuMs;
        m_gpuWorst = std::max(m_gpuWorst, ms);
    }

private:
    using Clock = std::chrono::steady_clock;
    static double Ms(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }
    static constexpr double kSlowTurnMs = 80, kSlowGpuMs = 50; // (a turn asks to sleep up to 50 ms when nothing shows)

    ComPtr<ID3D11Query> m_query;
    bool m_waiting = false;
    Clock::time_point m_start = Clock::now(), m_mark = m_start, m_since = m_start, m_drawnAt;
    int m_turns = 0, m_slow = 0, m_gpuLate = 0, m_pictures = 0;
    double m_gpuWorst = 0, m_worst[kParts] = {};
};

// Whether a card placed in the room can be noticed from here: within ~45 degrees of where the head points,
// no more than 2 m away, and not showing its back (its +Z is the side you see).
static bool CardInSight(const vr::HmdMatrix34_t& head, const float (&pose)[3][4])
{
    float v[3], dist = 0, ahead = 0, facing = 0;
    for (int i = 0; i < 3; ++i) {
        v[i] = pose[i][3] - head.m[i][3];
        dist += v[i] * v[i];
        ahead -= head.m[i][2] * v[i]; // (the head looks down its -Z)
        facing -= pose[i][2] * v[i];
    }
    dist = std::sqrt(dist);
    return dist < 0.05f || (dist <= 2.0f && ahead > 0.707f * dist && facing > 0);
}

int RunOverlay()
{
    g_cardFx = true;
    if (!InitVr(vr::VRApplication_Overlay, 60)) {
        Log("couldn't connect to SteamVR");
        return 1;
    }
    Log("connected to SteamVR");

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (!CreateDevice(&device, &context))
        return 1;
    RaisePriority(device.Get());
    SlowLog slow;
    slow.Init(device.Get());

    vr::VROverlayHandle_t overlay = vr::k_ulOverlayHandleInvalid, thumbnail = vr::k_ulOverlayHandleInvalid;
    const vr::EVROverlayError created = vr::VROverlay()->CreateDashboardOverlay(kOverlayKey, "FragmentsVR", &overlay, &thumbnail);
    Log("dashboard overlay: %s", vr::VROverlay()->GetOverlayErrorNameFromEnum(created));
    EnsurePlaySpace();
    if (created != vr::VROverlayError_None)
        return 1;
    vr::VROverlay()->SetOverlayWidthInMeters(overlay, 2.6f);
    vr::VROverlay()->SetOverlayInputMethod(overlay, vr::VROverlayInputMethod_Mouse);
    const vr::HmdVector2_t scale = { { static_cast<float>(kPanelWidth), static_cast<float>(kPanelHeight) } };
    vr::VROverlay()->SetOverlayMouseScale(overlay, &scale);
    vr::VROverlay()->SetOverlayFlag(overlay, vr::VROverlayFlags_SendVRSmoothScrollEvents, true);
    vr::VROverlay()->SetOverlayFromFile(thumbnail, (ExeDir() / "fvr_settings_icon.png").string().c_str());

    Offscreen panel;
    if (!panel.Create(device.Get()))
        return 1;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    SetupStyle(26.0f);
    ImGui_ImplDX11_Init(device.Get(), context.Get());
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(kPanelWidth), static_cast<float>(kPanelHeight));
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    io.ConfigInputTrickleEventQueue = false; // we draw on demand: take a whole input burst per frame
    Ui ui;
    LoadLogo(device.Get(), ui);

    // Add-ons and their wrist display: a small overlay on the left controller, like a watch.
    addons::Host addonHost;
    addonHost.SetLogger([](const std::string& line) { Log("%s", line.c_str()); });
    addonHost.SetDevices(ReadDevices); // fvr.devices()
    addonHost.Start(ExeDir() / "addons");
    ui.addons = &addonHost;
    ui.wrist = LoadWrist(addonHost.Folder());
    // Notifications: Windows and apps, collected on their own threads (alerts.h).
    alerts::Store alertStore;
    std::string questUpdateSeen; // the driver's questAppUpdate last looked at (pop-up once per update)
    alertStore.Start(addonHost.Folder());
    ui.alerts = &alertStore;
    discord::Client discordVoice; // (idle until a Discord app is set up: see discord_voice.h)
    discordVoice.Start();
    ui.discord = &discordVoice;
    // Play space tools (space drag, gravity, floor, saved spots) and the body-tracking view.
    playspace::Engine playEngine;
    // While Space drag / rotate moves the room, the loop runs ~250 times a second (not ~64), so
    // the room moves in small even steps instead of judder against the headset's frames.
    auto PlayMoving = [&] { return playEngine.Dragging() || playEngine.Spinning(); };
    playEngine.log = [](const char* line) { Log("%s", line); };
    playEngine.driver = [](const std::string& cmd) {
        char reply[256] = {};
        if (vr::IVRDebug* debug = vr::VRDebug())
            debug->DriverDebugRequest(vr::k_unTrackedDeviceIndex_Hmd, cmd.c_str(), reply, sizeof(reply));
        return std::string(reply);
    };
    playEngine.Init(addonHost.Folder(), true);
    playEngine.buzz = [](int hand) {
        char reply[16];
        if (vr::IVRDebug* debug = vr::VRDebug())
            debug->DriverDebugRequest(vr::k_unTrackedDeviceIndex_Hmd, hand ? "buzz 1" : "buzz 0", reply, sizeof(reply));
    };
    ui.play = &playEngine;
    auto lastPlay = std::chrono::steady_clock::now(), lastBody = lastPlay;
    Offscreen hudTexture;
    hudTexture.Create(device.Get(), kHudWidth, kHudHeight);
    vr::VROverlayHandle_t hud = vr::k_ulOverlayHandleInvalid;
    vr::VROverlay()->CreateOverlay(kHudKey, "FragmentsVR add-ons", &hud);
    uint64_t hudShownVersion = 0, hudShownWrist = 0, wristPlaced = 0;
    uint64_t panelWristSeen = 0; // the watch settings the panel's texture was last drawn with
    auto panelDrawnAt = std::chrono::steady_clock::now();
    bool hudShown = false;
    std::error_code ec;
    auto wristFileTime = std::filesystem::last_write_time(addonHost.Folder() / "wrist.ini", ec);
    auto lastHudPlace = std::chrono::steady_clock::now() - std::chrono::seconds(10);
    // Grabbing the wrist display (SteamVR menu open): the other hand's grip, from the driver.
    vr::HmdMatrix34_t grabOffset{};
    bool gripWasDown = false;
    // Each hand's laser was on a popped-out card last frame: gripping then moves the card, never
    // the watch (a card just popped out still floats right over the watch).
    bool aimsAtFloatingCard[2] = {};
    const int watchPage = static_cast<int>(std::find_if(std::begin(kPages), std::end(kPages),
                                               [](const char* p) { return std::strcmp(p, "Watch") == 0; }) - std::begin(kPages));
    // The watch: what's playing (its own thread), the time, batteries.
    media::Player player;
    player.log = [](const std::string& line) { Log("%s", line.c_str()); };
    player.Start();
    ui.player = &player;
    // The soundboard: sounds into the Steam mic, from the watch's soundboard card.
    sb::Board board;
    board.Start();
    ui.board = &board;
    // The frame gesture: both hands held up like a camera frame takes a picture.
    photo::Camera camera;
    if (!camera.Init(device.Get(), context.Get()))
        Log("photo: couldn't set up the viewfinder");
    bool cameraBusy = false;
    yt::Client youtube; // (its threads stop when RunOverlay returns)
    ui.youtube = &youtube;
    uint64_t youtubeSeen = 0;
    uint64_t soundsSeen = 0;
    const int audioPage = static_cast<int>(std::find_if(std::begin(kPages), std::end(kPages),
                                               [](const char* p) { return std::strcmp(p, "Audio") == 0; }) - std::begin(kPages));
    int micGlowStep = -1;
    auto micLevelAt = std::chrono::steady_clock::now();
    // Lyrics (Watch page switch, off by default): its thread only starts once they're wanted.
    lyrics::Fetcher lyricsFetch;
    lyricsFetch.log = [](const std::string& line) { Log("%s", line.c_str()); };
    bool lyricsStarted = false;
    uint64_t lyricsSeen = 0;
    long long mediaTick = -1; // the playing song's second + lyric line last drawn
    uint64_t mediaSeen = 0, watchVersion = 1, hudShownWatch = 0;
    uint64_t watchOnlyBumps = 0; // the watch's own redraws (mic glow, ink): not the Now playing card's
    const uint64_t sessionStart = SteamVrStartTime(); // the watch's "in VR" timer counts from here
    // The watch's cards (performance, add-on panels, media, soundboard, files, keyboard, photo, pop-up,
    // notifications): each its own overlay and texture, above the
    // watch or popped out into the room.
    struct CardRuntime
    {
        Offscreen texture;
        vr::VROverlayHandle_t overlay = vr::k_ulOverlayHandleInvalid;
        bool shown = false;
        uint64_t version = 1, shownVersion = 0;
        uint64_t watchSeen = 0;   // Now playing: the watch content it last drew
        vr::HmdMatrix34_t popFrom{}; // popping off the watch: where it started (it ends at its pose)
        vr::HmdMatrix34_t returnFrom{}; // flying back to the watch: where it started, and its width
        float returnWidth = 0;
        float placedTop = -1;     // attached: the watch card top it was placed for
        vr::TrackedDeviceIndex_t placedHand = vr::k_unTrackedDeviceIndexInvalid; // ... and the controller it rides
        uint64_t placedFor = 0;   // ... and the wrist settings version
        bool placedFloating = false, moved = true;
        int holder = -1, scaler = -1; // hands dragging / resizing it
        vr::TrackedDeviceIndex_t holderDevice = vr::k_unTrackedDeviceIndexInvalid; // it rides this controller while held
        bool onHand = false;          // placed relative to that controller right now
        // Two hands holding: the spot each hand gripped, fixed in that hand's coordinates
        // (where its pointer was on the card), and the card as it was when the second hand
        // gripped. The card moves, turns and scales so both spots stay under their pointers.
        float pin[2][3] = {};
        float pinStart[2][3] = {};
        vr::HmdMatrix34_t twoHandStart{};
        float twoHandStartWidth = 0;
        vr::HmdMatrix34_t grabOffset{};
        // What SteamVR was last told (each Set* is a call into vrserver: sent only on a change).
        float wantAlpha = 1, sentAlpha = -1; // its own, and that times camera.Others()
        int headAs = 0;               // riding the headset as: 0 no, 1 voice, 2 talk, 3 pop-up
        float headWidth = 0;
        vr::HmdMatrix34_t headRel{};
    } cardRt[kCardCount];
    for (int k = 0; k < kCardCount; ++k) {
        cardRt[k].texture.Create(device.Get(), CardW(k), CardH(k));
        vr::VROverlay()->CreateOverlay(kCardKeys[k], k == kCardStats ? "FragmentsVR performance" : k == kCardMedia ? "FragmentsVR now playing" : k == kCardSound ? "FragmentsVR soundboard" : k == kCardFiles ? "FragmentsVR files" : k == kCardKeyboard ? "FragmentsVR keyboard" : k == kCardPhoto ? "FragmentsVR photo" : k == kCardPopup ? "FragmentsVR notification" : k == kCardAlerts ? "FragmentsVR notifications" : k == kCardVoice ? "FragmentsVR voice" : k == kCardTalk ? "FragmentsVR talking" : k == kCardButtons ? "FragmentsVR buttons" : "FragmentsVR people", &cardRt[k].overlay);
    }
    perf::Probe probe;
    perf::GpuLog gpuLog;
    gpuLog.Start(Log);
    uint64_t filesSeen = 0; // the Files card's content, as last drawn
    // The Files card's list: the hand that pulled the trigger on it (-1 = none), where, and on
    // which item (-1 = empty space). Let go without moving = press it; move = selection rectangle.
    int filesHand = -1, filesRow = -1;
    ImVec2 filesFrom{};
    bool filesTrigWas[2] = {}, filesStickWas = false;
    uint64_t addonPanelSeen = 0;                     // add-on panel content, as last drawn
    struct { const addons::Addon* addon = nullptr; std::string id; } slotWas[kPanelSlots]; // to notice a panel opening
    bool addonClosePending[kPanelSlots] = {}; // closed from the watch: tell the add-on once the turn-off has played
    auto lastBatteryPoll = std::chrono::steady_clock::now() - std::chrono::seconds(10);
    float hudAlpha = -1; // faded in while you look at it (lookToShow)
    float hudSent = -1;  // ... times camera.Others(), as SteamVR was told
    bool triggerWasDown[2] = {}, gripWasDownHand[2] = {};
    int keyHeld[2] = { -1, -1 }, keyRepeats[2] = {}; // a keyboard key held down (it repeats)
    // The soundboard card's progress bar or volume bar being dragged (trigger held): by which
    // hand, which bar, and the last value sent (the sound / volume follows a few times a second
    // while dragging, then exactly on release).
    int scrubHand = -1, scrubTarget = -1;
    float scrubSent = -1;
    auto scrubSentAt = std::chrono::steady_clock::now();
    auto keyHeldAt = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point keyHeldAtHand[2] = { keyHeldAt, keyHeldAt };
    uint64_t keysSeen = 0; // the keyboard, as last drawn
    uint64_t photoThumbsSeen = 0; // the photo card's picture, as last drawn
    bool photoArmedWas = false, photoMessageWas = false;
    // Notifications: the pop-ups waiting their turn (ids, oldest first), the shown one's time left
    // (seconds) and how long you've been looking at it; the store as the list card / watch last drew it.
    std::deque<uint64_t> popQueue;
    float popLeft = 0, popLook = 0;
    // Eye mode (eye tracking): the driver's gaze (head space, from "grips") and when it last came,
    // whether the pop-up showing was placed for the eyes (at the left), how long the eyes have been
    // off it, and per hand whether its trigger / grip was let go while the eyes were on it (only
    // then is it ours: a trigger already held in the game stays the game's).
    float gazeDir[3] = {};
    double gazeAt = -1;
    bool popEyes = false, eyeTrigArmed[2] = {}, eyeGripArmed[2] = {};
    // The Voice card opened by looking at the talking list (riding the headset), and the eyes on it.
    bool voiceByLook = false, voiceTrigArmed[2] = {};
    bool voiceHeadLocked = false; // its overlay rides the headset (opened by a look; kept while its turn-off plays)
    float talkLook = 0, voiceAway = 0;
    bool popHead = false; // eye mode with "Follow my head": the pop-up rides the headset (EyePopupOffset)
    float popAway = 0;
    uint64_t alertsSeen = 0;
    uint64_t voiceSeen = 0;
    bool alertsListWas = false;
    struct KeyAim { int key = -1; std::chrono::steady_clock::time_point at; };
    constexpr int kKeyTrail = 32; // each hand's recent keyboard keys (~0.3 s at 90 Hz)
    KeyAim keyTrail[2][kKeyTrail] = {};
    int keyTrailAt[2] = {};
    bool blinkWas = false;  // the typing caret's blink
    bool captionWanted = false, captionMake = false, captionWas = false; // a photo's caption: start typing it / make it
    bool cropMake = false;
    int cropHand = -1, cropGrab = 0; // dragging the crop frame: which hand, what of it (CropGrab), from where
    ImVec2 cropFrom{};
    caption::Part cropWas;
    // Each controller's laser tip, relative to the controller (see ControllerTip).
    vr::TrackedDeviceIndex_t tipDevice[2] = { vr::k_unTrackedDeviceIndexInvalid, vr::k_unTrackedDeviceIndexInvalid };
    vr::HmdMatrix34_t tipOffset[2] = { { { { 1, 0, 0, 0 }, { 0, 1, 0, -0.01f }, { 0, 0, 1, -0.10f } } },
        { { { 1, 0, 0, 0 }, { 0, 1, 0, -0.01f }, { 0, 0, 1, -0.10f } } } };
    bool tipFound[2] = {};
    auto tipTried = std::chrono::steady_clock::now();
    auto pressedAt = std::chrono::steady_clock::now(), lastFade = pressedAt, cardPressedAt = pressedAt;
    auto saveWrist = [&] {
        SaveWrist(addonHost.Folder(), ui.wrist);
        wristFileTime = std::filesystem::last_write_time(addonHost.Folder() / "wrist.ini", ec);
    };
    auto submitHud = [&] {
        vr::Texture_t t{ hudTexture.texture.Get(), vr::TextureType_DirectX, vr::ColorSpace_Auto };
        vr::VROverlay()->SetOverlayTexture(hud, &t);
        hudShownVersion = addonHost.HudVersion();
        hudShownWrist = ui.wristVersion;
        hudShownWatch = watchVersion;
    };

    DriverLink link;
    link.Start();
    // Problems nobody in VR can see (the only headset can't connect): a Windows notification.
    notify::Start();
    auto lastNotice = std::chrono::steady_clock::now() - std::chrono::seconds(10);
    auto last = std::chrono::steady_clock::now();
    auto lastInput = last - std::chrono::seconds(10);
    bool running = true, wasVisible = false, drawnOnce = false;
    g_updater.AllowPanelOnly();
    if (!g_updaterStarted) {
        g_updaterStarted = true;
        g_updater.Init();
    }
    // Back from a panel-only update: the dashboard lost our tab when the old panel quit. Show it again, if the
    // dashboard is still open.
    if (g_updater.Get().resultLive && vr::VROverlay()->IsDashboardVisible())
        vr::VROverlay()->ShowDashboard(kOverlayKey);
    while (running) {
        if (g_quitForUpdate) {
            Log("quitting for a panel-only update");
            break;
        }
        slow.Start();
        slow.CheckGpu(context.Get());
        vr::VREvent_t ev;
        while (vr::VRSystem()->PollNextEvent(&ev, sizeof(ev))) {
            if (ev.eventType == vr::VREvent_Quit) {
                vr::VRSystem()->AcknowledgeQuit_Exiting();
                running = false;
            }
        }
        if (std::chrono::steady_clock::now() - lastNotice > std::chrono::seconds(2)) {
            lastNotice = std::chrono::steady_clock::now();
            SweepThumbTextures();
            VoiceSync(link, ui); // (with the dashboard closed too: Voice Lab may have saved the voice in use)
            char reply[128] = {};
            if (vr::IVRDebug* debug = vr::VRDebug())
                debug->DriverDebugRequest(vr::k_unTrackedDeviceIndex_Hmd, "questapp", reply, sizeof(reply));
            notify::Update(std::strstr(reply, "questAppNeedsUsb=1") ? notify::Kind::OldQuestApp
                           : std::strstr(reply, "questAppNewer=1")  ? notify::Kind::NewerQuestApp
                                                                     : notify::Kind::None);
        }
        bool hadInput = false;
        while (vr::VROverlay()->PollNextOverlayEvent(overlay, &ev, sizeof(ev))) {
            hadInput = true;
            switch (ev.eventType) {
            case vr::VREvent_MouseMove:
                io.AddMousePosEvent(ev.data.mouse.x, kPanelHeight - ev.data.mouse.y); // overlay origin is bottom-left
                break;
            case vr::VREvent_MouseButtonDown:
            case vr::VREvent_MouseButtonUp:
                io.AddMousePosEvent(ev.data.mouse.x, kPanelHeight - ev.data.mouse.y);
                io.AddMouseButtonEvent(ev.data.mouse.button == vr::VRMouseButton_Right ? 1 : 0,
                    ev.eventType == vr::VREvent_MouseButtonDown);
                break;
            case vr::VREvent_ScrollSmooth:
                // Scrolled by RenderTo, not ImGui's wheel: ImGui's wheel lock runs out with the stick's tiny
                // steps but the page keeps owning the wheel, so each row passing under the laser (another
                // window) got nothing until the stick was let go. Vertical only.
                ui.wheel += ev.data.scroll.ydelta;
                break;
            case vr::VREvent_FocusLeave:
                io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
                break;
            default:
                break;
            }
        }
        if (!running)
            break;

        const bool visible = vr::VROverlay()->IsOverlayVisible(overlay) || vr::VROverlay()->IsActiveDashboardOverlay(overlay);
        const auto now = std::chrono::steady_clock::now();
        if (visible != wasVisible)
            Log(visible ? "tab opened" : "tab closed");
        link.SetWanted(visible);
        link.SetLevelsWanted((visible && ui.page == audioPage) || ui.levelsForWatch);

        slow.Done(SlowLog::Events);
        addonHost.Update();
        slow.Done(SlowLog::Addons);
        TakeAddonNotifications(addonHost, alertStore);
        {
            // A newer Quest app just reached the headset: it installs only when FragmentsVR is closed
            // there, and nothing in the headset says so.
            const std::string update = link.QuestAppUpdate();
            if (update != questUpdateSeen) {
                if (update.rfind("sent ", 0) == 0) {
                    alerts::Alert a;
                    a.source = alerts::Source::Apps;
                    a.app = "FragmentsVR";
                    a.title = "Quest app update ready";
                    a.body = "It installs the next time you close FragmentsVR on your Quest. Open it again after that.";
                    a.key = "fvr\x1fquest-update\x1f" + update;
                    alertStore.Post(std::move(a));
                    Log("Quest app update %s: pop-up shown", update.c_str() + 5);
                }
                questUpdateSeen = update;
            }
        }
        const bool alertsChanged = alertStore.Update(); // (the tab's list and the bell's dot)
        const bool dashboardOpen = vr::VROverlay()->IsDashboardVisible();
        const bool adjusting = dashboardOpen && visible && ui.page == watchPage;
        // Our driver's controller input (grips, triggers, buttons, driver-space poses, gaze): asked for
        // ONCE per loop and read by the play space, the watch grab and the pointers below (each ask is
        // a blocking round trip through vrserver).
        char gripsReply[512] = {}; // (the gaze comes last: the whole reply is ~280 characters)
        if (vr::IVRDebug* debug = vr::VRDebug())
            debug->DriverDebugRequest(vr::k_unTrackedDeviceIndex_Hmd, "grips", gripsReply, sizeof(gripsReply));
        slow.Done(SlowLog::Driver);
        vr::HmdMatrix34_t headNow{}; // the head (standing), for "is this card in view" below
        bool headNowValid = false;
        {
            // ---- Play space: hands and head in the raw tracking universe + the buttons from our driver.
            playspace::Frame f;
            f.dashboardOpen = dashboardOpen;
            f.dt = std::clamp(std::chrono::duration<float>(now - lastPlay).count(), 0.001f, 0.1f);
            lastPlay = now;
            vr::IVRSystem* sys = vr::VRSystem();
            vr::TrackedDevicePose_t raw[vr::k_unMaxTrackedDeviceCount];
            // Predicted to when this frame reaches your eyes, so the room turns in step with what you see.
            float ahead = 0;
            {
                float sinceVsync = 0, hz = 0, toPhotons = 0;
                DisplayTiming(sys, &hz, &toPhotons);
                if (hz > 1 && sys->GetTimeSinceLastVsync(&sinceVsync, nullptr))
                    ahead = std::clamp(1.0f / hz - sinceVsync + toPhotons, 0.0f, 0.1f);
            }
            sys->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseRawAndUncalibrated, ahead, raw, vr::k_unMaxTrackedDeviceCount);
            if (raw[vr::k_unTrackedDeviceIndex_Hmd].bPoseIsValid) {
                f.hasHead = true;
                std::memcpy(f.head.m, raw[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking.m, sizeof(f.head.m));
            }
            for (int h = 0; h < 2; ++h) {
                const vr::TrackedDeviceIndex_t d = sys->GetTrackedDeviceIndexForControllerRole(
                    h ? vr::TrackedControllerRole_RightHand : vr::TrackedControllerRole_LeftHand);
                if (d < vr::k_unMaxTrackedDeviceCount && raw[d].bPoseIsValid) {
                    f.hasHand[h] = true;
                    std::memcpy(f.hand[h].m, raw[d].mDeviceToAbsoluteTracking.m, sizeof(f.hand[h].m));
                }
            }
            const char* reply = gripsReply;
            float in[8] = {};
            unsigned buttons[2] = {};
            int used = 0;
            if (std::sscanf(reply, "%f %f %f %f %f %f %f %f %u %u%n", &in[0], &in[1], &in[2], &in[3], &in[4], &in[5], &in[6], &in[7],
                    &buttons[0], &buttons[1], &used) >= 10) {
                f.in.valid = true;
                f.in.grip[0] = in[0], f.in.grip[1] = in[1], f.in.trigger[0] = in[2], f.in.trigger[1] = in[3];
                f.in.buttons[0] = buttons[0], f.in.buttons[1] = buttons[1];
                // Newer drivers add the head and hands in driver space (before Space rotate's
                // tilt): Space rotate must not feel its own tilt.
                int ok[3];
                float pq[3][7];
                const char* rest = reply + used;
                bool all = true;
                for (int d = 0; d < 3 && all; ++d) {
                    int n = 0;
                    all = std::sscanf(rest, "%d %f %f %f %f %f %f %f%n", &ok[d], &pq[d][0], &pq[d][1], &pq[d][2], &pq[d][3], &pq[d][4], &pq[d][5],
                              &pq[d][6], &n) == 8;
                    rest += n;
                }
                if (all && !playEngine.UsesSteamTilt()) {
                    auto toMat = [](const float* v, playspace::Mat* m) {
                        const float w = v[3], x = v[4], y = v[5], z = v[6];
                        float (*r)[4] = m->m;
                        r[0][0] = 1 - 2 * (y * y + z * z), r[0][1] = 2 * (x * y - z * w), r[0][2] = 2 * (x * z + y * w);
                        r[1][0] = 2 * (x * y + z * w), r[1][1] = 1 - 2 * (x * x + z * z), r[1][2] = 2 * (y * z - x * w);
                        r[2][0] = 2 * (x * z - y * w), r[2][1] = 2 * (y * z + x * w), r[2][2] = 1 - 2 * (x * x + y * y);
                        r[0][3] = v[0], r[1][3] = v[1], r[2][3] = v[2];
                    };
                    f.driverSpace = true;
                    f.hasHead = ok[0] != 0;
                    if (f.hasHead)
                        toMat(pq[0], &f.head);
                    for (int h = 0; h < 2; ++h) {
                        f.hasHand[h] = ok[1 + h] != 0;
                        if (f.hasHand[h])
                            toMat(pq[1 + h], &f.hand[h]);
                    }
                }
            }
            playEngine.Update(f);
            std::string note;
            if (playEngine.TakeNotice(&note)) {
                ui.playNotice = note;
                ui.playNoticeAt = ImGui::GetTime();
            }

            // ---- Body view (Overview page), ~30 times a second, only while that page is showing.
            if (visible && ui.page == 0 && now - lastBody > std::chrono::milliseconds(33)) {
                lastBody = now;
                vr::TrackedDevicePose_t st[vr::k_unMaxTrackedDeviceCount];
                sys->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding, 0, st, vr::k_unMaxTrackedDeviceCount);
                Ui::BodyView& b = ui.body;
                b.trackers.clear();
                b.valid = st[vr::k_unTrackedDeviceIndex_Hmd].bPoseIsValid;
                if (b.valid) {
                    const vr::HmdMatrix34_t& E = st[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking;
                    b.head[0] = E.m[0][3], b.head[1] = E.m[1][3], b.head[2] = E.m[2][3];
                    float fx = -E.m[0][2], fz = -E.m[2][2];
                    const float len = std::sqrt(fx * fx + fz * fz);
                    if (len > 0.2f) { // looking straight up or down: keep the last facing
                        b.headFwd[0] = fx / len, b.headFwd[1] = fz / len;
                    }
                    for (int h = 0; h < 2; ++h) {
                        const vr::TrackedDeviceIndex_t d = sys->GetTrackedDeviceIndexForControllerRole(
                            h ? vr::TrackedControllerRole_RightHand : vr::TrackedControllerRole_LeftHand);
                        b.hand[h] = d < vr::k_unMaxTrackedDeviceCount && st[d].bPoseIsValid;
                        if (b.hand[h])
                            for (int a = 0; a < 3; ++a)
                                b.handPos[h][a] = st[d].mDeviceToAbsoluteTracking.m[a][3];
                    }
                    for (vr::TrackedDeviceIndex_t d = 0; d < vr::k_unMaxTrackedDeviceCount; ++d) {
                        if (!sys->IsTrackedDeviceConnected(d) || sys->GetTrackedDeviceClass(d) != vr::TrackedDeviceClass_GenericTracker ||
                            !st[d].bPoseIsValid)
                            continue;
                        Ui::BodyView::Tracker t;
                        for (int a = 0; a < 3; ++a)
                            t.p[a] = st[d].mDeviceToAbsoluteTracking.m[a][3];
                        vr::ETrackedPropertyError err = vr::TrackedProp_Success;
                        // The role is in its controller type (Vive trackers: "vive_tracker_left_knee", set in
                        // SteamVR's Manage Trackers) or its serial (SlimeVR: "human://LEFT_KNEE").
                        std::string names;
                        for (vr::ETrackedDeviceProperty prop : { vr::Prop_ControllerType_String, vr::Prop_SerialNumber_String }) {
                            char s[128] = {};
                            sys->GetStringTrackedDeviceProperty(d, prop, s, sizeof(s), &err);
                            names += s;
                            names += ' ';
                        }
                        // No guessing from where it is: a kick puts a foot at hip height and the
                        // figure mixes up limbs. Without a role it's listed, not placed.
                        t.role = TrackerRoleFromName(names);
                        if (sys->GetBoolTrackedDeviceProperty(d, vr::Prop_DeviceProvidesBatteryStatus_Bool, &err))
                            t.battery = std::clamp(sys->GetFloatTrackedDeviceProperty(d, vr::Prop_DeviceBatteryPercentage_Float, &err), 0.0f, 1.0f);
                        b.trackers.push_back(std::move(t));
                    }
                }
            }
        }
        // The soundboard's sounds and what's playing (the watch's card and the Audio page).
        bool soundsRedraw = false; // the panel's Audio page / Add sounds browser shows them too
        if (board.Version() != soundsSeen) {
            soundsSeen = board.Version();
            ui.sounds = board.List();
            ui.soundState = board.State();
            ++cardRt[kCardSound].version;
            soundsRedraw = true;
        } else if (ui.soundState.index >= 0 || ui.soundState.previewIndex >= 0 || !ui.soundState.file.empty()) {
            ui.soundState = board.State(); // the playing pad's progress bar, a preview's ring
            ++cardRt[kCardSound].version;
            soundsRedraw = visible && ui.page == audioPage;
        }
        {
            // Removing sounds on the watch card: Edit ends by itself after 12 s untouched (or the
            // card closing), a pad waiting for its second tap after 4 s, and the note after 4 s.
            const double t = media::SteadyNow();
            bool changed = false;
            if (ui.soundEdit && (t - ui.soundEditAt > 12.0 || !ui.wrist.cards[kCardSound].open || ui.sounds.empty()))
                ui.soundEdit = false, ui.soundAsk.clear(), changed = true;
            if (!ui.soundAsk.empty() && t - ui.soundAskAt > 4.0)
                ui.soundAsk.clear(), changed = true;
            if (!ui.soundNote.empty() && t - ui.soundNoteAt > 4.0)
                ui.soundNote.clear(), changed = true;
            if (changed) {
                ++cardRt[kCardSound].version;
                soundsRedraw = true;
            }
        }
        if (std::string m = board.TakeMessage(); !m.empty()) { // "Added X", from the Files card's buttons
            Log("soundboard: %s", m.c_str());
            ui.soundNote = m; // (the watch card and the Audio page show it for a moment)
            ui.soundNoteAt = media::SteadyNow();
            ++cardRt[kCardSound].version;
            if (ui.files.IsOpen()) {
                ui.files.Say(std::move(m));
                ui.files.Refresh(); // a copy or removal changed the folder
            }
            soundsRedraw = true;
        }
        // The watch's content: the clock each minute, media as it changes, batteries every 2 s.
        if (ui.wrist.watch) {
            std::string time, date;
            FormatClock(&time, &date);
            std::string session = SessionLength(sessionStart);
            if (time != ui.watch.time || date != ui.watch.date || session != ui.watch.session) {
                ui.watch.time = time;
                ui.watch.date = date;
                ui.watch.session = std::move(session);
                ++watchVersion;
            }
            if (player.Version() != mediaSeen) {
                mediaSeen = player.Version();
                ui.watch.media = player.Get();
                SetMediaArt(device.Get(), ui, ui.watch.media.art);
                ++watchVersion;
            }
            const media::NowPlaying& np = ui.watch.media;
            if (ui.wrist.media && ui.wrist.lyrics && np.available && !np.title.empty()) {
                if (!lyricsStarted) {
                    lyricsFetch.Start();
                    lyricsStarted = true;
                }
                lyricsFetch.Want(np.title, np.artist, np.album, np.duration);
                if (lyricsFetch.Version() != lyricsSeen) {
                    lyricsSeen = lyricsFetch.Version();
                    ui.watch.lyrics = lyricsFetch.Get();
                    ++watchVersion;
                }
            } else if (ui.watch.lyrics) {
                ui.watch.lyrics = nullptr;
                lyricsSeen = 0;
                ++watchVersion;
            }
            if (media::SteadyNow() - ui.lyricChangedAt < kLyricSlideSeconds + 0.05)
                ++watchVersion; // a lyric line is sliding: every frame
            // While a song plays, redraw as its second (progress bar), lyric line or sung words change.
            if (ui.wrist.media && np.available && np.playing && (np.duration > 0 || ui.watch.lyrics)) {
                const double pos = np.PositionNow(media::SteadyNow());
                // Lyrics with word timings: 8 times a second, for the words lighting up as they're sung.
                const bool words = ui.wrist.lyrics && ui.watch.lyrics && ui.watch.lyrics->found && lyrics::HasWordTimings(*ui.watch.lyrics);
                const int line = ui.wrist.lyrics && ui.watch.lyrics && ui.watch.lyrics->found ? lyrics::LineAt(*ui.watch.lyrics, pos + 0.25) : -1;
                const long long tick = static_cast<long long>(pos * (words ? 8 : 1)) * 100000 + line;
                if (tick != mediaTick) {
                    mediaTick = tick;
                    ++watchVersion;
                }
            }
            // Mic mute: the driver's micMuted setting (older drivers don't have it: no button).
            {
                const SettingRow* r = link.connected ? FindSetting(link, "micMuted") : nullptr;
                const bool available = r != nullptr, muted = r && r->value > 0.5f;
                if (available != ui.micAvailable || muted != ui.micMuted) {
                    ui.micAvailable = available;
                    ui.micMuted = muted;
                    ++watchVersion;
                }
                // The button's glow follows your voice: fast rise, slow fall, redrawn in steps.
                const float dtm = std::clamp(std::chrono::duration<float>(now - micLevelAt).count(), 0.0f, 0.25f);
                micLevelAt = now;
                ui.micLevel = ui.levelsForWatch ? std::max(link.Level("micRms"), ui.micLevel - 30.0f * dtm) : -100.0f;
                const int step = available && !muted ? static_cast<int>(std::clamp((ui.micLevel + 50.0f) / 35.0f, 0.0f, 1.0f) * 8) : -1;
                if (step != micGlowStep) {
                    micGlowStep = step;
                    ++watchVersion;
                    ++watchOnlyBumps;
                }
            }
            if (now - lastBatteryPoll > std::chrono::seconds(2)) {
                lastBatteryPoll = now;
                std::vector<Ui::Battery> batteries = ReadBatteries();
                if (batteries != ui.watch.batteries) {
                    ui.watch.batteries = std::move(batteries);
                    ++watchVersion;
                }
            }
        }
        if (adjusting != ui.wristAdjusting) {
            ui.wristAdjusting = adjusting;
            ++ui.wristVersion;
        }
        if (hud != vr::k_ulOverlayHandleInvalid && !ui.wristGrabbed &&
            (now - lastHudPlace > std::chrono::seconds(1) || ui.wristVersion != wristPlaced)) {
            lastHudPlace = now;
            // Changed in the desktop window (another process)? Pick that up.
            const auto t = std::filesystem::last_write_time(addonHost.Folder() / "wrist.ini", ec);
            if (!ec && t != wristFileTime) {
                wristFileTime = t;
                const bool preview = ui.wrist.preview;
                const WristSettings::Card filesCard = ui.wrist.cards[kCardFiles], keysCard = ui.wrist.cards[kCardKeyboard], photoCard = ui.wrist.cards[kCardPhoto], popupCard = ui.wrist.cards[kCardPopup], alertsCard = ui.wrist.cards[kCardAlerts], buttonsCard = ui.wrist.cards[kCardButtons]; // (not from the file: open while in use)
                ui.wrist = LoadWrist(addonHost.Folder());
                ui.wrist.cards[kCardFiles] = filesCard;
                ui.wrist.cards[kCardKeyboard] = keysCard;
                ui.wrist.cards[kCardPhoto] = photoCard;
                ui.wrist.cards[kCardPopup] = popupCard;
                ui.wrist.cards[kCardAlerts] = alertsCard;
                ui.wrist.cards[kCardButtons] = buttonsCard;
                ui.wrist.preview = preview;
                ++ui.wristVersion;
            }
            wristPlaced = ui.wristVersion;
            // Follow the chosen hand's controller (it can reconnect under another index);
            // hide when there's nothing to show.
            const vr::TrackedDeviceIndex_t hand = vr::VRSystem()->GetTrackedDeviceIndexForControllerRole(
                ui.wrist.hand > 0.5f ? vr::TrackedControllerRole_RightHand : vr::TrackedControllerRole_LeftHand);
            const bool want = (ui.wrist.watch || addonHost.HasHud() || ui.wrist.preview) && hand != vr::k_unTrackedDeviceIndexInvalid;
            if (want) {
                const vr::HmdMatrix34_t pose = HudOverlayTransform(ui.wrist);
                vr::VROverlay()->SetOverlayWidthInMeters(hud, ui.wrist.size / 100.0f);
                vr::VROverlay()->SetOverlayTransformTrackedDeviceRelative(hud, hand, &pose);
            }
            if (want != hudShown) {
                hudShown = want;
                want ? vr::VROverlay()->ShowOverlay(hud) : vr::VROverlay()->HideOverlay(hud);
            }
        }
        // Grab it with the other hand while the SteamVR menu is open: it follows that hand,
        // keeping the offset and angle you grabbed it at; letting go saves where it is now,
        // relative to the wrist.
        if (hud != vr::k_ulOverlayHandleInvalid && hudShown && dashboardOpen) {
            const bool right = ui.wrist.hand > 0.5f;
            const vr::TrackedDeviceIndex_t watch = vr::VRSystem()->GetTrackedDeviceIndexForControllerRole(
                right ? vr::TrackedControllerRole_RightHand : vr::TrackedControllerRole_LeftHand);
            const vr::TrackedDeviceIndex_t other = vr::VRSystem()->GetTrackedDeviceIndexForControllerRole(
                right ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand);
            float grips[2] = {};
            std::sscanf(gripsReply, "%f %f", &grips[0], &grips[1]);
            const float grip = grips[right ? 0 : 1]; // the other hand's
            vr::TrackedDevicePose_t poses[vr::k_unMaxTrackedDeviceCount];
            vr::VRSystem()->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding, 0, poses, vr::k_unMaxTrackedDeviceCount);
            if (watch < vr::k_unMaxTrackedDeviceCount && other < vr::k_unMaxTrackedDeviceCount && poses[watch].bPoseIsValid &&
                poses[other].bPoseIsValid) {
                const vr::HmdMatrix34_t& H = poses[watch].mDeviceToAbsoluteTracking;
                const vr::HmdMatrix34_t& O = poses[other].mDeviceToAbsoluteTracking;
                const vr::HmdMatrix34_t W = Mul(H, WristTransform(ui.wrist)); // display in the room
                const float dx = O.m[0][3] - W.m[0][3], dy = O.m[1][3] - W.m[1][3], dz = O.m[2][3] - W.m[2][3];
                const bool within = std::sqrt(dx * dx + dy * dy + dz * dz) < 0.18f;
                const bool down = grip > 0.75f;
                if (!ui.wristGrabbed && down && !gripWasDown && within && !aimsAtFloatingCard[right ? 0 : 1]) {
                    ui.wristGrabbed = true;
                    grabOffset = Mul(Inverse(O), W);
                    ++ui.wristVersion;
                } else if (ui.wristGrabbed && grip < 0.4f) {
                    ui.wristGrabbed = false;
                    SaveWrist(addonHost.Folder(), ui.wrist);
                    wristFileTime = std::filesystem::last_write_time(addonHost.Folder() / "wrist.ini", ec);
                    ++ui.wristVersion;
                }
                if (ui.wristGrabbed) {
                    const vr::HmdMatrix34_t t = Mul(Inverse(H), Mul(O, grabOffset));
                    std::memcpy(ui.wrist.pose, t.m, sizeof(t.m));
                    ui.wrist.custom = true;
                    const vr::HmdMatrix34_t placed = HudOverlayTransform(ui.wrist);
                    vr::VROverlay()->SetOverlayTransformTrackedDeviceRelative(hud, watch, &placed);
                }
                if (within != ui.wristHot) {
                    ui.wristHot = within;
                    ++ui.wristVersion;
                }
                gripWasDown = down;
            }
        } else {
            if (ui.wristGrabbed) { // menu closed mid-grab: keep it where it is
                ui.wristGrabbed = false;
                SaveWrist(addonHost.Folder(), ui.wrist);
                ++ui.wristVersion;
            }
            if (ui.wristHot) { // menu closed with a hand near it: no longer grabbable
                ui.wristHot = false;
                ++ui.wristVersion;
            }
            gripWasDown = false;
        }

        // A card appearing in front of you: straight ahead (by where you face, not your head's
        // tilt), 70 cm away and 25 cm below your eyes so it's out of your line of sight, upright
        // and turned to face you; `side` metres to the right. (A card you last sent to the
        // wrist opens there instead: that's remembered.)
        auto placeInFront = [&](int card, float side) {
            vr::TrackedDevicePose_t head{};
            vr::VRSystem()->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding, 0, &head, 1);
            if (!head.bPoseIsValid)
                return;
            const vr::HmdMatrix34_t& E = head.mDeviceToAbsoluteTracking;
            float fx = -E.m[0][2], fz = -E.m[2][2]; // where you face, flattened
            const float len = std::sqrt(fx * fx + fz * fz);
            if (len <= 0.1f)
                return;
            fx /= len;
            fz /= len;
            // (Files: twice as big. A notification pops up lower, ~23 degrees under where you look, so it
            // never covers what you're looking at; the notification list a bit higher than most.)
            const float dist = card == kCardPopup && popEyes ? kEyePopAhead : card == kCardFiles || card == kCardPhoto || card == kCardPopup ? 0.85f : card == kCardAlerts ? 0.75f : 0.7f;
            // (Eye mode: the pop-up waits up at the top left instead, a little above eye level, where a glance
            // doesn't land on it by accident: see kEyePopSide.)
            const float below = card == kCardFiles || card == kCardPhoto ? 0.12f : card == kCardPopup ? (popEyes ? -kEyePopUp : 0.36f) : card == kCardAlerts ? 0.15f : 0.25f;
            const float px = E.m[0][3] + fx * dist - fz * side, py = E.m[1][3] - below, pz = E.m[2][3] + fz * dist + fx * side;
            // Its +Z (the side you see) points back at your eyes; +Y stays mostly up.
            float zx = E.m[0][3] - px, zy = E.m[1][3] - py, zz = E.m[2][3] - pz;
            const float zl = std::sqrt(zx * zx + zy * zy + zz * zz);
            zx /= zl, zy /= zl, zz /= zl;
            float xx = zz, xz = -zx; // x = up x z, kept level
            const float xl = std::sqrt(xx * xx + xz * xz);
            xx /= xl, xz /= xl;
            const float yx = zy * xz - 0 * zz, yy = zz * xx - zx * xz, yz = zx * 0 - zy * xx; // y = z x x
            WristSettings::Card& c = ui.wrist.cards[card];
            const float pose[3][4] = { { xx, yx, zx, px }, { 0, yy, zy, py }, { xz, yz, zz, pz } };
            std::memcpy(c.pose, pose, sizeof(pose));
            c.width = card == kCardFiles || card == kCardPhoto ? 0.8f : card == kCardPopup ? (popEyes ? kEyePopWidth : 0.62f) : card == kCardAlerts ? 0.62f : card == kCardVoice ? 0.34f : 0.42f;
            c.floating = true;
            cardRt[card].moved = true;
            if (card != kCardPopup) // (a pop-up's place isn't worth a write)
                saveWrist();
        };
        // A card placed by another: `down` metres lower and `toward` metres closer to you, the same
        // size per pixel, turned to face your eyes. placeBelow: just under it (the keyboard under
        // what it types into), 15 cm toward you (closer = easier to aim at small keys).
        auto placeBy = [&](int card, int above, float down, float toward) {
            const WristSettings::Card& a = ui.wrist.cards[above];
            const float mPerPx = a.width / CardW(above);
            const float px = a.pose[0][3] - a.pose[0][1] * down + a.pose[0][2] * toward;
            const float py = a.pose[1][3] - a.pose[1][1] * down + a.pose[1][2] * toward;
            const float pz = a.pose[2][3] - a.pose[2][1] * down + a.pose[2][2] * toward;
            WristSettings::Card& c = ui.wrist.cards[card];
            std::memcpy(c.pose, a.pose, sizeof(c.pose));
            c.pose[0][3] = px, c.pose[1][3] = py, c.pose[2][3] = pz;
            vr::TrackedDevicePose_t head{};
            vr::VRSystem()->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding, 0, &head, 1);
            if (head.bPoseIsValid) {
                const vr::HmdMatrix34_t& E = head.mDeviceToAbsoluteTracking;
                float zx = E.m[0][3] - px, zy = E.m[1][3] - py, zz = E.m[2][3] - pz;
                const float zl = std::sqrt(zx * zx + zy * zy + zz * zz);
                if (zl > 0.05f && std::sqrt(zx * zx + zz * zz) > 0.01f) {
                    zx /= zl, zy /= zl, zz /= zl;
                    // x = up x z, kept level and unit length (a longer axis would scale the
                    // card's drawing but not its hit test: the dot would drift off the laser)
                    const float xl = std::sqrt(zz * zz + zx * zx);
                    const float xx = zz / xl, xz = -zx / xl;
                    const float yx = zy * xz, yy = zz * xx - zx * xz, yz = -zy * xx;
                    const float pose[3][4] = { { xx, yx, zx, px }, { 0, yy, zy, py }, { xz, yz, zz, pz } };
                    std::memcpy(c.pose, pose, sizeof(pose));
                }
            }
            c.width = CardW(card) * mPerPx;
            c.floating = true;
            cardRt[card].moved = true;
            saveWrist();
        };
        auto placeBelow = [&](int card, int above) {
            const float mPerPx = ui.wrist.cards[above].width / CardW(above);
            placeBy(card, above, (CardH(above) * 0.5f + CardH(card) * 0.5f - 34.0f) * mPerPx, 0.15f); // (the textures' see-through margins overlap)
        };
        // ---- The wrist display and the watch's cards: fading in, the controllers' lasers,
        // trigger presses, and dragging / pushing / resizing popped-out cards.
        // The add-on panel card is open while some add-on has its panel open (panel.show).
        // One opening on the wrist puts the performance card away there (they share the spot).
        for (int slot = 0; slot < kPanelSlots; ++slot) {
            const int card = kCardAddon + slot;
            if (addonClosePending[slot] && !CardClosing(card)) { // its turn-off has played: now close it for real
                addonClosePending[slot] = false;
                if (const addons::Host::SlotPanel was = addonHost.PanelAt(slot); was.panel)
                    addonHost.ClosePanel(*was.addon, was.panel->id);
            }
            const addons::Host::SlotPanel sp = addonHost.PanelAt(slot);
            const bool opened = sp.panel && (slotWas[slot].addon != sp.addon || slotWas[slot].id != sp.panel->id);
            slotWas[slot].addon = sp.addon;
            slotWas[slot].id = sp.panel ? sp.panel->id : std::string();
            ui.wrist.cards[card].open = sp.panel != nullptr;
            // Panels open side by side: the first ahead, the next to its right, then its left.
            if (opened && ui.wrist.cards[card].floating)
                placeInFront(card, slot == 0 ? 0.0f : slot == 1 ? 0.45f : -0.45f);
            // One opening on the wrist puts every other wrist card away (they share the spot), like
            // opening a card from the watch does: the soundboard, Now playing, the performance card,
            // and other add-ons' panels (each told once its turn-off has played).
            if (opened && !ui.wrist.cards[card].floating) {
                bool changed = false;
                for (int j = 0; j < kCardCount; ++j) {
                    if (j == card || ui.wrist.cards[j].floating || !ui.wrist.cards[j].open || IsFreeCard(j))
                        continue;
                    if (IsAddonCard(j)) {
                        const int other = j - kCardAddon;
                        if (addonHost.PanelAt(other).panel && !addonClosePending[other]) {
                            addonClosePending[other] = true;
                            g_cardCloseAt[j] = media::SteadyNow();
                        }
                        continue;
                    }
                    if (cardRt[j].shown)
                        g_cardCloseAt[j] = media::SteadyNow(); // switches off like an old TV
                    ui.wrist.cards[j].open = false;
                    changed = true;
                }
                if (changed)
                    saveWrist();
            }
        }
        // The Files card: opened in front of you by whoever needs a file (the soundboard's "+" pad
        // and the Audio page's Add sounds); closing it tells them; its folder listed as needed.
        auto openFiles = [&](files::Request request, const char* why) {
            ui.files.Open(std::move(request));
            placeInFront(kCardFiles, 0.0f);
            g_cardCloseAt[kCardFiles] = 0;
            ui.wrist.cards[kCardFiles].open = true;
            ++cardRt[kCardFiles].version;
            Log("files: opened %s", why);
        };
        if (ui.soundFilesWanted) {
            ui.soundFilesWanted = false;
            openFiles(SoundFilesRequest(ui), "for the soundboard");
        }
        if (!ui.folderForAddon.empty()) { // an add-on's folder setting
            openFiles(AddonFolderRequest(ui, ui.folderForAddon, ui.folderForSetting), "to pick an add-on's folder");
            ui.folderForAddon.clear();
        }
        if (ui.photoFilesWanted) { // the Viewfinder card's "Open folder"
            ui.photoFilesWanted = false;
            openFiles(PhotoFilesRequest(ui), "on the photos");
        }
        if (ui.crashFilesWanted) { // the Debug page's "Show in file browser"
            ui.crashFilesWanted = false;
            openFiles(CrashFilesRequest(ui), "on the crash reports");
        }
        if (!ui.wrist.cards[kCardFiles].open && !CardClosing(kCardFiles) && ui.files.IsOpen()) {
            ui.files.Close();
            Log("files: closed");
        }
        ui.files.Update();
        if (ui.files.Version() != filesSeen) {
            filesSeen = ui.files.Version();
            ++cardRt[kCardFiles].version;
        }
        // The keyboard card: under the Files card when its search box wants typing. (Anything else
        // that needs text opens it the same way: a keys::Field to type into and what Enter does.)
        if (ui.files.TakeKeyboardWanted() && ui.files.IsOpen()) {
            keys::Request kr;
            kr.field = &ui.files.query;
            kr.enter = [&ui] {
                ui.files.Search();
                ui.keyboard.Close(); // (out of the way of the results)
            };
            kr.closed = [&ui] { ui.files.typing = false; };
            const bool wasOpen = ui.wrist.cards[kCardKeyboard].open && !CardClosing(kCardKeyboard);
            ui.keyboard.Open(std::move(kr));
            ui.files.typing = true;
            if (!wasOpen) {
                placeBelow(kCardKeyboard, kCardFiles);
                g_cardCloseAt[kCardKeyboard] = 0;
                ui.wrist.cards[kCardKeyboard].open = true;
                Log("keyboard: opened for the Files card's search");
            }
            ++cardRt[kCardKeyboard].version;
        }
        { // The popped-out photo's pencil: that picture on the photo card, to crop or caption.
            std::filesystem::path file;
            if (camera.TakeEdit(&file)) {
                Ui::PhotoView& pv = ui.photoView;
                pv.list = { file };
                pv.index = 0;
                pv.deleteArmedUntil = 0;
                pv.message.clear();
                pv.captioning = pv.cropping = false;
                ui.photoViewWanted = true;
            }
        }
        // The photo card: a picture picked in the Files card's grid, opened in front of that card
        // (20 cm closer, a little higher). Picking another while it's open just shows that one, and
        // brings the card back, the size it was, if it's somewhere you wouldn't see that happen.
        if (ui.photoViewWanted) {
            ui.photoViewWanted = false;
            WristSettings::Card& pc = ui.wrist.cards[kCardPhoto];
            const bool wasOpen = pc.open && !CardClosing(kCardPhoto);
            bool lost = false;
            if (wasOpen && cardRt[kCardPhoto].holder < 0) {
                vr::TrackedDevicePose_t head{};
                vr::VRSystem()->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding, 0, &head, 1);
                lost = head.bPoseIsValid && !CardInSight(head.mDeviceToAbsoluteTracking, pc.pose);
            }
            if (!wasOpen || lost) {
                const float width = pc.width;
                if (ui.wrist.cards[kCardFiles].open)
                    placeBy(kCardPhoto, kCardFiles, -0.08f, 0.2f);
                else
                    placeInFront(kCardPhoto, 0.0f);
                if (lost) {
                    pc.width = width;
                    saveWrist();
                    Log("photo: the card was out of sight, brought back");
                }
                g_cardCloseAt[kCardPhoto] = 0;
                ui.wrist.cards[kCardPhoto].open = true;
            }
            ++cardRt[kCardPhoto].version;
            if (const std::filesystem::path* p = ui.photoView.Current())
                Log("photo: showing %s (%d of %d)", Utf8(p->filename().c_str()).c_str(), ui.photoView.index + 1, static_cast<int>(ui.photoView.list.size()));
        }
        { // A caption for it: typed on the keyboard (Enter, or Add caption), then made on its own thread.
            Ui::PhotoView& pv = ui.photoView;
            const bool open = ui.wrist.cards[kCardPhoto].open && !CardClosing(kCardPhoto);
            if (captionWanted && open && pv.Current() && !pv.job) {
                pv.words = keys::Field();
                pv.deleteArmedUntil = 0;
                pv.message.clear();
                keys::Request kr;
                kr.field = &pv.words;
                kr.enter = [&ui, &captionMake] { captionMake = !ui.photoView.words.Text().empty(); };
                kr.closed = [&ui] { ui.photoView.captioning = false; };
                const bool wasOpen = ui.wrist.cards[kCardKeyboard].open && !CardClosing(kCardKeyboard);
                ui.keyboard.Open(std::move(kr));
                pv.captioning = true;
                placeBelow(kCardKeyboard, kCardPhoto);
                if (!wasOpen) {
                    g_cardCloseAt[kCardKeyboard] = 0;
                    ui.wrist.cards[kCardKeyboard].open = true;
                }
                ++cardRt[kCardKeyboard].version;
                ++cardRt[kCardPhoto].version;
                Log("photo: typing a caption");
            }
            captionWanted = false;
            if (captionMake && pv.captioning && pv.Current()) {
                pv.job = caption::Start(*pv.Current(), pv.words.Text());
                pv.made = "Captioned";
                pv.captioning = false;
                pv.message = "Adding the caption...";
                pv.messageAt = media::SteadyNow() + 60;
                ++cardRt[kCardPhoto].version;
            }
            captionMake = false;
            if (!open)
                pv.cropping = false;
            if (cropMake && pv.cropping && pv.Current()) {
                pv.cropping = false;
                const caption::Part& c = pv.part;
                if (c.x0 > 0 || c.y0 > 0 || c.x1 < 1 || c.y1 < 1) { // (all of it: nothing to do)
                    pv.job = caption::StartCrop(*pv.Current(), c);
                    pv.made = "Cropped";
                    pv.message = "Cropping...";
                    pv.messageAt = media::SteadyNow() + 60;
                }
                ++cardRt[kCardPhoto].version;
            }
            cropMake = false;
            if ((!pv.captioning || !open) && ui.keyboard.IsOpen() && ui.keyboard.GetField() == &pv.words)
                ui.keyboard.Close(); // (made, cancelled, another picture, or the card closed)
            if (pv.captioning != captionWas) {
                captionWas = pv.captioning;
                ++cardRt[kCardPhoto].version;
            }
            if (pv.job) {
                std::filesystem::path from, file;
                bool done = false, copied = false;
                {
                    std::lock_guard l(pv.job->lock);
                    done = pv.job->done, copied = pv.job->copied, from = pv.job->from, file = pv.job->file;
                }
                if (done) {
                    pv.job.reset();
                    pv.messageAt = media::SteadyNow();
                    pv.message = file.empty() ? "That didn't work" : std::string(pv.made) + (copied ? " and copied" : " and saved");
                    if (!file.empty()) {
                        const auto it = std::find(pv.list.begin(), pv.list.end(), from);
                        if (it != pv.list.end()) { // next to the one it's of, and shown if that still is
                            const int at = static_cast<int>(it - pv.list.begin());
                            pv.list.insert(it + 1, file);
                            if (pv.index >= at)
                                ++pv.index;
                            pv.deleteArmedUntil = 0;
                        }
                        if (ui.files.IsOpen()) {
                            ui.files.Refresh();
                            ++cardRt[kCardFiles].version;
                        }
                    }
                    ++cardRt[kCardPhoto].version;
                }
            }
            if (pv.captioning) { // the caret blinks
                const bool on = std::fmod(media::SteadyNow(), 1.0) < 0.6;
                if (on != pv.caretOn) {
                    pv.caretOn = on;
                    ++cardRt[kCardPhoto].version;
                }
            }
        }
        { // the opened pop-up's picture came (or didn't)
            static uint64_t popThumbsSeen = 0;
            if (thumbs::Version() != popThumbsSeen) { // (its picture, or an avatar: the pop-up's or the list's)
                popThumbsSeen = thumbs::Version();
                if (ui.popup.phase != Ui::Popup::None)
                    ++cardRt[kCardPopup].version;
                if (ui.wrist.cards[kCardAlerts].open)
                    ++cardRt[kCardAlerts].version;
                if (ui.wrist.cards[kCardVoice].open) // (an avatar)
                    ++cardRt[kCardVoice].version;
            }
        }
        if (ui.wrist.cards[kCardPhoto].open) {
            const double t = media::SteadyNow();
            const bool armed = ui.photoView.deleteArmedUntil > t, message = !ui.photoView.message.empty() && t - ui.photoView.messageAt < 3.0;
            if (thumbs::Version() != photoThumbsSeen || armed != photoArmedWas || message != photoMessageWas) { // the picture came, Delete or a note ran out
                photoThumbsSeen = thumbs::Version();
                photoArmedWas = armed;
                photoMessageWas = message;
                ++cardRt[kCardPhoto].version;
            }
        }
        // The notification list: opened by the watch's bell or the pop-up's Open the list; leaving it
        // marks everything read (like leaving the panel's page); redrawn when the store changes.
        if (ui.alertsWanted) {
            ui.alertsWanted = false;
            if (!ui.wrist.cards[kCardAlerts].open || CardClosing(kCardAlerts)) {
                placeInFront(kCardAlerts, 0.0f);
                g_cardCloseAt[kCardAlerts] = 0;
                ui.wrist.cards[kCardAlerts].open = true;
                ui.alertsTab = 0;
                Log("notify: list opened");
            }
            ++cardRt[kCardAlerts].version;
        }
        if (alertsListWas && !ui.wrist.cards[kCardAlerts].open)
            alertStore.MarkAllRead();
        alertsListWas = ui.wrist.cards[kCardAlerts].open;
        if (discordVoice.Version() != voiceSeen) { // Discord voice: who's talking, mute; the watch's headset button
            voiceSeen = discordVoice.Version();
            const bool wasIn = ui.voice.kind == discord::Voice::InCall;
            ui.voice = discordVoice.Get();
            if (wasIn && ui.voice.kind != discord::Voice::InCall && ui.wrist.cards[kCardVoice].open) { // (you left the call)
                if (cardRt[kCardVoice].shown)
                    g_cardCloseAt[kCardVoice] = media::SteadyNow(); // switches off like an old TV
                ui.wrist.cards[kCardVoice].open = false;
            }
            ++cardRt[kCardVoice].version;
            ++cardRt[kCardTalk].version; // (its chip: how many, your mute)
            ++watchVersion;
        }
        { // Who's talking, for the list in view: lit while they talk, gray once they stop, then gone.
            const bool eyesNow = gazeAt > 0 && media::SteadyNow() - gazeAt < 30.0;
            if (eyesNow != ui.eyesAvailable) {
                ui.eyesAvailable = eyesNow;
                Log("eyes: %s", eyesNow ? "eye tracking is on" : "no eye tracking (eye-only options hidden)");
            }
            const bool listWanted = alertStore.Get().voiceInView && ui.eyesAvailable;
            if (listWanted != ui.voiceInView) {
                ui.voiceInView = listWanted;
                ++watchVersion; // (the headset button comes or goes)
            }
            const bool inView = listWanted && ui.voice.kind == discord::Voice::InCall;
            const double tnow = media::SteadyNow();
            bool changed = false, fading = false;
            if (!inView) {
                changed = !ui.talk.empty();
                ui.talk.clear();
            } else {
                for (const discord::Member& m : ui.voice.members) {
                    if (m.me)
                        continue;
                    auto it = std::find_if(ui.talk.begin(), ui.talk.end(), [&](const Ui::TalkRow& r) { return r.id == m.id; });
                    if (m.speaking && it == ui.talk.end()) {
                        ui.talk.push_back({ m.id, m.name, m.avatarUrl, true, 0 });
                        changed = true;
                    } else if (it != ui.talk.end() && it->speaking != m.speaking) {
                        it->speaking = m.speaking;
                        it->stoppedAt = tnow;
                        changed = true;
                    }
                }
                for (Ui::TalkRow& r : ui.talk) // (left the call mid-sentence)
                    if (r.speaking && std::none_of(ui.voice.members.begin(), ui.voice.members.end(), [&](const discord::Member& m) { return m.id == r.id; })) {
                        r.speaking = false;
                        r.stoppedAt = tnow;
                        changed = true;
                    }
                const size_t before = ui.talk.size();
                ui.talk.erase(std::remove_if(ui.talk.begin(), ui.talk.end(),
                                  [&](const Ui::TalkRow& r) { return !r.speaking && tnow - r.stoppedAt > kTalkGray + kTalkFade; }),
                    ui.talk.end());
                changed |= ui.talk.size() != before;
                for (const Ui::TalkRow& r : ui.talk)
                    fading |= !r.speaking && tnow - r.stoppedAt > kTalkGray;
            }
            if (!inView && voiceByLook) { // (left the call, or turned the setting off)
                voiceByLook = false;
                if (ui.wrist.cards[kCardVoice].open) {
                    g_cardCloseAt[kCardVoice] = media::SteadyNow();
                    ui.wrist.cards[kCardVoice].open = false;
                }
            }
            WristSettings::Card& tc = ui.wrist.cards[kCardTalk];
            tc.floating = true;
            const bool showList = inView && !voiceByLook; // (its chip stays while you're in the call: something to look at)
            if (tc.open != showList) {
                tc.open = showList;
                changed = true;
            }
            if (changed || fading) // (fading: every frame)
                ++cardRt[kCardTalk].version;
        }
        if (alertStore.Version() != alertsSeen) {
            alertsSeen = alertStore.Version();
            ++cardRt[kCardAlerts].version;
            ++cardRt[kCardPopup].version;
            ++watchVersion; // (the bell's dot)
        }
        // A YouTube result to listen to: played once yt-dlp has found its sound's link.
        if (!ui.youtubePreview.empty()) {
            const std::string url = youtube.StreamUrl(ui.youtubePreview);
            if (!url.empty()) {
                board.PreviewFile(url);
                ui.youtubePreview.clear();
                ++cardRt[kCardFiles].version;
            } else if (youtube.StreamFailed(ui.youtubePreview)) {
                ui.files.Say("Couldn't get that video's sound");
                ui.youtubePreview.clear();
            }
        }
        if (youtube.Version() + thumbs::Version() != youtubeSeen) { // a search / save / download moved on, a thumbnail came
            youtubeSeen = youtube.Version() + thumbs::Version();
            ++cardRt[kCardFiles].version;
        }
        if (!ui.files.IsOpen() && ui.keyboard.IsOpen() && ui.keyboard.GetField() == &ui.files.query)
            ui.keyboard.Close();
        if (!ui.keyboard.IsOpen() && ui.wrist.cards[kCardKeyboard].open) { // closed from inside (Enter, its x)
            if (cardRt[kCardKeyboard].shown)
                g_cardCloseAt[kCardKeyboard] = media::SteadyNow();
            ui.wrist.cards[kCardKeyboard].open = false;
        }
        if (!ui.wrist.cards[kCardKeyboard].open && !CardClosing(kCardKeyboard) && ui.keyboard.IsOpen())
            ui.keyboard.Close();
        if (ui.keyboard.Version() != keysSeen) {
            keysSeen = ui.keyboard.Version();
            ++cardRt[kCardKeyboard].version;
            ++cardRt[kCardFiles].version; // (what's typed shows there)
            if (ui.photoView.captioning)
                ++cardRt[kCardPhoto].version;
        }
        if (ui.files.typing) { // the caret blinks
            const bool on = std::fmod(ImGui::GetTime(), 1.0) < 0.6;
            if (on != blinkWas) {
                blinkWas = on;
                ++cardRt[kCardFiles].version;
            }
        }
        {
            const int wearHand = ui.wrist.hand > 0.5f ? 1 : 0;
            vr::TrackedDeviceIndex_t handDev[2] = {
                vr::VRSystem()->GetTrackedDeviceIndexForControllerRole(vr::TrackedControllerRole_LeftHand),
                vr::VRSystem()->GetTrackedDeviceIndexForControllerRole(vr::TrackedControllerRole_RightHand),
            };
            // Where everything will be when this frame reaches your eyes, as SteamVR draws the
            // controllers: so pointers and resizing keep up instead of trailing.
            vr::TrackedDevicePose_t poses[vr::k_unMaxTrackedDeviceCount];
            vr::VRSystem()->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding, SecondsToPhotons(), poses, vr::k_unMaxTrackedDeviceCount);
            auto valid = [&](vr::TrackedDeviceIndex_t d) { return d < vr::k_unMaxTrackedDeviceCount && poses[d].bPoseIsValid; };
            if (valid(vr::k_unTrackedDeviceIndex_Hmd)) {
                headNow = poses[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking;
                headNowValid = true;
            }
            const vr::TrackedDeviceIndex_t wearer = handDev[wearHand];
            const vr::HmdMatrix34_t H = valid(wearer) ? poses[wearer].mDeviceToAbsoluteTracking : vr::HmdMatrix34_t{};
            bool anyFloating = false;
            for (int k = 0; k < kCardCount; ++k)
                anyFloating |= (ui.wrist.watch || IsFreeCard(k)) && ui.wrist.cards[k].open && ui.wrist.cards[k].floating;

            // Controller input from our driver (always: the frame gesture can start any time).
            float in[8] = {};
            unsigned buttons[2] = {};
            {
                const char* reply = gripsReply;
                std::sscanf(reply, "%f %f %f %f %f %f %f %f %u %u", &in[0], &in[1], &in[2], &in[3], &in[4], &in[5], &in[6], &in[7], &buttons[0],
                    &buttons[1]);
                // Newer drivers end with the gaze: after 10 numbers and 3 poses of 8, "valid x y z".
                const char* p = reply;
                int field = 0;
                float g[4] = {};
                while (*p && field < 38) {
                    char* end = nullptr;
                    const float x = std::strtof(p, &end);
                    if (end == p)
                        break;
                    if (field >= 34)
                        g[field - 34] = x;
                    ++field;
                    p = end;
                }
                if (field == 38 && g[0] > 0.5f) {
                    gazeDir[0] = g[1], gazeDir[1] = g[2], gazeDir[2] = g[3];
                    gazeAt = media::SteadyNow();
                }
            }
            const float grip[2] = { in[0], in[1] }, stickY[2] = { in[5], in[7] };
            float trigger[2] = { in[2], in[3] };
            {
                photo::Input pin;
                for (int h = 0; h < 2; ++h) {
                    pin.valid[h] = valid(handDev[h]);
                    pin.device[h] = handDev[h];
                    if (pin.valid[h])
                        pin.hand[h] = poses[handDev[h]].mDeviceToAbsoluteTracking;
                    pin.grip[h] = grip[h];
                    pin.trigger[h] = trigger[h];
                    pin.buttons[h] = buttons[h];
                    pin.laserOk[h] = pin.valid[h];
                    if (pin.valid[h])
                        pin.laser[h] = Mul(pin.hand[h], tipOffset[h]); // (the same laser the cards use)
                }
                if (valid(vr::k_unTrackedDeviceIndex_Hmd))
                    pin.head = poses[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking;
                else
                    pin.valid[0] = pin.valid[1] = false;
                pin.blocked = ui.wristGrabbed || dashboardOpen;
                for (int k = 0; k < kCardCount; ++k)
                    pin.blocked |= cardRt[k].holder >= 0 || cardRt[k].scaler >= 0;
                {
                    static constexpr double kSteps[3] = { 0.10, 0.06, 0.04 };
                    static constexpr int kSizes[3] = { 480, 720, 960 };
                    const WristSettings& w = ui.wrist;
                    camera.Set({ w.photo, w.photoHold, w.photoSound, w.photoClipboard, w.photoShow, w.gifs, w.gifSeconds, kSteps[w.gifFps], kSizes[w.gifSize],
                        w.gifSmall });
                }
                camera.Update(pin, std::chrono::duration<double>(now.time_since_epoch()).count());
                cameraBusy = camera.Busy() || (grip[0] > 0.3f && grip[1] > 0.3f);
                for (int h = 0; h < 2; ++h)
                    if (camera.OwnsTrigger(h)) // (stopping a recording mustn't press a card behind it)
                        trigger[h] = 0;
                const std::string said = camera.TakeMessage();
                if (said == "photo")
                    Log("photo: taken");
                if (said == "deleted" && ui.files.IsOpen()) { // (the Files card shows it gone)
                    ui.files.Refresh();
                    ++cardRt[kCardFiles].version;
                }
            }
            auto driver = [](const char* cmd) {
                char reply[16];
                if (vr::IVRDebug* debug = vr::VRDebug())
                    debug->DriverDebugRequest(vr::k_unTrackedDeviceIndex_Hmd, cmd, reply, sizeof(reply));
            };
            auto buzz = [&](int hand) { driver(hand ? "buzz 1" : "buzz 0"); };

            // Fade in while you look at it (always shown while the SteamVR menu is open).
            float target = 1.0f;
            if (hudShown && valid(wearer) && valid(vr::k_unTrackedDeviceIndex_Hmd) && ui.wrist.lookToShow && !dashboardOpen) {
                const vr::HmdMatrix34_t anchor = Mul(H, WristTransform(ui.wrist));
                const vr::HmdMatrix34_t& E = poses[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking;
                float v[3] = { E.m[0][3] - anchor.m[0][3], E.m[1][3] - anchor.m[1][3], E.m[2][3] - anchor.m[2][3] };
                const float len = std::max(1e-4f, std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]));
                const float facing = (anchor.m[0][2] * v[0] + anchor.m[1][2] * v[1] + anchor.m[2][2] * v[2]) / len;
                target = facing > 0.57f ? 1.0f : 0.0f; // facing your eyes within ~55 degrees
            }
            if (hudShown) {
                const float dt = std::min(0.1f, std::chrono::duration<float>(now - lastFade).count());
                hudAlpha = hudAlpha < 0 ? target : target > hudAlpha ? std::min(target, hudAlpha + dt * 6.0f) : std::max(target, hudAlpha - dt * 4.0f);
                const float show = hudAlpha * camera.Others(); // (gone while the viewfinder takes its shot)
                if (std::fabs(show - hudSent) > 0.001f || (show != hudSent && (show == 0 || show == 1))) {
                    hudSent = show;
                    vr::VROverlay()->SetOverlayAlpha(hud, show);
                }
            }
            const float dt = std::min(0.1f, std::chrono::duration<float>(now - lastFade).count());
            lastFade = now;

            ui.levelsForWatch = ui.wrist.watch && hudShown && hudAlpha > 0.5f; // the mic button's glow

            // What can be pointed at: [0] the wrist display, [1 + k] card k.
            struct Target
            {
                bool on = false;
                vr::HmdMatrix34_t world{};
                float widthM = 0, texW = 0, texH = 0, range = 0;
                int onlyHand = -1; // the hand not wearing the watch, for things on the wrist
            } targets[1 + kCardCount];
            const bool here = camera.Others() > 0.5f; // (faded away for the viewfinder: nothing to point at)
            targets[0] = { here && hudShown && valid(wearer) && hudAlpha > 0.5f, Mul(H, HudOverlayTransform(ui.wrist)), ui.wrist.size / 100.0f,
                static_cast<float>(kHudWidth), static_cast<float>(kHudHeight), kPointerRange, 1 - wearHand };
            for (int k = 0; k < kCardCount; ++k) {
                const WristSettings::Card& c = ui.wrist.cards[k];
                Target& t = targets[1 + k];
                if (!here || !cardRt[k].shown || !c.open || (!ui.wrist.watch && !IsFreeCard(k)))
                    continue;
                t.texW = static_cast<float>(CardW(k));
                t.texH = static_cast<float>(CardH(k));
                if ((k == kCardTalk || (k == kCardVoice && voiceHeadLocked)) && valid(vr::k_unTrackedDeviceIndex_Hmd)) {
                    t.on = true; // (riding the headset, like the pop-up below)
                    t.world = Mul(poses[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking,
                        k == kCardTalk ? HeadOffset(kTalkSide, kTalkUp, kTalkAhead) : HeadOffset(kVoiceLookSide, kVoiceLookUp, kTalkAhead));
                    t.widthM = k == kCardTalk ? kTalkWidth : kVoiceLookWidth;
                    t.range = kFloatRange;
                } else if (k == kCardPopup && popHead && valid(vr::k_unTrackedDeviceIndex_Hmd)) {
                    // Riding the headset: where it is this frame (kept in its card too, for anything that reads it).
                    t.on = true;
                    t.world = Mul(poses[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking, EyePopupOffset());
                    std::memcpy(ui.wrist.cards[k].pose, t.world.m, sizeof(t.world.m));
                    t.widthM = c.width;
                    t.range = kFloatRange;
                } else if (c.floating) {
                    t.on = true;
                    std::memcpy(t.world.m, c.pose, sizeof(c.pose));
                    t.widthM = c.width;
                    t.range = kFloatRange;
                } else {
                    t.on = valid(wearer) && hudAlpha > 0.5f && cardRt[k].placedTop >= 0;
                    t.world = Mul(H, CardOverlayTransform(ui.wrist, k, cardRt[k].placedTop));
                    t.widthM = ui.wrist.size / 100.0f * kStatsWidth / kHudWidth;
                    t.range = kPointerRange;
                    t.onlyHand = 1 - wearHand;
                }
            }

            // Each hand's laser: the nearest thing it points at.
            struct Hit
            {
                int target = -1;
                float u = 0, v = 0, t = 0;
            } hit[2];
            // What each hand's ray did with each target this frame (logged on a trigger pull, to
            // find out why cards on the wrist sometimes stop taking presses): 0 = skipped (off,
            // other hand), 1 = behind / not aimed at, 2 = aimed at but outside the card, 3 = hit.
            struct RayNote { int what = 0; float u = 0, v = 0, t = 0; } rayNote[2][1 + kCardCount];
            vr::HmdMatrix34_t handPose[2]{};
            for (int h = 0; h < 2; ++h) {
                if (!valid(handDev[h]))
                    continue;
                handPose[h] = poses[handDev[h]].mDeviceToAbsoluteTracking;
                if (handDev[h] != tipDevice[h] || (!tipFound[h] && now - tipTried > std::chrono::seconds(3))) {
                    tipDevice[h] = handDev[h];
                    tipTried = now;
                    tipFound[h] = ControllerTip(handDev[h], h == 1, &tipOffset[h]);
                    Log("watch: %s pointer aims from %s", h ? "right" : "left",
                        tipFound[h] ? "the controller's laser tip" : "the controller's front (no tip found)");
                }
                const vr::HmdMatrix34_t T = Mul(handPose[h], tipOffset[h]);
                for (int i = 0; i < 1 + kCardCount; ++i) {
                    const Target& tg = targets[i];
                    if (!tg.on || (tg.onlyHand >= 0 && tg.onlyHand != h))
                        continue;
                    const vr::HmdMatrix34_t L = Inverse(tg.world);
                    float o[3], d[3]; // the ray in the target's own coordinates
                    for (int r = 0; r < 3; ++r) {
                        o[r] = L.m[r][0] * T.m[0][3] + L.m[r][1] * T.m[1][3] + L.m[r][2] * T.m[2][3] + L.m[r][3];
                        d[r] = -(L.m[r][0] * T.m[0][2] + L.m[r][1] * T.m[1][2] + L.m[r][2] * T.m[2][2]);
                    }
                    if (!(o[2] > -0.03f && d[2] < -0.05f)) {
                        rayNote[h][i].what = 1;
                        continue; // behind it, or not aiming at it
                    }
                    const float t = -o[2] / d[2];
                    const float heightM = tg.widthM * tg.texH / tg.texW;
                    const float u = ((o[0] + d[0] * t) / tg.widthM + 0.5f) * tg.texW, v = (0.5f - (o[1] + d[1] * t) / heightM) * tg.texH;
                    // Only over a card itself (the rest of the image is see-through): the
                    // watch's / add-ons' cards on the wrist display, or this card.
                    auto over = [&](const ImVec4& r) { return r.z > r.x && u > r.x && u < r.z && v > r.y && v < r.w; };
                    const bool inside = i > 0 ? over(ui.cards[i - 1].rect) : over(ui.hudCards[0]) || over(ui.hudCards[1]);
                    rayNote[h][i] = { inside && t > -0.03f && t < tg.range ? 3 : 2, u, v, t };
                    if (inside && t > -0.03f && t < tg.range && (hit[h].target < 0 || t < hit[h].t))
                        hit[h] = { i, u, v, t };
                }
            }
            for (int h = 0; h < 2; ++h)
                aimsAtFloatingCard[h] = hit[h].target >= 1 && ui.wrist.cards[hit[h].target - 1].floating;
            auto pointedBy = [&](int i) { // the hand pointing at target i (the nearer if both), or -1
                int best = -1;
                for (int h = 0; h < 2; ++h)
                    if (hit[h].target == i && (best < 0 || hit[h].t < hit[best].t))
                        best = h;
                return best;
            };
            auto inButton = [](const ImVec4& b, float u, float v, float margin) {
                return b.z > b.x && u > b.x - margin && u < b.z + margin && v > b.y - margin && v < b.w + margin;
            };

            // The pointer dots and what they're on: the watch's own buttons, the cards' header
            // buttons, and add-on buttons (on the wrist display: surface 0; on the add-on
            // panel card: surface 1). Each hand has its own dot and presses what it's on.
            auto findAddonButton = [&](int surface, float u, float v) {
                for (size_t j = 0; j < ui.addonButtons.size(); ++j)
                    if (ui.addonButtons[j].surface == surface && inButton(ui.addonButtons[j].rect, u, v, 4))
                        return static_cast<int>(j);
                return -1;
            };
            int handButton[2] = { -1, -1 }; // the watch / card header button each hand is on
            int handAddon[2] = { -1, -1 };  // the add-on button each hand is on
            int handMedia[2] = { -1, -1 };  // the Now playing card's media target each hand is on
            {
                // The wrist display: only the hand not wearing it points there, so one dot.
                const int h = pointedBy(0);
                const bool on = h >= 0;
                const float u = on ? hit[h].u : 0, v = on ? hit[h].v : 0, depth = on ? hit[h].t : 0;
                if (on != ui.cursorOn || (on && (std::fabs(u - ui.cursor.x) > 1.0f || std::fabs(v - ui.cursor.y) > 1.0f ||
                                                    std::fabs(depth - ui.cursorDepth) > 0.002f))) {
                    ui.cursorOn = on;
                    ui.cursor = ImVec2(u, v);
                    ui.cursorDepth = depth;
                    ++watchVersion;
                }
                int hover = -1;
                for (int b = 0; on && b < kWatchButtons; ++b)
                    if (inButton(ui.watchButtons[b], u, v, 5))
                        hover = b;
                if (hover != ui.watchHover) {
                    ui.watchHover = hover;
                    ++watchVersion;
                }
                if (on) {
                    handButton[h] = hover;
                    if (hover < 0)
                        handAddon[h] = findAddonButton(0, u, v);
                }
            }
            for (int k = 0; k < kCardCount; ++k) {
                Ui::CardView& view = ui.cards[k];
                int anyHover = -1;
                for (int h = 0; h < 2; ++h) {
                    const bool on = hit[h].target == 1 + k;
                    const float u = on ? hit[h].u : 0, v = on ? hit[h].v : 0, depth = on ? hit[h].t : 0;
                    if (on != view.cursorOn[h] || (on && (std::fabs(u - view.cursor[h].x) > 1.0f || std::fabs(v - view.cursor[h].y) > 1.0f ||
                                                             std::fabs(depth - view.cursorDepth[h]) > 0.004f))) {
                        view.cursorOn[h] = on;
                        view.cursor[h] = ImVec2(u, v);
                        view.cursorDepth[h] = depth;
                        ++cardRt[k].version;
                    }
                    int hover = -1;
                    for (int b = 0; on && b < 2; ++b)
                        if (inButton(view.buttons[b], u, v, 4))
                            hover = b;
                    if (hover != view.handHover[h]) {
                        view.handHover[h] = hover;
                        ++cardRt[k].version;
                    }
                    int mhover = -1; // the Now playing card's media buttons / bar, the soundboard's pads, the Files card's targets
                    for (int b = 0; on && hover < 0 && (k == kCardMedia ? b < kWatchButtons : k == kCardSound ? b < kCardTargets : k == kCardPhoto ? b < kPhotoTargets : k == kCardPopup ? b < kPopupTargets : (k == kCardAlerts ? b < kListTargets : k == kCardVoice && b < kVoiceTargets)); ++b)
                        if (view.media[b].z > view.media[b].x && inButton(view.media[b], u, v, 5))
                            mhover = b;
                    for (int b = 0; on && hover < 0 && k == kCardFiles && b < static_cast<int>(ui.files.targets.size()); ++b)
                        if (inButton(ui.files.targets[b].rect, u, v, 2))
                            mhover = b;
                    for (int b = 0; on && hover < 0 && k == kCardButtons && b < static_cast<int>(ui.buttonTiles.size()); ++b)
                        if (inButton(ui.buttonTiles[b].rect, u, v, 2))
                            mhover = b;
                    if (on && hover < 0 && k == kCardKeyboard) {
                        // Keys are small: the one you're on stays until you're well onto another
                        // (no flicker at the edges), and the gaps between keys count for the nearest.
                        const auto& kt = ui.keyboard.targets;
                        const int was = view.mediaHover[h];
                        if (was >= 0 && was < static_cast<int>(kt.size()) && inButton(kt[was].rect, u, v, 9))
                            mhover = was;
                        for (int b = 0; mhover < 0 && b < static_cast<int>(kt.size()); ++b)
                            if (inButton(kt[b].rect, u, v, 4.5f))
                                mhover = b;
                    }
                    if (mhover != view.mediaHover[h]) {
                        view.mediaHover[h] = mhover;
                        ++cardRt[k].version;
                    }
                    if (on) {
                        handButton[h] = hover;
                        handMedia[h] = mhover;
                        if (hover < 0 && IsAddonCard(k))
                            handAddon[h] = findAddonButton(k, u, v);
                    }
                    if (hover >= 0)
                        anyHover = hover;
                }
                view.hover = anyHover;
            }

            // Eye mode: where the eyes meet the pop-up (its pixels), and the button they snap to.
            // Eyes are only good to ~2 degrees (~3 cm, ~50 px here), so the nearest button within
            // reach lights up rather than only the one exactly under the gaze.
            const bool eyesFresh = gazeAt > 0 && media::SteadyNow() - gazeAt < 0.3;
            int eyeButton = -1;
            {
                Ui::CardView& view = ui.cards[kCardPopup];
                const Target& tg = targets[1 + kCardPopup];
                bool on = false;
                float u = 0, v = 0;
                if (popEyes && eyesFresh && tg.on && valid(vr::k_unTrackedDeviceIndex_Hmd)) {
                    const vr::HmdMatrix34_t& E = poses[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking;
                    float w[3];
                    for (int r = 0; r < 3; ++r)
                        w[r] = E.m[r][0] * gazeDir[0] + E.m[r][1] * gazeDir[1] + E.m[r][2] * gazeDir[2];
                    const vr::HmdMatrix34_t L = Inverse(tg.world);
                    float o[3], d[3];
                    for (int r = 0; r < 3; ++r) {
                        o[r] = L.m[r][0] * E.m[0][3] + L.m[r][1] * E.m[1][3] + L.m[r][2] * E.m[2][3] + L.m[r][3];
                        d[r] = L.m[r][0] * w[0] + L.m[r][1] * w[1] + L.m[r][2] * w[2];
                    }
                    if (o[2] > 0.05f && d[2] < -0.05f) {
                        const float t = -o[2] / d[2];
                        const float heightM = tg.widthM * tg.texH / tg.texW;
                        u = ((o[0] + d[0] * t) / tg.widthM + 0.5f) * tg.texW;
                        v = (0.5f - (o[1] + d[1] * t) / heightM) * tg.texH;
                        const ImVec4& r = view.rect;
                        constexpr float kSlack = 70; // (px, ~1.4 degrees: the eyes are less exact this far out)
                        on = r.z > r.x && u > r.x - kSlack && u < r.z + kSlack && v > r.y - kSlack && v < r.w + kSlack;
                    }
                }
                if (on) {
                    float best = 70; // px from a button's edge
                    for (int b = 0; b < kPopupTargets; ++b) {
                        const ImVec4& br = view.media[b];
                        if (br.z <= br.x)
                            continue;
                        const float dx = std::max({ br.x - u, 0.0f, u - br.z }), dy = std::max({ br.y - v, 0.0f, v - br.w });
                        const float dist = std::sqrt(dx * dx + dy * dy);
                        if (dist < best)
                            best = dist, eyeButton = b;
                    }
                }
                if (on != view.eyeOn || eyeButton != view.eyeHover || (on && (std::fabs(u - view.eye.x) > 3 || std::fabs(v - view.eye.y) > 3))) {
                    view.eyeOn = on;
                    view.eye = ImVec2(u, v);
                    view.eyeHover = eyeButton;
                    ++cardRt[kCardPopup].version;
                }
                // A hand's trigger / grip is ours only once the pop-up has opened (1 s of looking at the chip,
                // see kEyeOpenSeconds), and only if it was let go while the eyes were on it. A glance at the
                // chip takes nothing from the game.
                const bool eyeOpen = ui.popup.phase == Ui::Popup::Card;
                for (int h = 0; h < 2; ++h) {
                    eyeTrigArmed[h] = eyeOpen && eyeButton >= 0 && hit[h].target < 0 && (eyeTrigArmed[h] || trigger[h] < 0.3f);
                    eyeGripArmed[h] = eyeOpen && on && hit[h].target < 0 && (eyeGripArmed[h] || grip[h] < 0.3f);
                }
            }
            // The talking list (kCardTalk) and the Voice card opened from it: where the eyes meet them (their pixels),
            // like the pop-up above. A second on the list opens the card in its spot; on the card, the eyes pick a
            // button for the trigger (Mute, Deafen); 1.2 s looking elsewhere turns it back into the list.
            int voiceEyeButton = -1;
            {
                auto gazeUV = [&](int k, float& u, float& v) {
                    const Target& tg = targets[1 + k];
                    if (!eyesFresh || !tg.on || !valid(vr::k_unTrackedDeviceIndex_Hmd))
                        return false;
                    const vr::HmdMatrix34_t& E = poses[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking;
                    float w[3];
                    for (int r = 0; r < 3; ++r)
                        w[r] = E.m[r][0] * gazeDir[0] + E.m[r][1] * gazeDir[1] + E.m[r][2] * gazeDir[2];
                    const vr::HmdMatrix34_t L = Inverse(tg.world);
                    float o[3], d[3];
                    for (int r = 0; r < 3; ++r) {
                        o[r] = L.m[r][0] * E.m[0][3] + L.m[r][1] * E.m[1][3] + L.m[r][2] * E.m[2][3] + L.m[r][3];
                        d[r] = L.m[r][0] * w[0] + L.m[r][1] * w[1] + L.m[r][2] * w[2];
                    }
                    if (o[2] <= 0.05f || d[2] >= -0.05f)
                        return false;
                    const float t = -o[2] / d[2];
                    u = ((o[0] + d[0] * t) / tg.widthM + 0.5f) * tg.texW;
                    v = (0.5f - (o[1] + d[1] * t) / (tg.widthM * tg.texH / tg.texW)) * tg.texH;
                    return true;
                };
                auto inRect = [](const ImVec4& r, float u, float v, float slack) {
                    return r.z > r.x && u > r.x - slack && u < r.z + slack && v > r.y - slack && v < r.w + slack;
                };
                float u = 0, v = 0;
                if (ui.wrist.cards[kCardTalk].open) {
                    const bool looked = (gazeUV(kCardTalk, u, v) && inRect(ui.cards[kCardTalk].rect, u, v, 60)) || pointedBy(1 + kCardTalk) >= 0;
                    talkLook = looked && camera.Others() > 0.5f ? talkLook + dt : 0.0f;
                    const float shown = std::clamp(talkLook, 0.0f, 1.0f);
                    if (shown != ui.talkLook) { // (the chip fills while you look: every frame then)
                        ui.talkLook = shown;
                        ++cardRt[kCardTalk].version;
                    }
                    if (talkLook > 1.0f) { // (kEyeOpenSeconds, like the pop-up)
                        Log("voice: opened with a look");
                        talkLook = 0;
                        voiceAway = 0;
                        voiceByLook = true;
                        voiceHeadLocked = true;
                        WristSettings::Card& vc = ui.wrist.cards[kCardVoice];
                        vc.floating = true;
                        vc.open = true;
                        g_cardCloseAt[kCardVoice] = 0;
                        ui.wrist.cards[kCardTalk].open = false;
                        ui.talkLook = 0;
                        ++cardRt[kCardVoice].version;
                        ++cardRt[kCardTalk].version;
                    }
                } else {
                    talkLook = 0;
                    ui.talkLook = 0;
                }
                Ui::CardView& view = ui.cards[kCardVoice];
                bool on = false;
                if (voiceByLook && ui.wrist.cards[kCardVoice].open) {
                    on = gazeUV(kCardVoice, u, v) && inRect(view.rect, u, v, 60);
                    if (on) {
                        float best = 60; // px from a button's edge
                        for (int b = 0; b <= kVoiceClose; ++b) {
                            const ImVec4& br = b == kVoiceClose ? view.buttons[1] : view.media[b];
                            if (br.z <= br.x)
                                continue;
                            const float dx = std::max({ br.x - u, 0.0f, u - br.z }), dy = std::max({ br.y - v, 0.0f, v - br.w });
                            const float dist = std::sqrt(dx * dx + dy * dy);
                            if (dist < best)
                                best = dist, voiceEyeButton = b;
                        }
                    }
                    voiceAway = on || pointedBy(1 + kCardVoice) >= 0 ? 0.0f : voiceAway + dt;
                    if (voiceAway > 1.2f) { // looked away: back into the list
                        Log("voice: folded back into the list");
                        voiceByLook = false;
                        g_cardCloseAt[kCardVoice] = media::SteadyNow();
                        ui.wrist.cards[kCardVoice].open = false;
                        on = false;
                        voiceEyeButton = -1;
                    }
                }
                if (on != view.eyeOn || voiceEyeButton != view.eyeHover || (on && (std::fabs(u - view.eye.x) > 3 || std::fabs(v - view.eye.y) > 3))) {
                    view.eyeOn = on;
                    view.eye = ImVec2(u, v);
                    view.eyeHover = voiceEyeButton;
                    ++cardRt[kCardVoice].version;
                }
                // The trigger is ours only once your eyes are on a button, and only if it was let go there.
                for (int h = 0; h < 2; ++h)
                    voiceTrigArmed[h] = voiceByLook && voiceEyeButton >= 0 && hit[h].target < 0 && (voiceTrigArmed[h] || trigger[h] < 0.3f);
            }
            auto redrawPanels = [&] { // (add-on buttons live on the panel cards too)
                for (int k = kCardAddon; k < kCardAddon + kPanelSlots; ++k)
                    ++cardRt[k].version;
            };
            for (int h = 0; h < 2; ++h)
                if (handAddon[h] != ui.addonHover[h]) {
                    ui.addonHover[h] = handAddon[h];
                    ++watchVersion;
                    redrawPanels();
                }

            // ---- A notification popping up in front of you (kCardPopup): a chip first, low in your
            // view; pointing at it, or looking at it for half a second, opens it into the card.
            // It leaves when its ring runs out (8 s, paused while you point at it or read it). One
            // at a time: newer ones wait their turn (the newest 3; the rest are just in the list).
            {
                constexpr float kPopSeconds = 8.0f, kEyeSeconds = 20.0f;
                constexpr float kEyeOpenSeconds = 1.0f; // eye mode: looking this long opens it (2026-12-09, user; was 0.3)
                Ui::Popup& pop = ui.popup;
                const double at = media::SteadyNow();
                auto setPhase = [&](Ui::Popup::Phase ph) {
                    pop.phase = ph;
                    pop.phaseAt = at;
                    ++cardRt[kCardPopup].version;
                };
                for (const uint64_t id : alertStore.TakeFresh()) {
                    if (id == pop.id && (pop.phase == Ui::Popup::Chip || pop.phase == Ui::Popup::Card)) {
                        popLeft = pop.eyes ? kEyeSeconds : kPopSeconds; // the one showing came again (x2): it stays longer
                        ++cardRt[kCardPopup].version;
                    } else if (std::find(popQueue.begin(), popQueue.end(), id) == popQueue.end()) {
                        popQueue.push_back(id);
                    }
                }
                while (popQueue.size() > 3)
                    popQueue.pop_front();
                if (!alertStore.Get().popup)
                    popQueue.clear();
                WristSettings::Card& pc = ui.wrist.cards[kCardPopup];
                // An add-on says you're busy (a chase, a round): new ones wait in the queue (and the list).
                // So does the viewfinder while it takes its shot (everything's faded away then).
                const bool holding = camera.Others() < 1 || (alertStore.Get().quietBusy && !addonHost.Busy().empty());
                while (pop.phase == Ui::Popup::None && !popQueue.empty() && !holding) {
                    const uint64_t id = popQueue.front();
                    popQueue.pop_front();
                    const alerts::Alert* al = alertStore.Find(id);
                    if (!al || alertStore.Muted(al->app))
                        continue;
                    pop.id = id;
                    pop.opened = false;
                    pop.folded = false;
                    pop.ring = 1;
                    popLeft = kPopSeconds;
                    popLook = 0;
                    popAway = 0;
                    // Eye mode: at the left edge, out of the way (waits longer there: 20 s).
                    popEyes = pop.eyes = alertStore.Get().eyes && eyesFresh;
                    popHead = popEyes && alertStore.Get().eyesFollow;
                    if (pop.eyes)
                        popLeft = kEyeSeconds;
                    placeInFront(kCardPopup, pop.eyes ? kEyePopSide : 0.0f);
                    g_cardCloseAt[kCardPopup] = 0;
                    pc.open = true;
                    setPhase(Ui::Popup::Chip);
                    Log("notify: pop-up (%s)", al->source == alerts::Source::Windows ? "Windows" : al->source == alerts::Source::Apps ? "an app" : "an add-on");
                }
                if (pop.more != static_cast<int>(popQueue.size())) {
                    pop.more = static_cast<int>(popQueue.size());
                    ++cardRt[kCardPopup].version;
                }
                if (pop.phase != Ui::Popup::None) {
                    const bool exists = alertStore.Find(pop.id) != nullptr; // (cleared, or pushed out of the list)
                    const bool pointed = pointedBy(1 + kCardPopup) >= 0;
                    // Looking at it: your head's forward within ~9 degrees of its middle (eye mode: your eyes on it).
                    bool looked = pop.eyes && ui.cards[kCardPopup].eyeOn;
                    if (!pop.eyes && cardRt[kCardPopup].shown && valid(vr::k_unTrackedDeviceIndex_Hmd)) {
                        const vr::HmdMatrix34_t& E = poses[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking;
                        float v[3] = { pc.pose[0][3] - E.m[0][3], pc.pose[1][3] - E.m[1][3], pc.pose[2][3] - E.m[2][3] };
                        const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                        if (len > 0.05f)
                            looked = -(E.m[0][2] * v[0] + E.m[1][2] * v[1] + E.m[2][2] * v[2]) / len > 0.988f;
                    }
                    if (camera.Others() < 0.5f) { // (hidden for the viewfinder: it waits)
                        looked = false;
                        popLeft += dt;
                    }
                    popLook = looked ? popLook + dt : 0.0f;
                    popAway = looked || pointed || camera.Others() < 0.5f ? 0.0f : popAway + dt;
                    const float total = pop.eyes ? kEyeSeconds : kPopSeconds;
                    if (pop.eyes && (pop.phase == Ui::Popup::Chip || pop.phase == Ui::Popup::Card)) {
                        // Grip (squeezed while your eyes are on it) puts it away; the game doesn't get that squeeze.
                        for (int h = 0; h < 2; ++h)
                            if (eyeGripArmed[h]) {
                                driver(h ? "hold 1 4" : "hold 0 4");
                                if (grip[h] > 0.75f) {
                                    buzz(h);
                                    Log("notify: pop-up put away with a look and grip");
                                    setPhase(Ui::Popup::Leaving);
                                    break;
                                }
                            }
                    }
                    if (pop.phase == Ui::Popup::Leaving) {
                    } else if (!exists) {
                        setPhase(Ui::Popup::Leaving);
                    } else if (pop.eyes && pop.phase == Ui::Popup::Card && popAway > 1.2f) {
                        // Looked away: it folds back into the chip, which waits out the rest of its time (a look
                        // opens it again). 2026-12-09, user: closing on a look away made the card's ring pointless.
                        pop.opened = false;
                        pop.folded = true;
                        popLook = 0;
                        setPhase(Ui::Popup::Chip);
                    } else if (pop.phase == Ui::Popup::Chip && at - pop.phaseAt > 0.25 && (pointed || popLook > (pop.eyes ? kEyeOpenSeconds : 0.5f))) {
                        pop.opened = true;
                        pop.folded = false;
                        popLeft = total;
                        alertStore.MarkRead(pop.id);
                        setPhase(Ui::Popup::Card);
                    }
                    if (pop.phase == Ui::Popup::Chip || pop.phase == Ui::Popup::Card) {
                        if (!pointed && !(pop.phase == Ui::Popup::Card && looked))
                            popLeft -= dt;
                        const float ring = std::clamp(popLeft / total, 0.0f, 1.0f);
                        if (std::floor(ring * 90) != std::floor(pop.ring * 90)) { // (~11 redraws a second)
                            pop.ring = ring;
                            ++cardRt[kCardPopup].version;
                        }
                        if (popLeft <= 0)
                            setPhase(Ui::Popup::Leaving);
                    } else if (pop.phase == Ui::Popup::Leaving && at - pop.phaseAt > 0.32) {
                        pc.open = false;
                        pop.phase = Ui::Popup::None;
                        pop.id = 0;
                        ++cardRt[kCardPopup].version;
                    }
                }
            }

            // Opening a card on the wrist puts any other wrist card away (they share the spot).
            // An add-on's own: closing it tells the add-on, once its turn-off has played (above).
            auto closePanelCard = [&](int k) {
                if (addonHost.PanelAt(k - kCardAddon).panel && !addonClosePending[k - kCardAddon]) {
                    addonClosePending[k - kCardAddon] = true;
                    g_cardCloseAt[k] = media::SteadyNow();
                }
            };
            auto openCard = [&](int k, bool open) {
                if (IsAddonCard(k)) {
                    if (!open)
                        closePanelCard(k);
                } else {
                    if (!open && ui.wrist.cards[k].open && cardRt[k].shown)
                        g_cardCloseAt[k] = media::SteadyNow(); // switches off like an old TV
                    if (open)
                        g_cardCloseAt[k] = 0;
                    ui.wrist.cards[k].open = open;
                }
                if (open && !ui.wrist.cards[k].floating)
                    for (int j = 0; j < kCardCount; ++j)
                        if (j != k && !ui.wrist.cards[j].floating && ui.wrist.cards[j].open) {
                            if (IsAddonCard(j)) {
                                closePanelCard(j);
                            } else {
                                if (cardRt[j].shown)
                                    g_cardCloseAt[j] = media::SteadyNow();
                                ui.wrist.cards[j].open = false;
                            }
                        }
                saveWrist();
                ++watchVersion;
            };

            // A media button / the progress bar pressed, on the watch or the Now playing card:
            // `bar` is the bar's rectangle and `u` the pointer, in the same pixels.
            auto pressMedia = [&](int button, const ImVec4& bar, float u) {
                static const char* const kNames[] = { "previous", "play/pause", "next", "performance", "progress bar", "now playing card", "mic", "soundboard" };
                Log("watch: pressed %s", kNames[button]);
                if (button == kWatchSeek) { // jump to where the pointer is on the bar
                    media::NowPlaying& m = ui.watch.media;
                    const double f = std::clamp((u - bar.x) / std::max(1.0f, bar.z - bar.x), 0.0f, 1.0f);
                    if (ui.player && m.duration > 0) {
                        ui.player->Send(media::Command::Seek, f * m.duration);
                        m.position = f * m.duration; // show it right away; the real one follows
                        m.positionAt = media::SteadyNow();
                    }
                } else if (button < 3 && ui.player) {
                    ui.player->Send(button == 0 ? media::Command::Previous : button == 1 ? media::Command::PlayPause : media::Command::Next);
                    if (button == 1) // show the new state right away; the real one follows
                        ui.watch.media.playing = !ui.watch.media.playing;
                }
                ++watchVersion;
                ++cardRt[kCardMedia].version;
            };

            // One of FragmentsVR's own watch buttons, pressed on the watch or on the Buttons card.
            auto pressWatchButton = [&](int button) {
                if (button == kWatchStats) {
                    Log("watch: pressed performance");
                    openCard(kCardStats, !ui.wrist.cards[kCardStats].open);
                } else if (button == kWatchMic) {
                    if (SettingRow* r = FindSetting(link, "micMuted")) {
                        r->value = ui.micMuted ? 0.0f : 1.0f;
                        link.Set(*r);
                        ui.micMuted = !ui.micMuted;
                        Log("watch: mic %s", ui.micMuted ? "muted" : "live");
                    }
                } else if (button == kWatchAlerts) {
                    Log("watch: pressed notifications");
                    if (ui.wrist.cards[kCardAlerts].open)
                        openCard(kCardAlerts, false);
                    else
                        ui.alertsWanted = true;
                } else if (button == kWatchVoice) {
                    Log("watch: pressed voice");
                    if (ui.wrist.cards[kCardVoice].open) {
                        openCard(kCardVoice, false);
                        voiceByLook = false;
                    } else {
                        voiceByLook = false;
                        voiceHeadLocked = false; // (in front of you, in the room)
                        placeInFront(kCardVoice, 0.0f);
                        openCard(kCardVoice, true);
                    }
                } else if (button == kWatchSound) {
                    Log("watch: pressed soundboard");
                    openCard(kCardSound, !ui.wrist.cards[kCardSound].open);
                } else if (button == kWatchMore) {
                    Log("watch: pressed buttons");
                    openCard(kCardButtons, !ui.wrist.cards[kCardButtons].open);
                } else if (button == kWatchMediaCard) {
                    Log("watch: pressed now playing card");
                    WristSettings::Card& c = ui.wrist.cards[kCardMedia];
                    if (c.open) {
                        openCard(kCardMedia, false);
                    } else {
                        if (c.floating)
                            placeInFront(kCardMedia, 0.0f); // in front of you, for reading the lyrics
                        openCard(kCardMedia, true);
                    }
                }
                ++watchVersion;
            };

            for (int h = 0; h < 2; ++h) { // what each hand is on, on the keyboard, frame by frame
                if (trigger[h] > 0.15f) // (the squeeze has started: from here the laser may dip)
                    continue;
                keyTrail[h][keyTrailAt[h]] = { hit[h].target == 1 + kCardKeyboard ? handMedia[h] : -1, now };
                keyTrailAt[h] = (keyTrailAt[h] + 1) % kKeyTrail;
            }
            // The crop frame: an edge, a corner or (inside it) all of it follows the laser while the trigger's held.
            if (Ui::PhotoView& pv = ui.photoView; pv.cropping) {
                for (int h = 0; h < 2; ++h) { // what each laser is on lights up
                    const int on = cropHand == h ? cropGrab : hit[h].target == 1 + kCardPhoto && handMedia[h] == kPhotoCropArea ? CropGrab(pv, hit[h].u, hit[h].v) : 0;
                    if (on != pv.cropGrab[h]) {
                        pv.cropGrab[h] = on;
                        ++cardRt[kCardPhoto].version;
                    }
                }
                if (cropHand >= 0) {
                    const int h = cropHand;
                    if (trigger[h] > 0.3f && valid(handDev[h])) {
                        driver(h ? "hold 1 2" : "hold 0 2");
                        if (hit[h].target == 1 + kCardPhoto) {
                            const ImVec4& r = pv.picture;
                            const caption::Part next = DragCrop(cropWas, cropGrab, (hit[h].u - cropFrom.x) / std::max(1.0f, r.z - r.x), (hit[h].v - cropFrom.y) / std::max(1.0f, r.w - r.y));
                            if (std::memcmp(&next, &pv.part, sizeof(next)) != 0) {
                                pv.part = next;
                                ++cardRt[kCardPhoto].version;
                            }
                        }
                    } else {
                        cropHand = -1;
                    }
                }
            } else {
                cropHand = -1;
            }
            // Dragging the soundboard's progress bar or volume bar: the knob follows the laser
            // along the bar (even off its ends), and the sound / volume follows the knob.
            if (scrubHand >= 0) {
                const int h = scrubHand;
                const bool seek = scrubTarget == kSoundSeek;
                float& value = seek ? ui.soundScrub : ui.soundVolumeDrag;
                const ImVec4& r = ui.cards[kCardSound].media[scrubTarget];
                const bool held = trigger[h] > 0.3f && valid(handDev[h]) && r.z > r.x;
                if (held) {
                    driver(h ? "hold 1 2" : "hold 0 2");
                    if (hit[h].target == 1 + kCardSound) {
                        const float f = SoundBarValue(r, scrubTarget, hit[h].u);
                        if (std::fabs(f - value) > 0.0005f) {
                            value = f;
                            ++cardRt[kCardSound].version;
                        }
                    }
                }
                if (value >= 0 && value != scrubSent && (!held || now - scrubSentAt > std::chrono::milliseconds(seek ? 120 : 80))) {
                    if (seek)
                        board.SeekPlaying(value);
                    else
                        board.SetVolume(value);
                    scrubSent = value;
                    scrubSentAt = now;
                }
                if (!held) {
                    scrubHand = scrubTarget = -1;
                    ui.soundScrub = ui.soundVolumeDrag = -1;
                    ++cardRt[kCardSound].version;
                }
            }

            // Trigger presses: each hand acts on what its own laser is on. While it's on one
            // of our buttons, games don't see that trigger (no shooting while changing songs).
            for (int h = 0; h < 2; ++h) { // (see RayNote) one line per trigger pull near the watch or a card
                if (!(trigger[h] > 0.7f && !triggerWasDown[h]))
                    continue;
                bool aimedNear = false;
                for (int i = 0; i <= kCardCount; ++i)
                    aimedNear |= rayNote[h][i].what >= 2;
                if (!aimedNear)
                    continue;
                char line[1024];
                int at = snprintf(line, sizeof(line), "press: %s hand on %d (button %d media %d) wear %d alpha %.2f |", h ? "right" : "left", hit[h].target,
                    handButton[h], handMedia[h], wearHand, hudAlpha);
                for (int i = 0; i <= kCardCount && at < static_cast<int>(sizeof(line)) - 120; ++i) {
                    const Target& tg = targets[i];
                    const RayNote& n = rayNote[h][i];
                    if (i > 0 && !ui.wrist.cards[i - 1].open && !cardRt[i - 1].shown)
                        continue;
                    const ImVec4 r = i > 0 ? ui.cards[i - 1].rect : ui.hudCards[0];
                    at += snprintf(line + at, sizeof(line) - at, " [%d on%d %s%s shown%d top%.0f ray%d u%.0f v%.0f t%.3f rect %.0f,%.0f-%.0f,%.0f]", i,
                        tg.on ? 1 : 0, i > 0 && ui.wrist.cards[i - 1].floating ? "float" : "wrist", i > 0 && ui.wrist.cards[i - 1].open ? "" : " closed",
                        i > 0 ? (cardRt[i - 1].shown ? 1 : 0) : 1, i > 0 ? cardRt[i - 1].placedTop : 0.0f, n.what, n.u, n.v, n.t, r.x, r.y, r.z, r.w);
                }
                Log("%s", line);
            }
            for (int h = 0; h < 2; ++h) {
                const bool pulled = trigger[h] > 0.7f && !triggerWasDown[h];
                triggerWasDown[h] = trigger[h] > 0.7f || (triggerWasDown[h] && trigger[h] > 0.3f);
                // Eye mode: a hand aimed at nothing presses the pop-up button your eyes are on.
                const bool byEye = hit[h].target < 0 && eyeButton >= 0 && eyeTrigArmed[h];
                // ... or the Voice card button they're on (opened by a look at the talking list).
                const bool byEyeVoice = !byEye && hit[h].target < 0 && voiceEyeButton >= 0 && voiceTrigArmed[h];
                if (byEye)
                    handMedia[h] = eyeButton;
                if (byEyeVoice)
                    handMedia[h] = voiceEyeButton;
                const int i = byEye ? 1 + kCardPopup : byEyeVoice ? 1 + kCardVoice : hit[h].target;
                const int button = handButton[h];
                const bool onAddonButton = handAddon[h] >= 0;
                if (i < 0 || (button < 0 && !onAddonButton && handMedia[h] < 0))
                    continue;
                driver(h ? "hold 1 2" : "hold 0 2");
                if (trigger[h] < 0.3f)
                    keyHeld[h] = -1;
                if (!pulled) {
                    // A key held down types again: after 0.45 s, about 16 times a second.
                    if (i == 1 + kCardKeyboard && keyHeld[h] >= 0 && keyHeld[h] == handMedia[h] && ui.keyboard.Repeats(keyHeld[h])) {
                        const float held = std::chrono::duration<float>(now - keyHeldAtHand[h]).count();
                        const int want = held < 0.45f ? 0 : 1 + static_cast<int>((held - 0.45f) / 0.06f);
                        for (int n = 0; keyRepeats[h] < want && n < 3; ++n, ++keyRepeats[h])
                            ui.keyboard.Press(keyHeld[h]);
                        keyRepeats[h] = std::max(keyRepeats[h], want - 0);
                        ++cardRt[kCardKeyboard].version;
                    }
                    continue;
                }
                buzz(h);
                if (onAddonButton) { // the add-on's own button: its on_button(id) runs
                    const Ui::AddonButton b = ui.addonButtons[handAddon[h]];
                    Log("watch: pressed %s's \"%s\"", b.addon->fileName.c_str(), b.id.c_str());
                    addonHost.PressButton(*b.addon, b.id);
                    ui.addonPress = handAddon[h];
                    pressedAt = now;
                    ++watchVersion;
                    redrawPanels();
                } else if (handMedia[h] >= 0 && i == 1 + kCardSound) { // on the soundboard card
                    Ui::CardView& view = ui.cards[kCardSound];
                    const int t = handMedia[h];
                    if (ui.soundEdit)
                        ui.soundEditAt = media::SteadyNow(); // (still being used)
                    if (t < kSoundPads) {
                        const int s = SoundPadIndex(ui, t);
                        if (s >= 0 && ui.soundEdit) { // removing: the first tap asks, the second removes
                            const std::string& file = ui.sounds[s].file;
                            if (ui.soundAsk == file) {
                                Log("soundboard: removing %s", ui.sounds[s].name.c_str());
                                board.RemoveFile(board.Folder() / std::filesystem::path(reinterpret_cast<const char8_t*>(file.c_str())));
                                ui.soundAsk.clear();
                            } else {
                                ui.soundAsk = file;
                                ui.soundAskAt = media::SteadyNow();
                            }
                        } else if (s >= 0) {
                            Log("soundboard: %s", ui.sounds[s].name.c_str());
                            board.Play(s);
                        } else if (s == kPadAdd) { // the Files card, in front of you
                            ui.soundFilesWanted = true;
                        } else if (s == kPadMore) {
                            ui.soundPage = (ui.soundPage + 1) % SoundPages(ui);
                        }
                    } else if (t == kSoundPageBack) {
                        const int pages = SoundPages(ui);
                        ui.soundPage = (ui.soundPage % pages + pages - 1) % pages;
                    } else if (t == kSoundStop) {
                        board.StopAll();
                    } else if ((t == kSoundVolume || t == kSoundSeek) && scrubHand < 0) { // jump there, and follow the laser while held
                        float& value = t == kSoundSeek ? ui.soundScrub : ui.soundVolumeDrag;
                        value = SoundBarValue(view.media[t], t, hit[h].u);
                        if (t == kSoundSeek)
                            board.SeekPlaying(value);
                        else
                            board.SetVolume(value);
                        scrubSent = value;
                        scrubSentAt = now;
                        scrubHand = h;
                        scrubTarget = t;
                    } else if (t == kSoundHear) {
                        board.SetHearToo(!board.HearToo());
                    } else if (t == kSoundPause) {
                        board.TogglePause();
                    } else if (t == kSoundEdit) {
                        ui.soundEdit = !ui.soundEdit;
                        ui.soundEditAt = media::SteadyNow();
                        ui.soundAsk.clear();
                        Log("soundboard: edit %s", ui.soundEdit ? "on" : "off");
                    }
                    view.mediaPress = t;
                    cardPressedAt = now;
                    ++cardRt[kCardSound].version;
                } else if (handMedia[h] >= 0 && i == 1 + kCardFiles) { // on the Files card
                    const bool row = handMedia[h] < static_cast<int>(ui.files.targets.size()) && ui.files.targets[handMedia[h]].kind == files::Spot::Row;
                    if (row && !ui.files.MenuOpen())
                        continue; // (rows: pressed when the trigger is let go, see the list code below)
                    ui.files.Press(handMedia[h]);
                    ui.cards[kCardFiles].mediaPress = handMedia[h];
                    cardPressedAt = now;
                    ++cardRt[kCardFiles].version;
                } else if (handMedia[h] >= 0 && i == 1 + kCardKeyboard) { // on the keyboard
                    // Squeezing the trigger dips the laser a little: press the key you were on
                    // just before the squeeze started (the last one seen with the trigger let go,
                    // if that was within 0.3 s), not the one the squeeze moved you onto.
                    int key = handMedia[h];
                    const KeyAim& lastAim = keyTrail[h][(keyTrailAt[h] + kKeyTrail - 1) % kKeyTrail];
                    if (lastAim.key >= 0 && now - lastAim.at < std::chrono::milliseconds(300))
                        key = lastAim.key;
                    handMedia[h] = key;
                    ui.keyboard.Press(key);
                    ui.cards[kCardKeyboard].mediaPress = key;
                    keyHeld[h] = key;
                    keyHeldAtHand[h] = now;
                    keyRepeats[h] = 0;
                    cardPressedAt = now;
                    ++cardRt[kCardKeyboard].version;
                } else if (handMedia[h] >= 0 && i == 1 + kCardPhoto) { // on the photo card
                    Ui::PhotoView& pv = ui.photoView;
                    const int t = handMedia[h];
                    const double at = media::SteadyNow();
                    if (t == kPhotoPrev || t == kPhotoNext) {
                        pv.index = std::clamp(pv.index + (t == kPhotoNext ? 1 : -1), 0, std::max(0, static_cast<int>(pv.list.size()) - 1));
                        pv.deleteArmedUntil = 0;
                        pv.message.clear();
                    } else if (t == kPhotoCaption) {
                        (pv.captioning ? captionMake : captionWanted) = !pv.captioning || !pv.words.Text().empty();
                    } else if (t == kPhotoCancel) {
                        pv.captioning = pv.cropping = false;
                    } else if (t == kPhotoCrop) {
                        if (pv.cropping) {
                            cropMake = true;
                        } else if (!pv.job) {
                            pv.cropping = true;
                            pv.part = {};
                            pv.deleteArmedUntil = 0;
                            pv.message.clear();
                            Log("photo: cropping");
                        }
                    } else if (t == kPhotoCropArea) {
                        if (const int grab = CropGrab(pv, hit[h].u, hit[h].v)) { // (the other hand can take over)
                            cropHand = h;
                            cropGrab = grab;
                            cropFrom = ImVec2(hit[h].u, hit[h].v);
                            cropWas = pv.part;
                        }
                    } else if (const std::filesystem::path* p = pv.Current(); p && t == kPhotoCopy) {
                        const bool ok = photo::CopyFileToClipboard(*p);
                        pv.message = ok ? "Copied: paste it anywhere" : "Couldn't copy that picture";
                        pv.messageAt = at;
                        Log("photo: %s %s", ok ? "copied" : "couldn't copy", Utf8(p->filename().c_str()).c_str());
                    } else if (p && t == kPhotoDelete) {
                        if (pv.deleteArmedUntil > at) { // the second press: to the Recycle Bin
                            const std::filesystem::path gone = *p;
                            const bool ok = photo::RecycleFile(gone);
                            Log("photo: %s %s", ok ? "deleted (Recycle Bin)" : "couldn't delete", Utf8(gone.filename().c_str()).c_str());
                            pv.deleteArmedUntil = 0;
                            if (ok) {
                                pv.list.erase(pv.list.begin() + pv.index);
                                pv.index = std::min(pv.index, std::max(0, static_cast<int>(pv.list.size()) - 1));
                                pv.message = "Deleted: it's in the Recycle Bin";
                                ui.files.Refresh();
                                if (pv.list.empty()) { // nothing left to show
                                    g_cardCloseAt[kCardPhoto] = at;
                                    ui.wrist.cards[kCardPhoto].open = false;
                                }
                            } else {
                                pv.message = "Couldn't delete that picture";
                            }
                            pv.messageAt = at;
                        } else {
                            pv.deleteArmedUntil = at + 3.0;
                        }
                    }
                    ui.cards[kCardPhoto].mediaPress = t;
                    cardPressedAt = now;
                    ++cardRt[kCardPhoto].version;
                } else if (handMedia[h] >= 0 && i == 1 + kCardPopup) { // the pop-up's buttons
                    const int t = handMedia[h];
                    if (const alerts::Alert* al = alertStore.Find(ui.popup.id)) {
                        const std::string app = al->app;
                        if (t == kPopupMute) {
                            alertStore.Mute(app, 60);
                            popQueue.erase(std::remove_if(popQueue.begin(), popQueue.end(), [&](uint64_t id) {
                                const alerts::Alert* o = alertStore.Find(id);
                                return o && o->app == app;
                            }), popQueue.end());
                            Log("notify: pop-up: muted that app for 1 h");
                        } else if (t == kPopupList) {
                            ui.alertsWanted = true;
                        }
                    }
                    ui.popup.phase = Ui::Popup::Leaving;
                    ui.popup.phaseAt = media::SteadyNow();
                    ui.cards[kCardPopup].mediaPress = t;
                    cardPressedAt = now;
                    ++cardRt[kCardPopup].version;
                } else if (handMedia[h] >= 0 && i == 1 + kCardVoice) { // the voice card: mute, deafen, connect
                    const int t = handMedia[h];
                    if (t == kVoiceMute) {
                        Log("voice: Mute pressed (%s)", ui.voice.selfDeaf ? "undeafens" : ui.voice.selfMute ? "unmutes" : "mutes");
                        discordVoice.PressMute();
                    } else if (t == kVoiceDeaf) {
                        Log("voice: Deafen pressed (%s)", ui.voice.selfDeaf ? "undeafens" : "deafens");
                        discordVoice.PressDeaf();
                    } else if (t == kVoiceConnect) {
                        discordVoice.AuthorizeAgain();
                        Log("voice: asking Discord again");
                    } else if (t == kVoiceClose) { // (the x, by eye)
                        Log("voice: closed with a look");
                        voiceByLook = false;
                        openCard(kCardVoice, false);
                        ui.cards[kCardVoice].eyeOn = false;
                        ui.cards[kCardVoice].eyeHover = -1;
                    }
                    ui.cards[kCardVoice].mediaPress = t;
                    cardPressedAt = now;
                    ++cardRt[kCardVoice].version;
                } else if (handMedia[h] >= 0 && i == 1 + kCardAlerts) { // the list card's tabs, Clear all, Unmute, switches
                    const int t = handMedia[h];
                    alerts::Settings s = alertStore.Get();
                    if (t < kListClear) {
                        ui.alertsTab = t - kListTabs;
                    } else if (t == kListClear) {
                        alertStore.Clear();
                        Log("notify: list cleared");
                    } else if (t == kListUnmute) {
                        const int64_t unixNow = static_cast<int64_t>(std::time(nullptr));
                        for (const auto& [app, until] : s.mutedUntil)
                            if (until > unixNow) {
                                alertStore.Unmute(app);
                                break;
                            }
                    } else if (t == kListPopup || t == kListHide) {
                        (t == kListPopup ? s.popup : s.hideText) = !(t == kListPopup ? s.popup : s.hideText);
                        alertStore.Set(s);
                        Log("notify: %s %s", t == kListPopup ? "pop-ups" : "hide message text", (t == kListPopup ? s.popup : s.hideText) ? "on" : "off");
                    }
                    ui.cards[kCardAlerts].mediaPress = t;
                    cardPressedAt = now;
                    ++cardRt[kCardAlerts].version;
                } else if (handMedia[h] >= 0 && i == 1 + kCardButtons) { // a tile, or the Favorites / Done pill
                    const Ui::ButtonTile t = ui.buttonTiles[handMedia[h]];
                    if (t.key.empty()) {
                        ui.buttonsEdit = !ui.buttonsEdit;
                        Log("watch: picking favorites %s", ui.buttonsEdit ? "on" : "off");
                    } else if (ui.buttonsEdit) {
                        const bool done = dock::Toggle(ui.wrist, dock::Items(ui), t.key);
                        Log("watch: favorite %s%s", t.key.c_str(), done ? "" : ": no room");
                        if (done)
                            saveWrist();
                        else
                            ui.buttonsFullAt = media::SteadyNow();
                    } else if (t.target >= 0) {
                        pressWatchButton(t.target);
                    } else {
                        Log("watch: pressed %s's \"%s\"", t.addonFile.c_str(), t.id.c_str());
                        for (const auto& a : addonHost.List())
                            if (a->fileName == t.addonFile && a->enabled)
                                addonHost.PressButton(*a, t.id);
                        redrawPanels();
                    }
                    ui.cards[kCardButtons].mediaPress = handMedia[h];
                    cardPressedAt = now;
                    ++cardRt[kCardButtons].version;
                    ++watchVersion;
                } else if (handMedia[h] >= 0) { // on the Now playing card
                    Ui::CardView& view = ui.cards[kCardMedia];
                    pressMedia(handMedia[h], view.media[kWatchSeek], hit[h].u);
                    view.mediaPress = handMedia[h];
                    cardPressedAt = now;
                } else if (i == 0) {
                    if (button < kWatchStats || button == kWatchSeek)
                        pressMedia(button, ui.watchButtons[kWatchSeek], hit[h].u);
                    else
                        pressWatchButton(button);
                    ui.watchPress = button;
                    pressedAt = now;
                    ++watchVersion;
                } else {
                    const int k = i - 1;
                    WristSettings::Card& c = ui.wrist.cards[k];
                    if (k == kCardSound && button == 0) { // the soundboard's "+": add sounds (the Files card)
                        Log("watch: soundboard card: add sounds");
                        ui.soundFilesWanted = true;
                        ui.cards[k].press = button;
                        cardPressedAt = now;
                        ++cardRt[k].version;
                        continue;
                    }
                    Log("watch: %s card: %s", k == kCardStats ? "performance" : k == kCardMedia ? "now playing" : k == kCardSound ? "soundboard" : k == kCardAlerts ? "notifications" : k == kCardVoice ? "voice" : k == kCardButtons ? "buttons" : "add-on",
                        button == 1 ? "closed" : c.floating ? "back on the wrist" : "popped out");
                    if (button == 1) {
                        openCard(k, false);
                        if (k == kCardVoice) // (opened by a look: the talking list comes back)
                            voiceByLook = false;
                    } else if (!c.floating) { // pop out: stays exactly where it is, now in the room
                        // Floating cards are drawn in the middle of their image, not at its
                        // bottom: move the overlay down by that much so the card stays put.
                        const ImVec4& r = ui.cards[k].rect;
                        const float shiftM = ((r.y + r.w) * 0.5f - CardH(k) * 0.5f) * targets[i].widthM / kStatsWidth;
                        const vr::HmdMatrix34_t down = { { { 1, 0, 0, 0 }, { 0, 1, 0, -shiftM }, { 0, 0, 1, 0 } } };
                        const vr::HmdMatrix34_t placed = Mul(targets[i].world, down);
                        // It lifts off toward you (5 cm along its face), animated (g_cardPopAt).
                        const vr::HmdMatrix34_t lift = { { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0.05f } } };
                        const vr::HmdMatrix34_t lifted = Mul(placed, lift);
                        std::memcpy(c.pose, lifted.m, sizeof(c.pose));
                        cardRt[k].popFrom = placed;
                        g_cardPopAt[k] = media::SteadyNow();
                        c.width = targets[i].widthM;
                        c.floating = true;
                        saveWrist();
                    } else { // back on the wrist: it flies there from where it is (g_cardReturnAt)
                        std::memcpy(cardRt[k].returnFrom.m, c.pose, sizeof(c.pose));
                        cardRt[k].returnWidth = c.width;
                        g_cardReturnAt[k] = media::SteadyNow();
                        g_cardPopAt[k] = 0;
                        c.floating = false;
                        openCard(k, true);
                    }
                    cardRt[k].moved = true;
                    ui.cards[k].press = button;
                    cardPressedAt = now;
                    ++cardRt[k].version;
                }
            }
            if ((ui.watchPress >= 0 || ui.addonPress >= 0) && now - pressedAt > std::chrono::milliseconds(250)) {
                ui.watchPress = ui.addonPress = -1;
                ++watchVersion;
                redrawPanels();
            }
            for (int k = 0; k < kCardCount; ++k)
                if ((ui.cards[k].press >= 0 || ui.cards[k].mediaPress >= 0) && now - cardPressedAt > std::chrono::milliseconds(250)) {
                    ui.cards[k].press = ui.cards[k].mediaPress = -1;
                    ++cardRt[k].version;
                }

            // Pointing at an add-on panel or the Buttons card with more on it than fits: the stick scrolls it
            // (and games don't see that stick meanwhile).
            for (int h = 0; h < 2; ++h) {
                const int card = hit[h].target - 1;
                if (!IsAddonCard(card) && card != kCardButtons)
                    continue;
                float& scroll = card == kCardButtons ? ui.buttonsScroll : ui.addonScroll[card - kCardAddon];
                const float most = card == kCardButtons ? ui.buttonsScrollMax : ui.addonScrollMax[card - kCardAddon];
                if (!ui.wrist.cards[card].open || most <= 0 || cardRt[card].holder == h || grip[h] > 0.4f)
                    continue;
                driver(h ? "hold 1 1" : "hold 0 1");
                const float s = std::fabs(stickY[h]) > 0.15f ? stickY[h] : 0.0f;
                if (s != 0.0f) {
                    const float before = scroll;
                    scroll = std::clamp(scroll - s * 520.0f * dt, 0.0f, most); // stick up = earlier lines
                    if (scroll != before)
                        ++cardRt[card].version;
                }
            }

            // The Files card's list: pull the trigger on a file and let go = press it (select /
            // open, as before); move while holding = a rectangle that selects every file it
            // touches (the list scrolls near its top / bottom edge). Pulling on empty space and
            // letting go clears the selection.
            for (int h = 0; h < 2; ++h) {
                const bool down = trigger[h] > 0.7f || (filesTrigWas[h] && trigger[h] > 0.3f);
                const bool pulledNow = down && !filesTrigWas[h];
                filesTrigWas[h] = down;
                const bool onCard = hit[h].target == 1 + kCardFiles && ui.files.IsOpen();
                const ImVec2 at(hit[h].u, hit[h].v);
                const ImVec4 lr = ui.files.listRect;
                const bool inList = onCard && at.x >= lr.x && at.x <= lr.z && at.y >= lr.y && at.y <= lr.w;
                const int t = handMedia[h];
                const bool onRow = onCard && t >= 0 && t < static_cast<int>(ui.files.targets.size()) && ui.files.targets[t].kind == files::Spot::Row;
                if (pulledNow && onCard && ui.files.MenuOpen() && t < 0) {
                    ui.files.CloseMenu(); // (pulling on nothing closes the menu)
                } else if (pulledNow && inList && (onRow || t < 0) && !ui.files.MenuOpen() && filesHand < 0 && ui.files.SourceShown() < 0) {
                    filesHand = h;
                    filesFrom = at;
                    filesRow = onRow ? ui.files.targets[t].index : -1;
                    if (onRow) {
                        buzz(h);
                        ui.cards[kCardFiles].mediaPress = t;
                        cardPressedAt = now;
                        ++cardRt[kCardFiles].version;
                    }
                }
                if (filesHand != h)
                    continue;
                if (down) {
                    driver(h ? "hold 1 2" : "hold 0 2");
                    if (!ui.files.Dragging() && onCard && std::hypot(at.x - filesFrom.x, at.y - filesFrom.y) > 16.0f) {
                        ui.files.DragStart(filesFrom);
                        ui.cards[kCardFiles].mediaPress = -1;
                    }
                    if (ui.files.Dragging() && onCard) {
                        const float edge = 48.0f; // near the list's top / bottom: it scrolls, faster the further in
                        if (at.y < lr.y + edge)
                            ui.files.Scroll(-900.0f * dt * std::min(1.0f, (lr.y + edge - at.y) / edge));
                        else if (at.y > lr.w - edge)
                            ui.files.Scroll(900.0f * dt * std::min(1.0f, (at.y - (lr.w - edge)) / edge));
                        ui.files.DragMove(at);
                    }
                } else {
                    if (ui.files.Dragging()) {
                        ui.files.DragEnd();
                        Log("files: rectangle selected %d", ui.files.MarkedCount());
                    } else if (filesRow >= 0) {
                        for (int b = 0; b < static_cast<int>(ui.files.targets.size()); ++b)
                            if (ui.files.targets[b].kind == files::Spot::Row && ui.files.targets[b].index == filesRow) {
                                ui.files.Press(b);
                                break;
                            }
                    } else {
                        ui.files.ClearMarks();
                    }
                    filesHand = -1;
                    ++cardRt[kCardFiles].version;
                }
            }
            // The right thumbstick click on the Files card opens its menu there (on the file
            // under the pointer), or closes it. Games don't get the click while pointing at it.
            {
                constexpr unsigned kStickClick = 1u << 4; // proto::ButtonStickClick
                const bool onCard = hit[1].target == 1 + kCardFiles && ui.files.IsOpen();
                const bool click = (buttons[1] & kStickClick) != 0;
                if (onCard)
                    driver("hold 1 8");
                if (click && !filesStickWas && onCard && !ui.files.Dragging()) {
                    if (ui.files.MenuOpen()) {
                        ui.files.CloseMenu();
                    } else {
                        const int t = handMedia[1];
                        const int row = t >= 0 && t < static_cast<int>(ui.files.targets.size()) && ui.files.targets[t].kind == files::Spot::Row ? ui.files.targets[t].index : -1;
                        ui.files.OpenMenu(ImVec2(hit[1].u, hit[1].v), row);
                        buzz(1);
                    }
                    ++cardRt[kCardFiles].version;
                }
                filesStickWas = click;
            }

            // Pointing at the Files card: the stick scrolls its list (not while gripping it: then
            // the stick pushes / pulls the card).
            for (int h = 0; h < 2; ++h) {
                if (hit[h].target != 1 + kCardFiles || ui.files.scrollMax <= 0 || cardRt[kCardFiles].holder == h || grip[h] > 0.4f)
                    continue;
                driver(h ? "hold 1 1" : "hold 0 1");
                const float s = std::fabs(stickY[h]) > 0.15f ? stickY[h] : 0.0f;
                if (s != 0.0f)
                    ui.files.Scroll(-s * 700.0f * dt); // stick up = toward the top
            }

            // Grip a popped-out card while pointing at it to drag it; the stick pushes it away
            // or pulls it in along the laser. Gripping it with the other hand too: each hand
            // pins the spot its pointer is on, and the card moves, turns and scales so both
            // spots stay under their pointers.
            auto toHand = [](const vr::HmdMatrix34_t& hand, const float world[3], float out[3]) { // a world point, in hand coordinates
                const vr::HmdMatrix34_t inv = Inverse(hand);
                for (int r = 0; r < 3; ++r)
                    out[r] = inv.m[r][0] * world[0] + inv.m[r][1] * world[1] + inv.m[r][2] * world[2] + inv.m[r][3];
            };
            auto toWorld = [](const vr::HmdMatrix34_t& m, const float p[3], float out[3]) {
                for (int r = 0; r < 3; ++r)
                    out[r] = m.m[r][0] * p[0] + m.m[r][1] * p[1] + m.m[r][2] * p[2] + m.m[r][3];
            };
            auto hitPoint = [&](int h, float out[3]) { // where hand h's pointer is on its target, in the room
                const Target& tg = targets[hit[h].target];
                const float heightM = tg.widthM * tg.texH / tg.texW;
                const float local[3] = { (hit[h].u / tg.texW - 0.5f) * tg.widthM, (0.5f - hit[h].v / tg.texH) * heightM, 0.0f };
                toWorld(tg.world, local, out);
            };
            auto startTwoHands = [&](CardRuntime& rt, const WristSettings::Card& c) {
                std::memcpy(rt.twoHandStart.m, c.pose, sizeof(c.pose));
                rt.twoHandStartWidth = c.width;
                toWorld(handPose[rt.holder], rt.pin[rt.holder], rt.pinStart[rt.holder]);
                toWorld(handPose[rt.scaler], rt.pin[rt.scaler], rt.pinStart[rt.scaler]);
            };
            for (int h = 0; h < 2; ++h) {
                const bool gripped = grip[h] > 0.75f && !gripWasDownHand[h];
                gripWasDownHand[h] = grip[h] > 0.75f || (gripWasDownHand[h] && grip[h] > 0.4f);
                const int i = hit[h].target;
                if (!gripped || i < 1 || !ui.wrist.cards[i - 1].floating)
                    continue;
                if (ui.wristGrabbed && h == 1 - wearHand) // that hand is holding the watch
                    continue;
                const int k = i - 1;
                CardRuntime& rt = cardRt[k];
                float spot[3];
                hitPoint(h, spot);
                if (rt.holder < 0) {
                    rt.holder = h;
                    rt.holderDevice = handDev[h];
                    rt.grabOffset = Mul(Inverse(handPose[h]), targets[i].world);
                    toHand(handPose[h], spot, rt.pin[h]);
                    buzz(h);
                } else if (rt.holder != h && rt.scaler < 0) {
                    rt.scaler = h;
                    toHand(handPose[h], spot, rt.pin[h]);
                    // The holder's pin: where its pointer is now (or, if it's off the card,
                    // where it gripped).
                    if (hit[rt.holder].target == i) {
                        float other[3];
                        hitPoint(rt.holder, other);
                        toHand(handPose[rt.holder], other, rt.pin[rt.holder]);
                    }
                    startTwoHands(rt, ui.wrist.cards[k]);
                    buzz(h);
                }
            }
            for (int k = 0; k < kCardCount; ++k) {
                CardRuntime& rt = cardRt[k];
                WristSettings::Card& c = ui.wrist.cards[k];
                if (rt.holder < 0)
                    continue;
                if (!c.floating || !c.open) {
                    rt.holder = rt.scaler = -1;
                    continue;
                }
                // One of two hands letting go: the other keeps holding it, from where it is now.
                if (rt.scaler >= 0 && (grip[rt.scaler] < 0.4f || !valid(handDev[rt.scaler])))
                    rt.scaler = -1;
                if (grip[rt.holder] < 0.4f || !valid(handDev[rt.holder])) {
                    if (rt.scaler < 0) { // let go: stays there
                        rt.holder = -1;
                        rt.moved = true; // back to a fixed spot in the room
                        saveWrist();
                        continue;
                    }
                    rt.holder = rt.scaler;
                    rt.scaler = -1;
                    rt.holderDevice = handDev[rt.holder];
                    vr::HmdMatrix34_t now_;
                    std::memcpy(now_.m, c.pose, sizeof(c.pose));
                    rt.grabOffset = Mul(Inverse(handPose[rt.holder]), now_); // the other hand carries on from here
                }
                const int h = rt.holder;
                if (rt.scaler < 0) {
                    // One hand: it rides that hand (see the placement below).
                    rt.holderDevice = handDev[h];
                    // The stick pushes / pulls along where the laser points (its direction in
                    // the hand's own coordinates), and games don't see that stick meanwhile.
                    driver(h ? "hold 1 1" : "hold 0 1");
                    const float s = std::fabs(stickY[h]) > 0.15f ? stickY[h] : 0.0f;
                    if (s != 0.0f) {
                        const float dir[3] = { -tipOffset[h].m[0][2], -tipOffset[h].m[1][2], -tipOffset[h].m[2][2] };
                        const float step = s * 1.5f * dt; // up to 1.5 m/s
                        float p[3] = { rt.grabOffset.m[0][3] + dir[0] * step, rt.grabOffset.m[1][3] + dir[1] * step,
                            rt.grabOffset.m[2][3] + dir[2] * step };
                        const float dist = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
                        if ((dist > 0.12f || s > 0) && (dist < 5.0f || s < 0)) {
                            for (int r = 0; r < 3; ++r) {
                                rt.pin[h][r] += p[r] - rt.grabOffset.m[r][3]; // the grabbed spot moves with it
                                rt.grabOffset.m[r][3] = p[r];
                            }
                        }
                    }
                    const vr::HmdMatrix34_t held = Mul(handPose[h], rt.grabOffset);
                    std::memcpy(c.pose, held.m, sizeof(c.pose));
                    rt.moved = true;
                    continue;
                }
                // Two hands: from the card as it was when both gripped, turn by how the line
                // between the two pinned spots turned, scale by how much it stretched, and
                // anchor at the holder's spot. Both spots then land exactly under their hands.
                const int g = rt.scaler;
                float a[3], b[3];
                toWorld(handPose[h], rt.pin[h], a);
                toWorld(handPose[g], rt.pin[g], b);
                const float* a0 = rt.pinStart[h];
                const float* b0 = rt.pinStart[g];
                float v0[3] = { b0[0] - a0[0], b0[1] - a0[1], b0[2] - a0[2] }, v[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
                const float l0 = std::sqrt(v0[0] * v0[0] + v0[1] * v0[1] + v0[2] * v0[2]);
                const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                if (l0 < 0.01f || l < 0.01f)
                    continue;
                const float stretch = std::clamp(l / l0, 0.12f / rt.twoHandStartWidth, 2.5f / rt.twoHandStartWidth);
                for (float& x : v0)
                    x /= l0;
                for (float& x : v)
                    x /= l;
                // The rotation taking v0 onto v (Rodrigues).
                const float axis[3] = { v0[1] * v[2] - v0[2] * v[1], v0[2] * v[0] - v0[0] * v[2], v0[0] * v[1] - v0[1] * v[0] };
                const float sn = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
                const float cs = v0[0] * v[0] + v0[1] * v[1] + v0[2] * v[2];
                float R[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
                if (sn > 1e-5f) {
                    const float kx = axis[0] / sn, ky = axis[1] / sn, kz = axis[2] / sn;
                    const float K[3][3] = { { 0, -kz, ky }, { kz, 0, -kx }, { -ky, kx, 0 } };
                    float K2[3][3];
                    for (int r = 0; r < 3; ++r)
                        for (int col2 = 0; col2 < 3; ++col2)
                            K2[r][col2] = K[r][0] * K[0][col2] + K[r][1] * K[1][col2] + K[r][2] * K[2][col2];
                    for (int r = 0; r < 3; ++r)
                        for (int col2 = 0; col2 < 3; ++col2)
                            R[r][col2] += sn * K[r][col2] + (1 - cs) * K2[r][col2];
                }
                const vr::HmdMatrix34_t& P0 = rt.twoHandStart;
                vr::HmdMatrix34_t P{};
                for (int r = 0; r < 3; ++r) {
                    for (int col2 = 0; col2 < 3; ++col2)
                        P.m[r][col2] = R[r][0] * P0.m[0][col2] + R[r][1] * P0.m[1][col2] + R[r][2] * P0.m[2][col2];
                    const float d[3] = { P0.m[0][3] - a0[0], P0.m[1][3] - a0[1], P0.m[2][3] - a0[2] };
                    P.m[r][3] = a[r] + stretch * (R[r][0] * d[0] + R[r][1] * d[1] + R[r][2] * d[2]);
                }
                std::memcpy(c.pose, P.m, sizeof(c.pose));
                c.width = rt.twoHandStartWidth * stretch;
                // When one hand lets go, the other carries on holding it from here.
                rt.grabOffset = Mul(Inverse(handPose[h]), P);
                rt.moved = true;
            }
        }

        // The cards: shown, placed and measured only while open (and, on the wrist, while
        // the watch is in view).
        bool cardDirty[kCardCount] = {};
        // The wearing hand's pose, for a card flying back to the watch (false: not tracked).
        auto returnHand = [&](vr::HmdMatrix34_t& out) {
            const vr::TrackedDeviceIndex_t hand = vr::VRSystem()->GetTrackedDeviceIndexForControllerRole(
                ui.wrist.hand > 0.5f ? vr::TrackedControllerRole_RightHand : vr::TrackedControllerRole_LeftHand);
            vr::TrackedDevicePose_t all[vr::k_unMaxTrackedDeviceCount];
            vr::VRSystem()->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding, SecondsToPhotons(), all, vr::k_unMaxTrackedDeviceCount);
            if (hand >= vr::k_unMaxTrackedDeviceCount || !all[hand].bPoseIsValid)
                return false;
            out = all[hand].mDeviceToAbsoluteTracking;
            return true;
        };
        vr::HmdMatrix34_t H{};
        // The inked outlines boil: a new drawing ~8 times a second while the watch is in view.
        const int inkFrame = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() / 125 % kInkFrames);
        auto cardAlpha = [&camera](CardRuntime& rt, float a) {
            rt.wantAlpha = a;
            a *= camera.Others();
            if (a != rt.sentAlpha) {
                rt.sentAlpha = a;
                vr::VROverlay()->SetOverlayAlpha(rt.overlay, a);
            }
        };
        // A card riding the headset at a fixed spot: placed once, not every loop.
        auto placeOnHead = [&](CardRuntime& rt, int as, float width, const vr::HmdMatrix34_t& rel) {
            if (rt.headAs != as || rt.headWidth != width || std::memcmp(&rt.headRel, &rel, sizeof(rel)) != 0) {
                rt.headAs = as;
                rt.headWidth = width;
                rt.headRel = rel;
                vr::VROverlay()->SetOverlayWidthInMeters(rt.overlay, width);
                vr::VROverlay()->SetOverlayTransformTrackedDeviceRelative(rt.overlay, vr::k_unTrackedDeviceIndex_Hmd, &rel);
            }
            cardAlpha(rt, 1.0f);
        };
        if (ui.dockMoving) { // a dock button lifting under the pointer: every frame (drawing it sets this again)
            ui.dockMoving = false;
            ++watchVersion;
            ++watchOnlyBumps;
        }
        bool inkTick = false;
        if (inkFrame != g_inkFrame) {
            g_inkFrame = inkFrame;
            inkTick = true;
            if (hudShown && hudAlpha > 0.05f) {
                ++watchVersion;
                ++watchOnlyBumps;
            }
        }
        const double steadyNow = media::SteadyNow();
        for (int k = 0; k < kCardCount; ++k) {
            if (g_cardAppearing[k] || CardPopping(k) || CardReturning(k) || CardLanding(k) || CardClosing(k)) // effects play at full frame rate
                ++cardRt[k].version;
            if (g_cardRedrawAt[k] > 0 && steadyNow >= g_cardRedrawAt[k]) { // (a GIF's next frame)
                g_cardRedrawAt[k] = 0;
                ++cardRt[k].version;
            }
        }
        // Whether a floating card placed in the room is in front of you (within ~70 degrees of where
        // the head points): the ink boil redraws only those, not every open card in the room.
        auto inFront = [&](const float (*pose)[4]) {
            if (!headNowValid)
                return true;
            const float v[3] = { pose[0][3] - headNow.m[0][3], pose[1][3] - headNow.m[1][3], pose[2][3] - headNow.m[2][3] };
            const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
            if (len < 0.05f)
                return true;
            // (the head looks down its -Z)
            const float ahead = -(headNow.m[0][2] * v[0] + headNow.m[1][2] * v[1] + headNow.m[2][2] * v[2]) / len;
            return ahead > 0.34f;
        };
        const bool panelsChanged = addonHost.HudVersion() != addonPanelSeen;
        addonPanelSeen = addonHost.HudVersion();
        for (int k = 0; k < kCardCount; ++k) {
            CardRuntime& rt = cardRt[k];
            const WristSettings::Card& c = ui.wrist.cards[k];
            if (rt.overlay == vr::k_ulOverlayHandleInvalid)
                continue;
            const bool wanted = (ui.wrist.watch || IsFreeCard(k)) && (c.open || CardClosing(k)) && (c.floating || (hudShown && hudAlpha > 0.05f));
            const bool statsTile = k == kCardButtons && !ui.wrist.cards[kCardStats].open; // (its Stats tile shows the frame rate)
            if (wanted && (k == kCardStats || statsTile) && probe.Update()) {
                ui.perf = probe.Get();
                if (const std::string lost = link.Stat("videoLostTotal"); !lost.empty()) {
                    auto count = [&](const char* key) { return std::strtoll(link.Stat(key).c_str(), nullptr, 10); };
                    ui.perf.streamDropped = count("videoLostTotal") + count("framesSkippedTotal") + count("hsDroppedTotal");
                }
                // The headset's own numbers (the driver drops them when they're older than ~3 s).
                ui.perf.hsValid = !link.Stat("hsGpuPct").empty();
                if (ui.perf.hsValid) {
                    auto num = [&](const char* key, float none) { return link.Stat(key).empty() ? none : link.StatF(key); };
                    ui.perf.hsGpuPct = num("hsGpuPct", -1);
                    ui.perf.hsCpuPct = num("hsCpuPct", -1);
                    ui.perf.hsFps = num("hsAppFps", 0);
                    ui.perf.hsHz = num("hsDisplayHz", ui.perf.targetFps);
                    ui.perf.hsDecodeMs = num("hsDecodeMs", -1);
                }
                ++rt.version;
            }
            if (IsAddonCard(k) && panelsChanged) // an add-on changed a panel
                ++rt.version;
            if (k == kCardMedia && rt.watchSeen != watchVersion - watchOnlyBumps) { // Now playing shows what the watch does
                rt.watchSeen = watchVersion - watchOnlyBumps; // (but not the mic glow or the watch's ink)
                ++rt.version;
            }
            if (k == kCardButtons) {
                if (!c.open) {
                    ui.buttonsEdit = false;
                    ui.buttonsScroll = 0;
                }
                if (rt.watchSeen != watchVersion || panelsChanged) { // its tiles show what the watch's buttons do
                    rt.watchSeen = watchVersion;
                    ++rt.version;
                }
            }
            if (inkTick && wanted) {
                // The ink boil: only cards you can see. Held, riding the headset or flying back: in view.
                // Floating in the room: if in front of you. On the wrist: while the watch is shown.
                const bool headRiding = (k == kCardVoice && voiceHeadLocked) || k == kCardTalk || (k == kCardPopup && popHead && c.floating);
                const bool held = c.floating && rt.holder >= 0;
                const bool inView = !c.floating ? hudShown && hudAlpha > 0.05f : held || headRiding || inFront(c.pose);
                if (inView || CardReturning(k))
                    ++rt.version;
            }
            if (wanted) {
                if (c.floating && rt.holder >= 0 && rt.scaler < 0) {
                    // Held in one hand: it rides the controller, so SteamVR moves it in lockstep
                    // with your hand (no lag); the stick's push / pull updates it here. (Held in
                    // two, it's placed in the room each frame from both hands, below.)
                    vr::VROverlay()->SetOverlayWidthInMeters(rt.overlay, c.width);
                    vr::VROverlay()->SetOverlayTransformTrackedDeviceRelative(rt.overlay, rt.holderDevice, &rt.grabOffset);
                    cardAlpha(rt, 1.0f);
                    rt.headAs = 0;
                    rt.onHand = true;
                    rt.placedFloating = false;
                } else if (k == kCardVoice && voiceHeadLocked) { // opened by a look at the talking list: in its spot (and while it switches off)
                    static const vr::HmdMatrix34_t rel = HeadOffset(kVoiceLookSide, kVoiceLookUp, kTalkAhead);
                    placeOnHead(rt, 1, kVoiceLookWidth, rel);
                    rt.onHand = false;
                    rt.placedFloating = false;
                } else if (k == kCardTalk) { // who's talking: always riding the headset
                    static const vr::HmdMatrix34_t rel = HeadOffset(kTalkSide, kTalkUp, kTalkAhead);
                    placeOnHead(rt, 2, kTalkWidth, rel);
                    rt.onHand = false;
                    rt.placedFloating = false;
                } else if (k == kCardPopup && popHead && c.floating) {
                    // Eye mode, following the head: SteamVR keeps it on the headset, so it moves with you
                    // with no lag. (Placed in the room again if it stops following.)
                    const vr::HmdMatrix34_t rel = EyePopupOffset();
                    placeOnHead(rt, 3, c.width, rel);
                    rt.onHand = false;
                    rt.placedFloating = false;
                } else if (c.floating) {
                    const bool popping = CardPopping(k);
                    if (rt.moved || !rt.placedFloating || rt.onHand || popping) {
                        rt.onHand = false;
                        vr::HmdMatrix34_t pose;
                        std::memcpy(pose.m, c.pose, sizeof(c.pose));
                        float width = c.width;
                        if (popping) { // lifting off the watch: out past its spot and back (ease out, a little overshoot), with a small swell
                            const float s = static_cast<float>((media::SteadyNow() - g_cardPopAt[k]) / kPopTime);
                            const float c1 = 2.2f, c3 = c1 + 1, e = 1 + c3 * (s - 1) * (s - 1) * (s - 1) + c1 * (s - 1) * (s - 1);
                            for (int r = 0; r < 3; ++r)
                                pose.m[r][3] = rt.popFrom.m[r][3] + (c.pose[r][3] - rt.popFrom.m[r][3]) * e;
                            width *= 1.0f + 0.07f * std::sin(3.14159f * std::min(1.0f, s * 1.6f));
                        }
                        vr::VROverlay()->SetOverlayWidthInMeters(rt.overlay, width);
                        vr::VROverlay()->SetOverlayTransformAbsolute(rt.overlay, vr::TrackingUniverseStanding, &pose);
                        cardAlpha(rt, 1.0f);
                        rt.headAs = 0;
                        rt.placedFloating = true;
                        rt.moved = popping; // (popping: placed once more, exactly, when it ends)
                    }
                } else if (CardReturning(k) && ui.hudCards[0].w > 0 && returnHand(H)) {
                    // Flying back: from where it floated to its spot above the watch, following the
                    // hand. It's still drawn in the middle of its image (the floating layout), so
                    // aim that middle where the card's middle will be once it's on the wrist.
                    const float widthTo = ui.wrist.size / 100.0f * kStatsWidth / kHudWidth;
                    const float dropM = ui.cards[k].wristDrop * widthTo / kStatsWidth;
                    const vr::HmdMatrix34_t down = { { { 1, 0, 0, 0 }, { 0, 1, 0, -dropM }, { 0, 0, 1, 0 } } };
                    const vr::HmdMatrix34_t to = Mul(Mul(H, CardOverlayTransform(ui.wrist, k, ui.hudCards[0].y)), down);
                    const float s = static_cast<float>((media::SteadyNow() - g_cardReturnAt[k]) / kReturnTime);
                    // A small pull back first, then quickening into the watch (ease in, back);
                    // it turns to face the way it will sit over the whole flight (smooth).
                    const float c1 = 1.4f, move = (c1 + 1) * s * s * s - c1 * s * s;
                    const float turn = s * s * (3 - 2 * s);
                    const vr::HmdMatrix34_t pose = Blend(rt.returnFrom, to, turn, move);
                    vr::VROverlay()->SetOverlayWidthInMeters(rt.overlay, rt.returnWidth + (widthTo - rt.returnWidth) * turn);
                    vr::VROverlay()->SetOverlayTransformAbsolute(rt.overlay, vr::TrackingUniverseStanding, &pose);
                    cardAlpha(rt, 1.0f + (hudAlpha - 1.0f) * turn);
                    rt.headAs = 0;
                    rt.onHand = false;
                    rt.placedFloating = true; // (so it's placed on the wrist when it lands)
                } else {
                    // Just above the watch card: re-placed when the watch moves or resizes, every
                    // frame while it's being dragged (so it comes along), and when the watch's
                    // controller changes number (a reconnect: the watch follows it, so must this).
                    const vr::TrackedDeviceIndex_t hand = vr::VRSystem()->GetTrackedDeviceIndexForControllerRole(
                        ui.wrist.hand > 0.5f ? vr::TrackedControllerRole_RightHand : vr::TrackedControllerRole_LeftHand);
                    if (ui.hudCards[0].w > 0 && (ui.hudCards[0].y != rt.placedTop || rt.placedFor != ui.wristVersion || rt.placedFloating ||
                                                    rt.onHand || ui.wristGrabbed || hand != rt.placedHand)) {
                        if (hand != rt.placedHand && rt.placedHand != vr::k_unTrackedDeviceIndexInvalid)
                            Log("watch: card %d moves to controller %u (was %u)", k, hand, rt.placedHand);
                        rt.onHand = false;
                        rt.placedTop = ui.hudCards[0].y;
                        rt.placedFor = ui.wristVersion;
                        rt.placedFloating = false;
                        rt.placedHand = hand;
                        const vr::HmdMatrix34_t pose = CardOverlayTransform(ui.wrist, k, rt.placedTop);
                        vr::VROverlay()->SetOverlayWidthInMeters(rt.overlay, ui.wrist.size / 100.0f * kStatsWidth / kHudWidth);
                        vr::VROverlay()->SetOverlayTransformTrackedDeviceRelative(rt.overlay, hand, &pose);
                        rt.headAs = 0;
                    }
                    cardAlpha(rt, hudAlpha);
                }
            } else if (rt.shown) {
                rt.shown = false;
                vr::VROverlay()->HideOverlay(rt.overlay);
                rt.shownVersion = 0;
                rt.headAs = 0;
                rt.placedTop = -1;
                rt.placedHand = vr::k_unTrackedDeviceIndexInvalid;
                rt.holder = rt.scaler = -1;
                if (k == kCardStats || statsTile) {
                    probe.Reset(); // no history carried across a closed card
                    ui.perf = perf::Stats();
                }
            }
            if (wanted) // (a card floating in the room is only placed when it moves: this fades it for the viewfinder)
                cardAlpha(rt, rt.wantAlpha);
            cardDirty[k] = wanted && (rt.version != rt.shownVersion || !rt.shown);
        }
        auto submitCards = [&] {
            for (int k = 0; k < kCardCount; ++k) {
                if (!cardDirty[k])
                    continue;
                CardRuntime& rt = cardRt[k];
                vr::Texture_t t{ rt.texture.texture.Get(), vr::TextureType_DirectX, vr::ColorSpace_Auto };
                vr::VROverlay()->SetOverlayTexture(rt.overlay, &t);
                if (!rt.shown) { // after the first texture, so it never flashes empty
                    vr::VROverlay()->ShowOverlay(rt.overlay);
                    rt.shown = true;
                }
                rt.shownVersion = rt.version;
            }
        };
        ID3D11RenderTargetView* cardRtvs[kCardCount] = {};
        bool anyCardDirty = false;
        for (int k = 0; k < kCardCount; ++k) {
            cardRtvs[k] = cardDirty[k] ? cardRt[k].texture.rtv.Get() : nullptr;
            anyCardDirty |= cardDirty[k];
        }
        bool anyCardShown = false;
        for (const CardRuntime& rt : cardRt)
            anyCardShown |= rt.shown;

        // (Not while the watch is hidden or faded out: it's drawn once it fades back in, as the versions still differ.)
        const bool hudDirty = hud != vr::k_ulOverlayHandleInvalid && hudShown && hudAlpha != 0.0f && // (-1: not faded yet)
                              (addonHost.HudVersion() != hudShownVersion || ui.wristVersion != hudShownWrist || watchVersion != hudShownWatch);

        // (also while the panel is closed: the watch's mic button reads the settings and levels)
        const bool refreshed = link.Sync();
        slow.Done(SlowLog::Cards);
        if (!visible && drawnOnce) {
            wasVisible = false;
            if (hudDirty || anyCardDirty) { // only the wrist display / cards changed: draw just those
                io.DeltaTime = std::max(0.001f, std::chrono::duration<float>(now - last).count());
                last = now;
                RenderTo(context.Get(), nullptr, link, ui, hudDirty ? hudTexture.rtv.Get() : nullptr, false, cardRtvs);
                slow.Done(SlowLog::Draw);
                if (hudDirty)
                    submitHud();
                submitCards();
                slow.Drawn(context.Get());
                slow.Done(SlowLog::HandOver);
            }
            // Smooth while something can be grabbed, fades, can be pressed or dragged.
            const bool fast = PlayMoving() || camera.Busy(); // (the viewfinder follows the hands: faster than the display)
            const int ms = fast ? 4 : (hudShown && (dashboardOpen || ui.wrist.watch)) || anyCardShown || cameraBusy ? 11 : 50;
            if (fast)
                PanelSleep(ms);
            else
                Sleep(ms);
            slow.Slept(ms);
            continue;
        }
        if (hadInput)
            lastInput = now;
        const bool justOpened = !wasVisible; // (anything that changed while it was closed shows at once)
        wasVisible = visible;
        const bool recentInput = now - lastInput < std::chrono::milliseconds(300);
        // The panel's own texture is drawn and handed to SteamVR (which copies all 1400x900 of it) only
        // when the panel changed; the watch's and cards' changes (the ink boil alone is 8 a second) draw
        // just those. Its UI is still built whenever anything draws, so ImGui's state (popups, focus)
        // carries on. At least once a second for anything on it that changes by the clock.
        const bool panelDirty = recentInput || refreshed || soundsRedraw || alertsChanged || ImGui::IsAnyItemActive() || !drawnOnce ||
                                justOpened || g_panelAnimating || ui.wristVersion != panelWristSeen || now - panelDrawnAt > std::chrono::seconds(1);
        if (panelDirty)
            g_panelAnimating = false; // (set again while drawing, if it still moves)
        if (panelDirty || hudDirty || anyCardDirty) {
            drawnOnce = true;
            io.DeltaTime = std::max(0.001f, std::chrono::duration<float>(now - last).count());
            last = now;
            RenderTo(context.Get(), panelDirty ? panel.rtv.Get() : nullptr, link, ui, hudDirty ? hudTexture.rtv.Get() : nullptr, true, cardRtvs);
            slow.Done(SlowLog::Draw);
            if (hudDirty)
                submitHud();
            submitCards();
            slow.Drawn(context.Get());
        }
        if (panelDirty) {
            panelDrawnAt = now;
            panelWristSeen = ui.wristVersion;
            vr::Texture_t tex{ panel.texture.Get(), vr::TextureType_DirectX, vr::ColorSpace_Auto };
            const vr::EVROverlayError texErr = vr::VROverlay()->SetOverlayTexture(overlay, &tex);
            static vr::EVROverlayError lastTexErr = vr::VROverlayError_None; // (logged when it changes, not every frame)
            if (texErr != lastTexErr) {
                lastTexErr = texErr;
                Log("SetOverlayTexture: %s", vr::VROverlay()->GetOverlayErrorNameFromEnum(texErr));
            }
        }
        slow.Done(SlowLog::HandOver);
        const bool fast = PlayMoving() || camera.Busy();
        if (fast)
            PanelSleep(4);
        else
            Sleep(11);
        slow.Slept(fast ? 4 : 11);
    }

    camera.Shutdown();
    notify::Stop();
    link.Stop();
    ImGui_ImplDX11_Shutdown();
    ImGui::DestroyContext();
    vr::VR_Shutdown();
    return 0;
}

} // namespace panel
