// SteamVR mode: the dashboard tab, the wrist display and card overlays, pointers and input (RunOverlay).

#include "overlay.h"
#include "moves.h"
#include "desk.h"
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

float SecondsToPhotons()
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
bool ControllerTip(vr::TrackedDeviceIndex_t device, bool right, vr::HmdMatrix34_t* out)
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

// A spot riding the headset (side, up, ahead in meters), turned to face the eyes.
vr::HmdMatrix34_t HeadOffset(float side, float up, float ahead)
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
vr::HmdMatrix34_t EyePopupOffset()
{
    return HeadOffset(kEyePopSide, kEyePopUp, kEyePopAhead);
}

// What of the crop frame a spot on the photo card (its pixels) is on: 1 left, 2 right, 4 top, 8 bottom edge
// (two of them: a corner), 16 inside it (all of it moves), 0 nothing.
int CropGrab(const Ui::PhotoView& pv, float u, float v)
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

caption::Part DragCrop(caption::Part p, int grab, float dx, float dy)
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
    auto o = std::make_unique<Overlay>();
    if (!o->Init())
        return 1;
    o->Run();
    return 0;
}

// Connects to SteamVR and sets everything up: the dashboard tab, the watch and its cards, the add-ons and the
// rest. False if SteamVR or the graphics card can't be had.
bool Overlay::Init()
{
    g_cardFx = true;
    if (!InitVr(vr::VRApplication_Overlay, 60)) {
        Log("couldn't connect to SteamVR");
        return false;
    }
    Log("connected to SteamVR");

    if (!CreateDevice(&device, &context))
        return false;
    RaisePriority(device.Get());
    slow.Init(device.Get());

    const vr::EVROverlayError created = vr::VROverlay()->CreateDashboardOverlay(kOverlayKey, "FragmentsVR", &overlay, &thumbnail);
    Log("dashboard overlay: %s", vr::VROverlay()->GetOverlayErrorNameFromEnum(created));
    EnsurePlaySpace();
    if (created != vr::VROverlayError_None)
        return false;
    vr::VROverlay()->SetOverlayWidthInMeters(overlay, 2.6f);
    vr::VROverlay()->SetOverlayInputMethod(overlay, vr::VROverlayInputMethod_Mouse);
    const vr::HmdVector2_t scale = { { static_cast<float>(kPanelWidth), static_cast<float>(kPanelHeight) } };
    vr::VROverlay()->SetOverlayMouseScale(overlay, &scale);
    vr::VROverlay()->SetOverlayFlag(overlay, vr::VROverlayFlags_SendVRSmoothScrollEvents, true);
    vr::VROverlay()->SetOverlayFromFile(thumbnail, (ExeDir() / "fvr_settings_icon.png").string().c_str());

    if (!panel.Create(device.Get()))
        return false;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    SetupStyle(26.0f);
    ImGui_ImplDX11_Init(device.Get(), context.Get());
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(kPanelWidth), static_cast<float>(kPanelHeight));
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    io.ConfigInputTrickleEventQueue = false; // we draw on demand: take a whole input burst per frame
    LoadLogo(device.Get(), ui);

    // Add-ons and their wrist display: a small overlay on the left controller, like a watch.
    addonHost.SetLogger([](const std::string& line) { Log("%s", line.c_str()); });
    addonHost.SetDevices(ReadDevices); // fvr.devices()
    addonHost.Start(ExeDir() / "addons");
    ui.addons = &addonHost;
    ui.wrist = LoadWrist(addonHost.Folder());
    // Notifications: Windows and apps, collected on their own threads (alerts.h).
    alertStore.Start(addonHost.Folder());
    ui.alerts = &alertStore;
    discordVoice.Start(); // (idle until a Discord app is set up: see discord_voice.h)
    ui.discord = &discordVoice;
    // Play space tools (space drag, gravity, floor, saved spots) and the body-tracking view.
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
    hudTexture.Create(device.Get(), kHudWidth, kHudHeight);
    vr::VROverlay()->CreateOverlay(kHudKey, "FragmentsVR add-ons", &hud);
    wristFileTime = std::filesystem::last_write_time(addonHost.Folder() / "wrist.ini", ec);
    // The watch: what's playing (its own thread), the time, batteries.
    player.log = [](const std::string& line) { Log("%s", line.c_str()); };
    player.Start();
    ui.player = &player;
    // The soundboard: sounds into the Steam mic, from the watch's soundboard card.
    board.Start();
    ui.board = &board;
    // The frame gesture: both hands held up like a camera frame takes a picture.
    if (!camera.Init(device.Get(), context.Get()))
        Log("photo: couldn't set up the viewfinder");
    ui.youtube = &youtube;
    lyricsFetch.log = [](const std::string& line) { Log("%s", line.c_str()); };
    sessionStart = SteamVrStartTime();
    for (int k = 0; k < kCardCount; ++k) {
        cardRt[k].texture.Create(device.Get(), CardW(k), CardH(k));
        vr::VROverlay()->CreateOverlay(kCardKeys[k], k == kCardStats ? "FragmentsVR performance" : k == kCardMedia ? "FragmentsVR now playing" : k == kCardSound ? "FragmentsVR soundboard" : k == kCardFiles ? "FragmentsVR files" : k == kCardKeyboard ? "FragmentsVR keyboard" : k == kCardPhoto ? "FragmentsVR photo" : k == kCardPopup ? "FragmentsVR notification" : k == kCardAlerts ? "FragmentsVR notifications" : k == kCardVoice ? "FragmentsVR voice" : k == kCardTalk ? "FragmentsVR talking" : k == kCardButtons ? "FragmentsVR buttons" : k == kCardWindows ? "FragmentsVR windows" : "FragmentsVR people", &cardRt[k].overlay);
    }
    ui.watchLevel = static_cast<float>(ui.wrist.watchSize);
    moves.Start(device.Get(), ui);
    desk.Start(device.Get(), context.Get(), true);
    ui.desk = &desk;
    gpuLog.Start(Log);

    link.Start();
    // Problems nobody in VR can see (the only headset can't connect): a Windows notification.
    notify::Start();
    return true;
}

