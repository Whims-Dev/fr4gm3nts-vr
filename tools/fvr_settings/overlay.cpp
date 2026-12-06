// SteamVR mode: the dashboard tab, the wrist display and card overlays, pointers and input (RunOverlay).

#include "panel.h"
#include "notify.h"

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

std::string Utf8String(const wchar_t* w)
{
    char buf[256];
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, buf, sizeof(buf), nullptr, nullptr);
    return n > 0 ? std::string(buf, n - 1) : std::string();
}

// Now, the way Windows is set to show it: "21:55" (or "9:55 PM"), "29/11/2026 Sunday".
static void FormatClock(std::string* time, std::string* date)
{
    wchar_t t[64] = {}, d[64] = {}, day[32] = {};
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, nullptr, nullptr, t, 64);
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, nullptr, nullptr, d, 64, nullptr);
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, nullptr, L"dddd", day, 32, nullptr);
    *time = Utf8String(t);
    *date = Utf8String(d) + " " + Utf8String(day);
}

// How far ahead the frame being made now will be on screen (the usual OpenVR estimate:
// the rest of this frame plus the display's own delay).
static float SecondsToPhotons()
{
    vr::IVRSystem* sys = vr::VRSystem();
    if (!sys)
        return 0.0f;
    float sinceVsync = 0;
    uint64_t frame = 0;
    if (!sys->GetTimeSinceLastVsync(&sinceVsync, &frame))
        return 0.0f;
    const float hz = sys->GetFloatTrackedDeviceProperty(vr::k_unTrackedDeviceIndex_Hmd, vr::Prop_DisplayFrequency_Float);
    const float toPhotons = sys->GetFloatTrackedDeviceProperty(vr::k_unTrackedDeviceIndex_Hmd, vr::Prop_SecondsFromVsyncToPhotons_Float);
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
    addonHost.Start(ExeDir() / "addons");
    ui.addons = &addonHost;
    ui.wrist = LoadWrist(addonHost.Folder());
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
    // Lyrics (Watch page switch, off by default): its thread only starts once they're wanted.
    lyrics::Fetcher lyricsFetch;
    lyricsFetch.log = [](const std::string& line) { Log("%s", line.c_str()); };
    bool lyricsStarted = false;
    uint64_t lyricsSeen = 0;
    long long mediaTick = -1; // the playing song's second + lyric line last drawn
    uint64_t mediaSeen = 0, watchVersion = 1, hudShownWatch = 0;
    const uint64_t sessionStart = SteamVrStartTime(); // the watch's "in VR" timer counts from here
    // The watch's cards (performance, people): each its own overlay and texture, above the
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
        float scaleStartDist = 0, scaleStartWidth = 0;
    } cardRt[kCardCount];
    for (int k = 0; k < kCardCount; ++k) {
        cardRt[k].texture.Create(device.Get(), kStatsWidth, kStatsHeight);
        vr::VROverlay()->CreateOverlay(kCardKeys[k], k == kCardStats ? "FragmentsVR performance" : k == kCardMedia ? "FragmentsVR now playing" : "FragmentsVR people", &cardRt[k].overlay);
    }
    perf::Probe probe;
    uint64_t addonPanelSeen = 0;                     // add-on panel content, as last drawn
    struct { const addons::Addon* addon = nullptr; std::string id; } slotWas[kPanelSlots]; // to notice a panel opening
    bool addonClosePending[kPanelSlots] = {}; // closed from the watch: tell the add-on once the turn-off has played
    auto lastBatteryPoll = std::chrono::steady_clock::now() - std::chrono::seconds(10);
    float hudAlpha = -1; // faded in while you look at it (lookToShow)
    bool triggerWasDown[2] = {}, gripWasDownHand[2] = {};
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
    while (running) {
        vr::VREvent_t ev;
        while (vr::VRSystem()->PollNextEvent(&ev, sizeof(ev))) {
            if (ev.eventType == vr::VREvent_Quit) {
                vr::VRSystem()->AcknowledgeQuit_Exiting();
                running = false;
            }
        }
        if (std::chrono::steady_clock::now() - lastNotice > std::chrono::seconds(2)) {
            lastNotice = std::chrono::steady_clock::now();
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
                io.AddMouseWheelEvent(ev.data.scroll.xdelta, ev.data.scroll.ydelta);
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

        addonHost.Update();
        const bool dashboardOpen = vr::VROverlay()->IsDashboardVisible();
        const bool adjusting = dashboardOpen && visible && ui.page == watchPage;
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
                float sinceVsync = 0;
                vr::ETrackedPropertyError pe = vr::TrackedProp_Success;
                const float hz = sys->GetFloatTrackedDeviceProperty(vr::k_unTrackedDeviceIndex_Hmd, vr::Prop_DisplayFrequency_Float, &pe);
                const float toPhotons = sys->GetFloatTrackedDeviceProperty(vr::k_unTrackedDeviceIndex_Hmd, vr::Prop_SecondsFromVsyncToPhotons_Float, &pe);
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
            char reply[512] = {};
            if (vr::IVRDebug* debug = vr::VRDebug())
                debug->DriverDebugRequest(vr::k_unTrackedDeviceIndex_Hmd, "grips", reply, sizeof(reply));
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
                ui.wrist = LoadWrist(addonHost.Folder());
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
            char reply[256] = {};
            if (vr::IVRDebug* debug = vr::VRDebug())
                debug->DriverDebugRequest(vr::k_unTrackedDeviceIndex_Hmd, "grips", reply, sizeof(reply));
            float grips[2] = {};
            std::sscanf(reply, "%f %f", &grips[0], &grips[1]);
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
            const float dist = 0.7f, below = 0.25f;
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
            c.width = 0.42f;
            c.floating = true;
            cardRt[card].moved = true;
            saveWrist();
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
            if (opened && !ui.wrist.cards[card].floating && ui.wrist.cards[kCardStats].open && !ui.wrist.cards[kCardStats].floating) {
                ui.wrist.cards[kCardStats].open = false;
                saveWrist();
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
            const vr::TrackedDeviceIndex_t wearer = handDev[wearHand];
            const vr::HmdMatrix34_t H = valid(wearer) ? poses[wearer].mDeviceToAbsoluteTracking : vr::HmdMatrix34_t{};
            bool anyFloating = false;
            for (int k = 0; k < kCardCount; ++k)
                anyFloating |= ui.wrist.watch && ui.wrist.cards[k].open && ui.wrist.cards[k].floating;

            // Controller input from our driver, only while something here can use it.
            float in[8] = {};
            unsigned buttons[2] = {};
            if (hudShown || anyFloating) {
                char reply[256] = {};
                if (vr::IVRDebug* debug = vr::VRDebug())
                    debug->DriverDebugRequest(vr::k_unTrackedDeviceIndex_Hmd, "grips", reply, sizeof(reply));
                std::sscanf(reply, "%f %f %f %f %f %f %f %f %u %u", &in[0], &in[1], &in[2], &in[3], &in[4], &in[5], &in[6], &in[7], &buttons[0],
                    &buttons[1]);
            }
            const float grip[2] = { in[0], in[1] }, trigger[2] = { in[2], in[3] }, stickY[2] = { in[5], in[7] };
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
                const float before = hudAlpha;
                hudAlpha = hudAlpha < 0 ? target : target > hudAlpha ? std::min(target, hudAlpha + dt * 6.0f) : std::max(target, hudAlpha - dt * 4.0f);
                if (std::fabs(hudAlpha - before) > 0.001f)
                    vr::VROverlay()->SetOverlayAlpha(hud, hudAlpha);
            }
            const float dt = std::min(0.1f, std::chrono::duration<float>(now - lastFade).count());
            lastFade = now;

            // What can be pointed at: [0] the wrist display, [1 + k] card k.
            struct Target
            {
                bool on = false;
                vr::HmdMatrix34_t world{};
                float widthM = 0, texW = 0, texH = 0, range = 0;
                int onlyHand = -1; // the hand not wearing the watch, for things on the wrist
            } targets[1 + kCardCount];
            targets[0] = { hudShown && valid(wearer) && hudAlpha > 0.5f, Mul(H, HudOverlayTransform(ui.wrist)), ui.wrist.size / 100.0f,
                static_cast<float>(kHudWidth), static_cast<float>(kHudHeight), kPointerRange, 1 - wearHand };
            for (int k = 0; k < kCardCount; ++k) {
                const WristSettings::Card& c = ui.wrist.cards[k];
                Target& t = targets[1 + k];
                if (!cardRt[k].shown || !c.open || !ui.wrist.watch)
                    continue;
                t.texW = static_cast<float>(kStatsWidth);
                t.texH = static_cast<float>(kStatsHeight);
                if (c.floating) {
                    t.on = true;
                    std::memcpy(t.world.m, c.pose, sizeof(c.pose));
                    t.widthM = c.width;
                    t.range = kFloatRange;
                } else {
                    t.on = valid(wearer) && hudAlpha > 0.5f && cardRt[k].placedTop >= 0;
                    t.world = Mul(H, StatsOverlayTransform(ui.wrist, cardRt[k].placedTop));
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
                    if (!(o[2] > -0.03f && d[2] < -0.05f))
                        continue; // behind it, or not aiming at it
                    const float t = -o[2] / d[2];
                    const float heightM = tg.widthM * tg.texH / tg.texW;
                    const float u = ((o[0] + d[0] * t) / tg.widthM + 0.5f) * tg.texW, v = (0.5f - (o[1] + d[1] * t) / heightM) * tg.texH;
                    // Only over a card itself (the rest of the image is see-through): the
                    // watch's / add-ons' cards on the wrist display, or this card.
                    auto over = [&](const ImVec4& r) { return r.z > r.x && u > r.x && u < r.z && v > r.y && v < r.w; };
                    const bool inside = i > 0 ? over(ui.cards[i - 1].rect) : over(ui.hudCards[0]) || over(ui.hudCards[1]);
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
                    int mhover = -1; // the Now playing card's media buttons / bar
                    for (int b = 0; on && hover < 0 && k == kCardMedia && b < kWatchButtons; ++b)
                        if (inButton(view.media[b], u, v, 5))
                            mhover = b;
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
                static const char* const kNames[] = { "previous", "play/pause", "next", "performance", "progress bar", "now playing card" };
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

            // Trigger presses: each hand acts on what its own laser is on. While it's on one
            // of our buttons, games don't see that trigger (no shooting while changing songs).
            for (int h = 0; h < 2; ++h) {
                const bool pulled = trigger[h] > 0.7f && !triggerWasDown[h];
                triggerWasDown[h] = trigger[h] > 0.7f || (triggerWasDown[h] && trigger[h] > 0.3f);
                const int i = hit[h].target;
                const int button = handButton[h];
                const bool onAddonButton = handAddon[h] >= 0;
                if (i < 0 || (button < 0 && !onAddonButton && handMedia[h] < 0))
                    continue;
                driver(h ? "hold 1 2" : "hold 0 2");
                if (!pulled)
                    continue;
                buzz(h);
                if (onAddonButton) { // the add-on's own button: its on_button(id) runs
                    const Ui::AddonButton b = ui.addonButtons[handAddon[h]];
                    Log("watch: pressed %s's \"%s\"", b.addon->fileName.c_str(), b.id.c_str());
                    addonHost.PressButton(*b.addon, b.id);
                    ui.addonPress = handAddon[h];
                    pressedAt = now;
                    ++watchVersion;
                    redrawPanels();
                } else if (handMedia[h] >= 0) { // on the Now playing card
                    Ui::CardView& view = ui.cards[kCardMedia];
                    pressMedia(handMedia[h], view.media[kWatchSeek], hit[h].u);
                    view.mediaPress = handMedia[h];
                    cardPressedAt = now;
                } else if (i == 0) {
                    if (button == 3) {
                        Log("watch: pressed performance");
                        openCard(kCardStats, !ui.wrist.cards[kCardStats].open);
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
                    } else {
                        pressMedia(button, ui.watchButtons[kWatchSeek], hit[h].u);
                    }
                    ui.watchPress = button;
                    pressedAt = now;
                    ++watchVersion;
                } else {
                    const int k = i - 1;
                    WristSettings::Card& c = ui.wrist.cards[k];
                    Log("watch: %s card: %s", k == kCardStats ? "performance" : k == kCardMedia ? "now playing" : "add-on",
                        button == 1 ? "closed" : c.floating ? "back on the wrist" : "popped out");
                    if (button == 1) {
                        openCard(k, false);
                    } else if (!c.floating) { // pop out: stays exactly where it is, now in the room
                        // Floating cards are drawn in the middle of their image, not at its
                        // bottom: move the overlay down by that much so the card stays put.
                        const ImVec4& r = ui.cards[k].rect;
                        const float shiftM = ((r.y + r.w) * 0.5f - kStatsHeight * 0.5f) * targets[i].widthM / kStatsWidth;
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

            // Pointing at an add-on panel that has more lines than fit: the stick scrolls it
            // (and games don't see that stick meanwhile).
            for (int h = 0; h < 2; ++h) {
                const int card = hit[h].target - 1, slot = card - kCardAddon;
                if (!IsAddonCard(card) || !ui.wrist.cards[card].open || ui.addonScrollMax[slot] <= 0 || cardRt[card].holder == h || grip[h] > 0.4f)
                    continue;
                driver(h ? "hold 1 1" : "hold 0 1");
                const float s = std::fabs(stickY[h]) > 0.15f ? stickY[h] : 0.0f;
                if (s != 0.0f) {
                    const float before = ui.addonScroll[slot];
                    ui.addonScroll[slot] = std::clamp(ui.addonScroll[slot] - s * 520.0f * dt, 0.0f, ui.addonScrollMax[slot]); // stick up = earlier lines
                    if (ui.addonScroll[slot] != before)
                        ++cardRt[card].version;
                }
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
        if (inkFrame != g_inkFrame) {
            g_inkFrame = inkFrame;
            if (hudShown && hudAlpha > 0.05f)
                ++watchVersion;
            for (CardRuntime& rt : cardRt) // (only cards in view redraw)
                ++rt.version;
        }
        for (int k = 0; k < kCardCount; ++k)
            if (g_cardAppearing[k] || CardPopping(k) || CardReturning(k) || CardLanding(k) || CardClosing(k)) // effects play at full frame rate
                ++cardRt[k].version;
        const bool panelsChanged = addonHost.HudVersion() != addonPanelSeen;
        addonPanelSeen = addonHost.HudVersion();
        for (int k = 0; k < kCardCount; ++k) {
            CardRuntime& rt = cardRt[k];
            const WristSettings::Card& c = ui.wrist.cards[k];
            if (rt.overlay == vr::k_ulOverlayHandleInvalid)
                continue;
            const bool wanted = ui.wrist.watch && (c.open || CardClosing(k)) && (c.floating || (hudShown && hudAlpha > 0.05f));
            if (wanted && k == kCardStats && probe.Update()) {
                ui.perf = probe.Get();
                ++rt.version;
            }
            if (IsAddonCard(k) && panelsChanged) // an add-on changed a panel
                ++rt.version;
            if (k == kCardMedia && rt.watchSeen != watchVersion) { // Now playing shows what the watch does
                rt.watchSeen = watchVersion;
                ++rt.version;
            }
            if (wanted) {
                if (c.floating && rt.holder >= 0 && rt.scaler < 0) {
                    // Held in one hand: it rides the controller, so SteamVR moves it in lockstep
                    // with your hand (no lag); the stick's push / pull updates it here. (Held in
                    // two, it's placed in the room each frame from both hands, below.)
                    vr::VROverlay()->SetOverlayWidthInMeters(rt.overlay, c.width);
                    vr::VROverlay()->SetOverlayTransformTrackedDeviceRelative(rt.overlay, rt.holderDevice, &rt.grabOffset);
                    vr::VROverlay()->SetOverlayAlpha(rt.overlay, 1.0f);
                    rt.onHand = true;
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
                        vr::VROverlay()->SetOverlayAlpha(rt.overlay, 1.0f);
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
                    const vr::HmdMatrix34_t to = Mul(Mul(H, StatsOverlayTransform(ui.wrist, ui.hudCards[0].y)), down);
                    const float s = static_cast<float>((media::SteadyNow() - g_cardReturnAt[k]) / kReturnTime);
                    // A small pull back first, then quickening into the watch (ease in, back);
                    // it turns to face the way it will sit over the whole flight (smooth).
                    const float c1 = 1.4f, move = (c1 + 1) * s * s * s - c1 * s * s;
                    const float turn = s * s * (3 - 2 * s);
                    const vr::HmdMatrix34_t pose = Blend(rt.returnFrom, to, turn, move);
                    vr::VROverlay()->SetOverlayWidthInMeters(rt.overlay, rt.returnWidth + (widthTo - rt.returnWidth) * turn);
                    vr::VROverlay()->SetOverlayTransformAbsolute(rt.overlay, vr::TrackingUniverseStanding, &pose);
                    vr::VROverlay()->SetOverlayAlpha(rt.overlay, 1.0f + (hudAlpha - 1.0f) * turn);
                    rt.onHand = false;
                    rt.placedFloating = true; // (so it's placed on the wrist when it lands)
                } else {
                    // Just above the watch card (re-placed when the watch moves or resizes).
                    if (ui.hudCards[0].w > 0 &&
                        (ui.hudCards[0].y != rt.placedTop || rt.placedFor != ui.wristVersion || rt.placedFloating || rt.onHand)) {
                        rt.onHand = false;
                        rt.placedTop = ui.hudCards[0].y;
                        rt.placedFor = ui.wristVersion;
                        rt.placedFloating = false;
                        const vr::TrackedDeviceIndex_t hand = vr::VRSystem()->GetTrackedDeviceIndexForControllerRole(
                            ui.wrist.hand > 0.5f ? vr::TrackedControllerRole_RightHand : vr::TrackedControllerRole_LeftHand);
                        const vr::HmdMatrix34_t pose = StatsOverlayTransform(ui.wrist, rt.placedTop);
                        vr::VROverlay()->SetOverlayWidthInMeters(rt.overlay, ui.wrist.size / 100.0f * kStatsWidth / kHudWidth);
                        vr::VROverlay()->SetOverlayTransformTrackedDeviceRelative(rt.overlay, hand, &pose);
                    }
                    vr::VROverlay()->SetOverlayAlpha(rt.overlay, hudAlpha);
                }
            } else if (rt.shown) {
                rt.shown = false;
                vr::VROverlay()->HideOverlay(rt.overlay);
                rt.shownVersion = 0;
                rt.placedTop = -1;
                rt.holder = rt.scaler = -1;
                if (k == kCardStats) {
                    probe.Reset(); // no history carried across a closed card
                    ui.perf = perf::Stats();
                }
            }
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

        const bool hudDirty = hud != vr::k_ulOverlayHandleInvalid &&
                              (addonHost.HudVersion() != hudShownVersion || ui.wristVersion != hudShownWrist || watchVersion != hudShownWatch);

        if (!visible && drawnOnce) {
            wasVisible = false;
            if (hudDirty || anyCardDirty) { // only the wrist display / cards changed: draw just those
                io.DeltaTime = std::max(0.001f, std::chrono::duration<float>(now - last).count());
                last = now;
                RenderTo(context.Get(), nullptr, link, ui, hudDirty ? hudTexture.rtv.Get() : nullptr, false, cardRtvs);
                if (hudDirty)
                    submitHud();
                submitCards();
            }
            // Smooth while something can be grabbed, fades, can be pressed or dragged.
            if (PlayMoving())
                PanelSleep(4);
            else
                Sleep((hudShown && (dashboardOpen || ui.wrist.watch)) || anyCardShown ? 11 : 50);
            continue;
        }
        const bool refreshed = link.Sync();
        if (hadInput)
            lastInput = now;
        wasVisible = visible;
        const bool recentInput = now - lastInput < std::chrono::milliseconds(300);
        if (recentInput || refreshed || ImGui::IsAnyItemActive() || !drawnOnce || hudDirty || anyCardDirty) {
            drawnOnce = true;
            io.DeltaTime = std::max(0.001f, std::chrono::duration<float>(now - last).count());
            last = now;
            RenderTo(context.Get(), panel.rtv.Get(), link, ui, hudDirty ? hudTexture.rtv.Get() : nullptr, true, cardRtvs);
            if (hudDirty)
                submitHud();
            submitCards();
            vr::Texture_t tex{ panel.texture.Get(), vr::TextureType_DirectX, vr::ColorSpace_Auto };
            const vr::EVROverlayError texErr = vr::VROverlay()->SetOverlayTexture(overlay, &tex);
            if (texErr != vr::VROverlayError_None)
                Log("SetOverlayTexture: %s", vr::VROverlay()->GetOverlayErrorNameFromEnum(texErr));
        }
        if (PlayMoving())
            PanelSleep(4);
        else
            Sleep(11);
    }

    notify::Stop();
    link.Stop();
    ImGui_ImplDX11_Shutdown();
    ImGui::DestroyContext();
    vr::VR_Shutdown();
    return 0;
}

} // namespace panel