bool Overlay::PlayMoving()
{
    return playEngine.Dragging() || playEngine.Spinning();
}

void Overlay::SaveWristFile()
{
    SaveWrist(addonHost.Folder(), ui.wrist);
    wristFileTime = std::filesystem::last_write_time(addonHost.Folder() / "wrist.ini", ec);
}

void Overlay::SubmitHud()
{
    vr::Texture_t t{ hudTexture.texture.Get(), vr::TextureType_DirectX, vr::ColorSpace_Auto };
    vr::VROverlay()->SetOverlayTexture(hud, &t);
    hudShownVersion = addonHost.HudVersion();
    hudShownWrist = ui.wristVersion;
    hudShownWatch = watchVersion;
}

void Overlay::Run()
{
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
        if (!PollEvents())
            break;
        StartTurn();
        PlaySpace();
        SoundsAndWatch();
        PlaceWatch();
        UpdateCards();
        Pointers();
        ShowAndDraw();
    }

    ui.keyboard.Close(); // (it may be typing into one of them)
    desk.Stop();
    ui.desk = nullptr;
    camera.Shutdown();
    notify::Stop();
    link.Stop();
    ImGui_ImplDX11_Shutdown();
    ImGui::DestroyContext();
    vr::VR_Shutdown();
}

// SteamVR's events and the dashboard tab's mouse; false once SteamVR quits.
bool Overlay::PollEvents()
{
    ImGuiIO& io = ImGui::GetIO();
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
    hadInput = false;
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
    return running;
}

// What this turn of the loop goes by: the time, whether the tab shows, the add-ons, the driver's input.
void Overlay::StartTurn()
{
    visible = vr::VROverlay()->IsOverlayVisible(overlay) || vr::VROverlay()->IsActiveDashboardOverlay(overlay);
    now = std::chrono::steady_clock::now();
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
    alertsChanged = alertStore.Update(); // (the tab's list and the bell's dot)
    dashboardOpen = vr::VROverlay()->IsDashboardVisible();
    adjusting = dashboardOpen && visible && ui.page == watchPage;
    // Our driver's controller input (grips, triggers, buttons, driver-space poses, gaze): asked for
    // ONCE per loop and read by the play space, the watch grab and the pointers below (each ask is
    // a blocking round trip through vrserver).
    std::memset(gripsReply, 0, sizeof(gripsReply)); // (the gaze comes last: the whole reply is ~280 characters)
    if (vr::IVRDebug* debug = vr::VRDebug())
        debug->DriverDebugRequest(vr::k_unTrackedDeviceIndex_Hmd, "grips", gripsReply, sizeof(gripsReply));
    slow.Done(SlowLog::Driver);
    headNow = {}; // the head (standing), for "is this card in view" below
    headNowValid = false;
}

void Overlay::PlaySpace()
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

void Overlay::SoundsAndWatch()
{
    // The soundboard's sounds and what's playing (the watch's card and the Audio page).
    soundsRedraw = false; // the panel's Audio page / Add sounds browser shows them too
    if (board.Version() != soundsSeen) {
        soundsSeen = board.Version();
        ui.sounds = board.List();
        ui.soundState = board.State();
        ++cardRt[kCardSound].version;
        soundsRedraw = true;
    } else if (ui.soundState.index >= 0 || ui.soundState.previewIndex >= 0 || !ui.soundState.file.empty()) {
        // The playing pad's progress bar, a preview's ring: redrawn when what's drawn moves (500 steps is finer than
        // any bar is wide), not every turn (a paused pad never moves; a long one moves a step every few turns).
        sb::PlayState s = board.State();
        const sb::PlayState& was = ui.soundState;
        auto step = [](float p) { return static_cast<int>(p * 500); };
        const bool moved = s.index != was.index || s.paused != was.paused || s.previewIndex != was.previewIndex || s.file != was.file ||
                           s.fileLoading != was.fileLoading || step(s.progress) != step(was.progress) ||
                           step(s.previewProgress) != step(was.previewProgress) || step(s.fileProgress) != step(was.fileProgress);
        ui.soundState = std::move(s);
        if (moved) {
            ++cardRt[kCardSound].version;
            soundsRedraw = visible && (ui.page == audioPage || ui.page == soundboardPage);
        }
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
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    const uint64_t second = ((uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime) / 10000000;
    if (ui.wrist.watch) {
        if (second != clockSecond) { // (formatting the time and date: once a second, not every turn)
            clockSecond = second;
            std::string time, date;
            FormatClock(&time, &date);
            std::string session = SessionLength(sessionStart);
            if (time != ui.watch.time || date != ui.watch.date || session != ui.watch.session) {
                ui.watch.time = time;
                ui.watch.date = date;
                SYSTEMTIME local;
                GetLocalTime(&local);
                ui.watch.hour = local.wHour + local.wMinute / 60.0f;
                ui.watch.session = std::move(session);
                ++watchVersion;
            }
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
            const bool shown = ui.watchLevel > 1.2f || ui.wrist.cards[kCardMedia].open; // (the words are)
            const bool words = shown && ui.wrist.lyrics && ui.watch.lyrics && ui.watch.lyrics->found && lyrics::HasWordTimings(*ui.watch.lyrics);
            const int line = shown && ui.wrist.lyrics && ui.watch.lyrics && ui.watch.lyrics->found ? lyrics::LineAt(*ui.watch.lyrics, pos + 0.25) : -1;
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
}

// The watch follows its hand; grabbed with the other hand while the SteamVR menu is open.
void Overlay::PlaceWatch()
{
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
            const WristSettings::Card filesCard = ui.wrist.cards[kCardFiles], keysCard = ui.wrist.cards[kCardKeyboard], photoCard = ui.wrist.cards[kCardPhoto], popupCard = ui.wrist.cards[kCardPopup], alertsCard = ui.wrist.cards[kCardAlerts], buttonsCard = ui.wrist.cards[kCardButtons], windowsCard = ui.wrist.cards[kCardWindows]; // (not from the file: open while in use)
            ui.wrist = LoadWrist(addonHost.Folder());
            ui.wrist.cards[kCardFiles] = filesCard;
            ui.wrist.cards[kCardKeyboard] = keysCard;
            ui.wrist.cards[kCardPhoto] = photoCard;
            ui.wrist.cards[kCardPopup] = popupCard;
            ui.wrist.cards[kCardAlerts] = alertsCard;
            ui.wrist.cards[kCardButtons] = buttonsCard;
            ui.wrist.cards[kCardWindows] = windowsCard;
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
            vr::VROverlay()->SetOverlayWidthInMeters(hud, WatchWidth(ui.wrist));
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
}

// A card appearing in front of you: straight ahead (by where you face, not your head's
// tilt), 70 cm away and 25 cm below your eyes so it's out of your line of sight, upright
// and turned to face you; `side` metres to the right. (A card you last sent to the
// wrist opens there instead: that's remembered.)
void Overlay::PlaceInFront(int card, float side)
{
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
    const float dist = card == kCardPopup && popEyes ? kEyePopAhead : card == kCardFiles || card == kCardPhoto || card == kCardPopup || card == kCardWindows ? 0.85f : card == kCardAlerts ? 0.75f : 0.7f;
    // (Eye mode: the pop-up waits up at the top left instead, a little above eye level, where a glance
    // doesn't land on it by accident: see kEyePopSide.)
    const float below = card == kCardFiles || card == kCardPhoto || card == kCardWindows ? 0.12f : card == kCardPopup ? (popEyes ? -kEyePopUp : 0.36f) : card == kCardAlerts ? 0.15f : 0.25f;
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
    c.width = card == kCardFiles || card == kCardPhoto || card == kCardWindows ? 0.8f : card == kCardPopup ? (popEyes ? kEyePopWidth : 0.62f) : card == kCardAlerts ? 0.62f : card == kCardVoice ? 0.34f : 0.42f;
    c.floating = true;
    cardRt[card].moved = true;
    if (card != kCardPopup) // (a pop-up's place isn't worth a write)
        SaveWristFile();
}

// A card placed by another: `down` metres lower and `toward` metres closer to you, the same
// size per pixel, turned to face your eyes. PlaceBelow: just under it (the keyboard under
// what it types into), 15 cm toward you (closer = easier to aim at small keys).
void Overlay::PlaceUnder(int card, const float (*pose_)[4], float mPerPx, float down, float toward)
{
    const float px = pose_[0][3] - pose_[0][1] * down + pose_[0][2] * toward;
    const float py = pose_[1][3] - pose_[1][1] * down + pose_[1][2] * toward;
    const float pz = pose_[2][3] - pose_[2][1] * down + pose_[2][2] * toward;
    WristSettings::Card& c = ui.wrist.cards[card];
    std::memcpy(c.pose, pose_, sizeof(c.pose));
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
    SaveWristFile();
}

void Overlay::PlaceBy(int card, int above, float down, float toward)
{
    PlaceUnder(card, ui.wrist.cards[above].pose, ui.wrist.cards[above].width / CardW(above), down, toward);
}

void Overlay::PlaceBelow(int card, int above)
{
    const float mPerPx = ui.wrist.cards[above].width / CardW(above);
    PlaceBy(card, above, (CardH(above) * 0.5f + CardH(card) * 0.5f - 34.0f) * mPerPx, 0.15f); // (the textures' see-through margins overlap)
}

// The Files card: opened in front of you by whoever needs a file (the soundboard's "+" pad
// and the Audio page's Add sounds); closing it tells them; its folder listed as needed.
void Overlay::OpenFiles(files::Request request, const char* why)
{
    ui.files.Open(std::move(request));
    PlaceInFront(kCardFiles, 0.0f);
    g_cardCloseAt[kCardFiles] = 0;
    ui.wrist.cards[kCardFiles].open = true;
    ++cardRt[kCardFiles].version;
    Log("files: opened %s", why);
}

void Overlay::UpdateCards()
{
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
            PlaceInFront(card, slot == 0 ? 0.0f : slot == 1 ? 0.45f : -0.45f);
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
                SaveWristFile();
        }
    }
    if (ui.soundFilesWanted) {
        ui.soundFilesWanted = false;
        OpenFiles(SoundFilesRequest(ui), "for the soundboard");
    }
    if (!ui.folderForAddon.empty()) { // an add-on's folder setting
        OpenFiles(AddonFolderRequest(ui, ui.folderForAddon, ui.folderForSetting), "to pick an add-on's folder");
        ui.folderForAddon.clear();
    }
    if (ui.photoFilesWanted) { // the Viewfinder card's "Open folder"
        ui.photoFilesWanted = false;
        OpenFiles(PhotoFilesRequest(ui), "on the photos");
    }
    if (ui.crashFilesWanted) { // the Debug page's "Show in file browser"
        ui.crashFilesWanted = false;
        OpenFiles(CrashFilesRequest(ui), "on the crash reports");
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
        kr.enter = [this] {
            ui.files.Search();
            ui.keyboard.Close(); // (out of the way of the results)
        };
        kr.closed = [this] { ui.files.typing = false; };
        const bool wasOpen = ui.wrist.cards[kCardKeyboard].open && !CardClosing(kCardKeyboard);
        ui.keyboard.Open(std::move(kr));
        ui.files.typing = true;
        if (!wasOpen) {
            PlaceBelow(kCardKeyboard, kCardFiles);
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
                PlaceBy(kCardPhoto, kCardFiles, -0.08f, 0.2f);
            else
                PlaceInFront(kCardPhoto, 0.0f);
            if (lost) {
                pc.width = width;
                SaveWristFile();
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
            kr.enter = [this] { captionMake = !ui.photoView.words.Text().empty(); };
            kr.closed = [this] { ui.photoView.captioning = false; };
            const bool wasOpen = ui.wrist.cards[kCardKeyboard].open && !CardClosing(kCardKeyboard);
            ui.keyboard.Open(std::move(kr));
            pv.captioning = true;
            PlaceBelow(kCardKeyboard, kCardPhoto);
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
            PlaceInFront(kCardAlerts, 0.0f);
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
}

// The cards shown, placed and faded; then whatever changed is drawn and handed to SteamVR, and the loop sleeps.
void Overlay::ShowAndDraw()
{
    ImGuiIO& io = ImGui::GetIO();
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
    auto cardAlpha = [this](CardRuntime& rt, float a) {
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
        ++watchMotionBumps;
    }
    bool inkTick = false;
    if (inkFrame != g_inkFrame) {
        g_inkFrame = inkFrame;
        inkTick = true;
        if (hudShown && hudAlpha > 0.05f) {
            ++watchVersion;
            ++watchOnlyBumps;
            ++watchMotionBumps;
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
    // The frame rate and the rest, while anything shows them: the Stats card, its tile on the Buttons card, its button on the
    // watch (which redraws often enough by itself).
    const bool watchSeen = hudShown && hudAlpha > 0.05f;
    const bool perfWanted = ui.wrist.cards[kCardStats].open || (watchSeen && (ui.wrist.cards[kCardButtons].open || ui.watchButtons[kWatchStats].z > 0));
    if (perfWas && !perfWanted)
        probe.Reset(); // no history carried across a gap
    perfWas = perfWanted;
    const bool perfNew = perfWanted && probe.Update();
    if (perfNew) {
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
    }
    for (int k = 0; k < kCardCount; ++k) {
        CardRuntime& rt = cardRt[k];
        const WristSettings::Card& c = ui.wrist.cards[k];
        if (rt.overlay == vr::k_ulOverlayHandleInvalid)
            continue;
        const bool wanted = (ui.wrist.watch || IsFreeCard(k)) && (c.open || CardClosing(k)) && (c.floating || (hudShown && hudAlpha > 0.05f));
        if (perfNew && wanted && (k == kCardStats || k == kCardButtons))
            ++rt.version;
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
            // Its tiles show what the watch's buttons do (the mic bars too), but not the watch merely moving: that redrew it
            // every frame while a watch button lifted, and on every ink tick even when the card was out of sight.
            if (rt.watchSeen != watchVersion - watchMotionBumps || panelsChanged) {
                rt.watchSeen = watchVersion - watchMotionBumps;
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
                // Over the watch where letting go puts it away: a little smaller and fainter (eased over 0.12 s).
                const float zs = std::clamp(static_cast<float>((media::SteadyNow() - rt.zoneAt) / 0.12), 0.0f, 1.0f);
                const float zIn = rt.inZone ? 1 - (1 - zs) * (1 - zs) : (rt.zoneAt > 0 ? (1 - zs) * (1 - zs) : 0.0f);
                vr::VROverlay()->SetOverlayWidthInMeters(rt.overlay, c.width * (1 - 0.12f * zIn));
                vr::VROverlay()->SetOverlayTransformTrackedDeviceRelative(rt.overlay, rt.holderDevice, &rt.grabOffset);
                cardAlpha(rt, 1.0f - 0.25f * zIn);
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
                const float widthTo = WatchWidth(ui.wrist) * kStatsWidth / kHudWidth;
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
                    vr::VROverlay()->SetOverlayWidthInMeters(rt.overlay, WatchWidth(ui.wrist) * kStatsWidth / kHudWidth);
                    vr::VROverlay()->SetOverlayTransformTrackedDeviceRelative(rt.overlay, hand, &pose);
                    rt.headAs = 0;
                }
                cardAlpha(rt, hudAlpha);
            }
        } else if (rt.shown && rt.takenAt > 0 && media::SteadyNow() - rt.takenAt < kTakenTime) {
            // Taken back by the watch: it shrinks toward its middle and fades, where the button flying home starts from
            // (2026-12-20; it used to vanish in one frame). Its last picture stays: nothing is redrawn.
            const float s = static_cast<float>((media::SteadyNow() - rt.takenAt) / kTakenTime), e = 1 - (1 - s) * (1 - s);
            vr::VROverlay()->SetOverlayWidthInMeters(rt.overlay, rt.takenWidth * (1 - 0.78f * e));
            vr::VROverlay()->SetOverlayTransformAbsolute(rt.overlay, vr::TrackingUniverseStanding, &rt.takenFrom);
            cardAlpha(rt, 1 - e);
            rt.placedFloating = true; // (placed afresh next time it opens)
        } else if (rt.shown) {
            rt.takenAt = 0;
            rt.shown = false;
            vr::VROverlay()->HideOverlay(rt.overlay);
            rt.shownVersion = 0;
            rt.headAs = 0;
            rt.placedTop = -1;
            rt.placedHand = vr::k_unTrackedDeviceIndexInvalid;
            rt.holder = rt.scaler = -1;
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
    ID3D11RenderTargetView* const pullRtv = moves.Target(ui);
    anyCardDirty |= pullRtv != nullptr; // (drawn every frame while it's in the air)
    auto submitPull = [&] { moves.Submit(ui, camera.Others()); };
    if (!pullRtv)
        submitPull(); // (gone: hidden)
    ui.extras = desk.Draws(); // the bar under a window, a minimized one's card
    anyCardDirty |= !ui.extras.empty();
    bool anyCardShown = desk.Busy();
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
            RenderTo(context.Get(), nullptr, link, ui, hudDirty ? hudTexture.rtv.Get() : nullptr, false, cardRtvs, pullRtv);
            slow.Done(SlowLog::Draw);
            if (hudDirty)
                SubmitHud();
            submitCards();
            if (pullRtv)
                submitPull();
            desk.Submit();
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
        return;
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
    const bool panelDirty = recentInput || refreshed || (link.levelsChanged && ui.page == audioPage) || soundsRedraw || alertsChanged || ImGui::IsAnyItemActive() || !drawnOnce ||
                            justOpened || g_panelAnimating || ui.wristVersion != panelWristSeen || now - panelDrawnAt > std::chrono::seconds(1);
    if (panelDirty)
        g_panelAnimating = false; // (set again while drawing, if it still moves)
    if (panelDirty || hudDirty || anyCardDirty) {
        drawnOnce = true;
        io.DeltaTime = std::max(0.001f, std::chrono::duration<float>(now - last).count());
        last = now;
        RenderTo(context.Get(), panelDirty ? panel.rtv.Get() : nullptr, link, ui, hudDirty ? hudTexture.rtv.Get() : nullptr, true, cardRtvs, pullRtv);
        slow.Done(SlowLog::Draw);
        if (hudDirty)
            SubmitHud();
        submitCards();
        if (pullRtv)
            submitPull();
        desk.Submit();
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

} // namespace panel
