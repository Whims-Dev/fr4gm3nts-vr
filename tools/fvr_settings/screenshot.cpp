// --screenshot: renders a page (optionally with demo data) to PNG, for checking the design.

#include "panel.h"
#include "moves.h"
#include "desk.h"
#include "dock.h"

#include <sstream>
#include "alerts.h"
#include "thumbs.h"

#include <algorithm>

namespace panel {

// Fake stats for checking layouts without SteamVR (--demo).
bool g_shotStore = false; // --demo-store
int g_shotUpdate = 0; // --demo-update N: 1 available, 2 downloading, 3 ready, 4 failed, 5 updated, 6 update didn't finish
int g_shotBindEdit = -1;   // --bind-edit N: the Play space controls editor open on binding N
bool g_shotFloor = false;  // --floor: the Set floor steps showing
bool g_demoHealthy = false; // --screenshot ... --demo --healthy: no problems to show
bool g_demoOldQuest = false; // --old-quest
bool g_demoNoMic = false;     // --no-mic

static void FillDemo(DriverLink& link, int step)
{
    const float wobble = std::sin(step * 0.7f);
    link.connected = true;
    link.stats = { { "connected", "1" }, { "streaming", "1" }, { "headset", "Quest Pro (FragmentsVR)" },
        { "headsetIp", "192.168.68.116" }, { "sendFps", std::to_string(89.5f + wobble * 0.6f) },
        { "mbps", std::to_string(144.0f + wobble * 9.0f) }, { "encodeMs", std::to_string(7.6f + wobble * 0.5f) },
        { "trackingHz", std::to_string(90.0f + wobble) }, { "gameAudio", "1" }, { "mic", "1" }, { "eyes", "1" }, { "face", "1" },
        { "headsetBattery", "73" }, { "headsetCharging", "0" }, { "wifiLinkMbps", "1201" }, { "wifiMhz", "5220" },
        { "wifiRssi", "-49" }, { "tuneState", "2" }, { "tuneRun", "1" }, { "tuneMaxOkMbps", "180" }, { "tuneFailedAtMbps", "200" },
        { "tuneRecommendedMbps", "155" }, { "tuneEncodeMs", "7.9" }, { "tuneRttMs", "4" }, { "renderFps", "61" },
        { "frameWaitMs", "9.4" }, { "gpuPriority", "high" }, { "videoLostRecent", "6" }, { "autoBitrate", "1" },
        { "hsDisplayHz", "90" }, { "hsAppFps", std::to_string(89.8f + wobble * 0.2f) }, { "hsVideoFps", "89.9" },
        { "hsAppGpuMs", std::to_string(4.0f + wobble * 0.2f) }, { "hsAppCpuMs", "1.2" }, { "hsCompGpuMs", "1.2" },
        { "hsGpuPct", std::to_string(49.0f + wobble * 2.0f) }, { "hsCpuPct", "38" }, { "hsDecodeMs", std::to_string(11.5f + wobble) },
        { "hsPoseAgeMs", "47" }, { "hsDropped", "0" } };
    if (g_demoHealthy) {
        link.stats["renderFps"] = "90";
        link.stats["frameWaitMs"] = "0.4";
        link.stats["videoLostRecent"] = "0";
    }
    if (g_demoNoMic) {
        link.stats["micDevice"] = "0";
        link.stats["gameSource"] = "2";
    }
    if (getenv("FVR_SHOT_AUDIO_OFF")) { // Steam's devices turned off in Sound settings
        link.stats["micDevice"] = "0";
        link.stats["steamAudioOff"] = "1";
    }
    if (getenv("FVR_SHOT_MIC_FORMATS")) // the virtual mic's sides differ and couldn't be matched
        link.stats["micFormats"] = "0";
    if (g_demoOldQuest) {
        link.stats["connected"] = "0";
        link.stats["streaming"] = "0";
        link.stats["questAppNeedsUsb"] = "1";
    }
    link.system.valid = true;
    link.system.gpuName = "NVIDIA GeForce RTX 2060 SUPER";
    // A few fake settings so pages, the restart bar and Undo can be checked without touching real ones.
    if (link.settings.empty()) {
        auto row = [](const char* key, const char* group, const char* label, const char* unit, const char* kind, float mn, float mx,
                       float v, bool live, float def, const char* desc, bool pending) {
            SettingRow r;
            r.key = key; r.group = group; r.label = label; r.unit = unit; r.kind = kind;
            r.min = mn; r.max = mx; r.value = v; r.live = live; r.defaultValue = def; r.description = desc; r.pending = pending;
            return r;
        };
        link.settings = {
            row("bitrateMbps", "Picture", "Bitrate", "Mbps", "int", 30, 200, 155, true, 150, "More bits = sharper image in motion.", false),
            row("autoBitrate", "Picture", "Auto bitrate", "", "bool", 0, 1, 1, true, 1, "Drops the bitrate for a moment when Wi-Fi starts losing video.", false),
            row("foveationDensity", "Picture", "Foveation: center detail", "x", "float", 1, 2, 1.4f, false, 1.3f,
                "How much extra detail the center of each lens gets compared to the edges.", true),
        };
        if (std::getenv("FVR_SHOT_ROWS")) // (more pages' rows: the presets, the More fold, short descriptions)
            link.settings.insert(link.settings.end(), {
                row("encoderPreset", "Picture", "Encoder quality (1 fastest - 7 best)", "", "int", 1, 7, 1, false, 1, "Higher looks a little better but takes the PC longer per frame (adds latency).", false),
                row("localDimming", "Display", "Local dimming", "Auto/On/Off", "choice", 0, 2, 0, true, 0, "The headset's zone backlight: deeper blacks, but dark games can get much darker. Auto leaves it to the headset.", false),
                row("gamma", "Display", "Gamma", "", "float", 0.5f, 2, 1.3f, true, 1, "Above 1 lifts dark areas without washing out bright ones. Good for dark games.", false),
                row("brightness", "Display", "Brightness", "", "float", -0.3f, 0.3f, 0.05f, true, 0, "Raises or lowers everything evenly.", false),
                row("contrast", "Display", "Contrast", "", "float", 0.5f, 1.5f, 1, true, 1, "Spreads darks and lights apart.", false),
                row("saturation", "Display", "Saturation", "", "float", 0, 2, 1, true, 1, "Color strength. 0 is black and white, above 1 is more vivid.", false),
                row("micGainDb", "Audio", "Microphone gain", "dB", "float", -20, 30, 0, true, 0, "How loud your voice is in VRChat, Discord and other apps. Raise it if people say you are quiet.", false),
                row("micMuted", "Audio", "Mute microphone", "", "bool", 0, 1, 0, true, 0, "Nobody hears your voice. The mic button on the watch does the same.", false),
                row("hapticStrength", "Controllers", "Vibration strength", "x", "float", 0, 3, 1.5f, true, 1.5f, "How hard games' vibrations feel. 1 is exactly what the game asks for.", false),
                row("hapticMinMs", "Controllers", "Shortest vibration", "ms", "int", 0, 50, 15, true, 15, "Games often send pulses too short to feel. Each is stretched to at least this long.", false),
                row("controllerPitch", "Controllers", "Tilt up/down", "deg", "float", -30, 30, 0, true, 0, "Tilt the controller models up or down.", false),
            });
    }
    link.system.cpu = 23;
    link.system.ramUsedMb = 14600;
    link.system.ramTotalMb = 32700;
    link.system.gpu = 88;
    link.system.vramUsedMb = 6240;
    link.system.vramTotalMb = 8192;
    link.system.procs = { { "VRChat.exe", 1, 9.5f, 4200, 61, 3100 }, { "Discord.exe", 2, 1.2f, 380, 2, 2700 },
        { "Discord.exe", 3, 0.4f, 210, 0, 2700 }, { "vrserver.exe", 4, 3.1f, 290, 8, 318 }, { "vrcompositor.exe", 5, 2.2f, 180, 14, 260 },
        { "fvr_settings.exe", 6, 0.3f, 45, 0.5f, 9 }, { "dwm.exe", 7, 0.8f, 120, 4, 640 }, { "chrome.exe", 8, 0.6f, 900, 1, 180 } };
    link.levels = { { "micRms", std::to_string(-22.0f + wobble * 4) }, { "micPeak", std::to_string(-9.0f + wobble * 3) },
        { "gameRms", std::to_string(-16.0f - wobble * 2) }, { "gamePeak", std::to_string(-4.0f - wobble) } };
    ++link.syncs;
    ++link.statsVersion;
}

bool g_shotNoWatch = false, g_shotNoMedia = false, g_shotStats = false; // --no-watch, --no-media, --stats
int g_shotWatchButtons = 0; // --watch-buttons N: add-on round buttons beside the performance button
bool g_shotMediaCard = false; // --media-card
bool g_shotSoundCard = false; // --sound-card
bool g_shotLyrics = false, g_shotNoArt = false; // --lyrics: the Lyrics switch on with sample lines; --no-art: no cover
bool g_shotFloating = false; // --floating: cards as popped out
std::string g_shotPress;     // --press <id>: press add-ons' button <id> (after --wrist-replay)
int g_shotHover = -1;                               // --hover N: a watch button as if touched
std::wstring g_wristReplayLog; // --wrist-replay
double g_wristReplayAt = 0;    // --at

int RunScreenshot(const std::filesystem::path& out, int page, float baseSize, bool demo, int breakdown)
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (!CreateDevice(&device, &context))
        return 1;
    Offscreen panel;
    if (!panel.Create(device.Get()))
        return 1;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    SetupStyle(baseSize);
    ImGui_ImplDX11_Init(device.Get(), context.Get());
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(kPanelWidth), static_cast<float>(kPanelHeight));
    Ui ui;
    ui.page = page;
    if (const char* fix = std::getenv("FVR_SHOT_FIX")) // Home's "Something wrong?" with this fix open
        ui.fix = std::atoi(fix);
    ui.setupChecked = true; // (the first-run setup only when asked: FVR_SHOT_SETUP=<screen>)
    if (const char* setup = std::getenv("FVR_SHOT_SETUP"))
        ui.setupStep = std::atoi(setup);
    if (const char* g = std::getenv("FVR_SHOT_GADGET")) // the Gadgets page's section (1: Voice changer)
        ui.gadget = std::atoi(g);
    ui.breakdown = breakdown;
    // Play space and body tracking with sample content (no SteamVR here).
    playspace::Engine playEngine;
    {
        playEngine.Init(std::filesystem::temp_directory_path() / "fvr_shot_play", false);
        playEngine.s.gravity = true;
        playEngine.s.gravityPreset = 4;
        playEngine.s.drag = true;
        playEngine.s.snap = 1;
        playspace::Offset o;
        o.x = 0.3f, o.z = -0.6f, o.yaw = 15.0f;
        playEngine.SetOffset(o);
        playEngine.spots = { { "Spot 1", o }, { "Spot 2", {} } };
        ui.play = &playEngine;
        if (g_shotBindEdit >= 0) {
            ui.bindEdit.key = g_shotBindEdit;
            ui.bindEdit.draft = playEngine.s.bind[g_shotBindEdit];
            ui.bindEdit.found = "Detected: stick click on the right controller";
        }
        if (g_shotFloor)
            playEngine.FloorBegin();
        Ui::BodyView& b = ui.body;
        b.valid = true;
        b.head[0] = 0.1f, b.head[1] = 1.68f, b.head[2] = -0.2f;
        b.headFwd[0] = 0.0f, b.headFwd[1] = -1.0f;
        b.hand[0] = b.hand[1] = true;
        const float hl[3] = { -0.28f, 1.05f, -0.45f }, hr[3] = { 0.42f, 1.15f, -0.5f };
        std::copy(hl, hl + 3, b.handPos[0]);
        std::copy(hr, hr + 3, b.handPos[1]);
        Ui::BodyView::Tracker t;
        // A SlimeVR set like the user's: chest, hip, both thighs, both ankles.
        auto add = [&](int role, float battery, float x, float y, float z) {
            t.role = role, t.battery = battery, t.p[0] = x, t.p[1] = y, t.p[2] = z;
            b.trackers.push_back(t);
        };
        add(Ui::Chest, 0.91f, 0.1f, 1.24f, -0.15f);
        add(Ui::Hip, 0.86f, 0.1f, 0.98f, -0.2f);
        add(Ui::LeftKnee, 0.74f, -0.02f, 0.68f, -0.26f);
        add(Ui::RightKnee, 0.69f, 0.22f, 0.68f, -0.30f);
        add(Ui::LeftFoot, 0.88f, -0.05f, 0.1f, -0.1f);
        add(Ui::RightFoot, 0.18f, 0.27f, 0.12f, -0.3f);
        ui.viewYaw = 24, ui.viewPitch = 12;
    }
    g_updaterStarted = true; // no real check in a screenshot
    if (g_shotStore) { // --demo-store: a fixed list (one installed, one with an update, one new) and a result message
        g_store.DebugSet(Store::State::Ready,
            { { "slashco.lua", "SlashCo", "Round timer and the round's special items, on your wrist, plus your health.", "1.8", std::string(64, 'a') },
              { "vrchat.lua", "VRChat", "Time in the current instance, with the world's name and how many people are in it.", "1.4", std::string(64, 'b') },
              { "bingo.lua", "Bingo", "A bingo card on your wrist that ticks itself off as things happen in the world.", "1.0", std::string(64, 'c') } },
            "Updated SlashCo. Your old copy is kept as slashco.lua.bak");
    }
    if (g_shotUpdate) {
        const char* notes = "Quest app: pairing steps in the installer. SlashCo timer fixes. Several small bug fixes.";
        std::string notesFile; // FVR_SHOT_NOTES=<file.md>: real release notes
        if (const char* nf = std::getenv("FVR_SHOT_NOTES")) {
            std::ifstream in(nf, std::ios::binary);
            notesFile.assign(std::istreambuf_iterator<char>(in), {});
            notes = notesFile.c_str();
        }
        const Updater::State st[] = { Updater::State::Available, Updater::State::Available, Updater::State::Downloading,
            Updater::State::Ready, Updater::State::Failed };
        if (g_shotUpdate >= 5) {
            g_updater.DebugSet(Updater::State::UpToDate, "0.2.0-beta", "", 0, "");
            g_updater.DebugResult(g_shotUpdate == 5, g_shotUpdate == 5 ? "0.2.0-beta" : "SteamVR didn't close, so nothing was changed. Close SteamVR and try again.");
        } else {
            g_updater.DebugSet(st[std::clamp(g_shotUpdate, 1, 4)], "0.2.0-beta", notes, 0.42f, "The download did not match its checksum, so it was thrown away",
                std::getenv("FVR_SHOT_PANEL_ONLY") != nullptr); // the panel-only update's texts
        }
    }
    LoadLogo(device.Get(), ui);
    addons::Host addonHost;
    if (!g_wristReplayLog.empty() && g_wristReplayAt > 0)
        addonHost.TestRun(ExeDir() / "addons", g_wristReplayLog, g_wristReplayAt);
    else if (demo)
        addonHost.FillDemo();
    else
        addonHost.Start(ExeDir() / "addons");
    if (demo && g_shotWatchButtons > 0 && !addonHost.List().empty())
        for (int i = 0; i < g_shotWatchButtons; ++i)
            addonHost.List().front()->buttons.push_back({ "b" + std::to_string(i), "@slimevr" });
    ui.addons = &addonHost;
    // Notifications: sample ones with --demo (FVR_SHOT_ALERTS=empty: none; =hidden: "Hide message
    // text" on; =busy: XSOverlay has the port; =denied: Windows access off). No sources start.
    alerts::Store alertStore;
    if (demo) {
        const char* mode = std::getenv("FVR_SHOT_ALERTS");
        const std::string m = mode ? mode : "";
        if (m != "empty") {
            alertStore.Demo();
            // A notifying add-on (made-up names: no real notifications in pictures).
            auto a = std::make_unique<addons::Addon>();
            a->fileName = "vrchat_notify.lua";
            a->name = "VRChat notifications";
            a->notifying = true;
            a->notifyKinds = { { "invite", "Invites, join and friend requests", true }, { "video", "Videos that didn't play", true },
                { "vrchat", "VRChat closing or losing connection", true }, { "people", "Who came and went (each hour)", false } };
            a->notifySummary = { { "In Movie & Chill", 0.75f, 0, "label" }, { "12 here now", 0.9f, 0 }, { "Today", 0.75f, 0, "label" },
                { "19 videos asked for, 4 didn't play", 0.8f, 0 }, { "3 invites and requests", 0.8f, 0 } };
            const int64_t t = static_cast<int64_t>(std::time(nullptr));
            if (!std::getenv("FVR_SHOT_BELL_OFF")) // its bell on (the demo store isn't saved anywhere)
                alertStore.SetAddonOn(a->fileName, true);
            alertStore.PostFromAddon(a->fileName, a->name, "video", true, "A video didn't play", "YouTube: Requested format is not available \xC2\xB7 Movie & Chill",
                "youtube.com/watch?v=dQw4w9WgXcQ", "video:x", true, t - 120, false);
            alertStore.PostFromAddon(a->fileName, a->name, "invite", true, "Kestrel wants to join you", "you're in Movie & Chill", "", "ask:1", false, t - 400, false);
            alertStore.PostFromAddon(a->fileName, a->name, "people", false, "45 joins and leaves", "30 joined, 15 left, up to 18 here at once \xC2\xB7 Movie & Chill", "",
                "people:1", false, t - 1500, true);
            addonHost.List().push_back(std::move(a));
        }
        alertStore.Update();
        if (m == "hidden") {
            alerts::Settings s = alertStore.Get();
            s.hideText = true;
            alertStore.Set(s);
        }
        if (m == "busy" || m == "denied")
            alertStore.ShotState(m == "busy" ? alerts::Source::Apps : alerts::Source::Windows,
                m == "busy" ? alerts::SourceState::Busy : alerts::SourceState::Denied, m == "busy" ? "In use by XSOverlay" : "Turned off in Windows settings");
        alertStore.Update();
    } else if (const char* live = std::getenv("FVR_SHOT_ALERTS_LIVE")) {
        // The real sources for that many seconds (to test them end to end), keeping only
        // notifications whose app contains FVR_SHOT_ALERTS_ONLY (so nobody's messages get in a picture).
        alertStore.Start(addonHost.Folder());
        for (int i = 0; i < std::atoi(live) * 10; ++i) {
            alertStore.Update();
            Sleep(100);
        }
        const char* only = std::getenv("FVR_SHOT_ALERTS_ONLY");
        std::vector<uint64_t> drop;
        for (const alerts::Alert& a : alertStore.List())
            if (!only || a.app.find(only) == std::string::npos)
                drop.push_back(a.id);
        for (uint64_t id : drop)
            alertStore.Remove(id);
        Log("alerts live test: kept %d, dropped %d", static_cast<int>(alertStore.List().size()), static_cast<int>(drop.size()));
    }
    ui.alerts = &alertStore;
    Offscreen hudTexture;
    hudTexture.Create(device.Get(), kHudWidth, kHudHeight);
    // The watch, with fixed sample content (--no-watch: without it; --no-media: nothing playing).
    ui.wrist.watch = !g_shotNoWatch;
    ui.watch.time = std::getenv("FVR_SHOT_CLOCK") ? std::getenv("FVR_SHOT_CLOCK") : "21:55"; // e.g. "12:11 PM"
    {
        int hour = 0, minute = 0; // the sky for that time (FVR_SHOT_HILLS=1: over the hills)
        std::sscanf(ui.watch.time.c_str(), "%d:%d", &hour, &minute);
        if (ui.watch.time.find('M') != std::string::npos)
            hour = hour % 12 + (ui.watch.time.find('P') != std::string::npos ? 12 : 0);
        ui.watch.hour = hour + minute / 60.0f;
    }
    if (const char* size = std::getenv("FVR_SHOT_SIZE")) // 0 small, 1 medium, 2 large; in between too
        ui.watchLevel = static_cast<float>(std::atof(size));
    if (const char* pull = std::getenv("FVR_SHOT_PULL")) { // a button being pulled off, that far (2: loose); out_pull.png
        ui.pull.target = kWatchSound;
        ui.pull.stretch = static_cast<float>(std::atof(pull));
        ui.pull.phase = ui.pull.stretch > 1 ? 2 : 1;
        ui.pull.stretch = ui.pull.phase == 2 ? 0.0f : ui.pull.stretch;
        ui.pull.dir = ImVec2(0.8f, -0.6f);
        ui.pull.flat = 1;
        ui.pull.looseAt = media::SteadyNow() - 0.1;
    }
    // FVR_SHOT_DESK=<n>: the first n things in the picker's list in VR (real ones from this PC), the picker open; out_windows.png,
    // out_desk0.png.. (the pictures), out_deskbar.png. FVR_SHOT_PAGE=1|2: the watch's Windows or Voice page.
    static desk::Desk shotDesk;
    if (std::getenv("FVR_SHOT_DESK") || std::getenv("FVR_SHOT_DESK_BUTTON")) {
        shotDesk.Start(device.Get(), context.Get(), false);
        ui.desk = &shotDesk;
    }
    if (const char* n = std::getenv("FVR_SHOT_DESK")) {
        static std::vector<std::string> nowhere; // (never moves the real mouse)
        shotDesk.dryRun = &nowhere;
        shotDesk.WantList(true);
        desk::Desk::Frame f;
        f.headValid = true;
        f.head = { { { 1, 0, 0, 0 }, { 0, 1, 0, 1.6f }, { 0, 0, 1, 0 } } };
        for (int i = 0; i < 400 && shotDesk.List().empty(); ++i) {
            shotDesk.Update(f);
            Sleep(10);
        }
        for (int i = 0; i < std::min(std::atoi(n), static_cast<int>(shotDesk.List().size())); ++i)
            shotDesk.Toggle(shotDesk.List()[i].source, true);
        f.hand[1] = true; // pointing straight ahead, at the first one
        f.tip[1] = f.pose[1] = f.head;
        double spent = 0, worst = 0;
        for (int i = 0; i < 200; ++i) {
            const double t = media::SteadyNow();
            shotDesk.Update(f);
            const double ms = (media::SteadyNow() - t) * 1000;
            if (i >= 40) // (starting takes longer)
                spent += ms, worst = std::max(worst, ms);
            Sleep(10);
        }
        Log("deskstats: %zu windows, %.3f ms a frame, %.2f ms at worst", shotDesk.Windows().size(), spent / 160, worst);
        if (std::getenv("FVR_SHOT_DESK_NOTE") && !shotDesk.Windows().empty()) { // as if the last one was minimized
            desk::Window& w = *shotDesk.Windows().back();
            w.source.minimized = w.noteStale = true;
        }
        ui.extras = shotDesk.Draws();
        for (const auto& w : shotDesk.Windows())
            Log("desk: %d x %d, %.2f m wide, at %.2f %.2f %.2f", w->w, w->h, w->width, w->world.m[0][3], w->world.m[1][3], w->world.m[2][3]);
        ui.wrist.cards[kCardWindows].floating = ui.wrist.cards[kCardWindows].open = true;
        if (const char* hover = std::getenv("FVR_SHOT_DESK_HOVER"))
            ui.cards[kCardWindows].mediaHover[1] = std::atoi(hover);
    }
    if (const char* open = std::getenv("FVR_SHOT_PAGE"))
        ui.watchPage = std::atoi(open);
    ui.watchStretching = std::getenv("FVR_SHOT_STRETCH") != nullptr;
    ui.wrist.hills = std::getenv("FVR_SHOT_HILLS") != nullptr;
    if (const char* t = std::getenv("FVR_CHAOS_T")) // (frames of an animation: the outlines boil 8 times a second)
        g_inkFrame = static_cast<int>(std::atof(t) * 8) % kInkFrames;
    ui.watch.date = "29/11/2026\nSunday";
    ui.watch.session = "2h 14m";
    if (!g_shotNoMedia)
    {
        media::NowPlaying& m = ui.watch.media;
        m.available = true;
        m.title = "Let Me In";
        m.artist = "Snowmine";
        m.app = "Spotify";
        m.playing = m.canPrevious = m.canNext = m.canPlayPause = true;
        m.duration = 214;
        m.position = std::getenv("FVR_SHOT_POS") ? std::atof(std::getenv("FVR_SHOT_POS")) : 83; // seconds into the song
        m.positionAt = media::SteadyNow();
        m.canSeek = true;
        if (!g_shotNoArt) { // a made-up cover: a pink-to-periwinkle sky with a pale sun
            auto art = std::make_shared<media::Art>();
            art->pixels.resize(media::kArtSize * media::kArtSize);
            for (int y = 0; y < media::kArtSize; ++y)
                for (int x = 0; x < media::kArtSize; ++x) {
                    const float t = y / float(media::kArtSize - 1);
                    const float d = std::hypot(x - 84.0f, y - 50.0f);
                    float r = 255 * (1 - t) + 143 * t, g = 61 * (1 - t) + 155 * t, b = 127 * (1 - t) + 255 * t;
                    if (d < 26) r = 216, g = 219, b = 240;
                    if (y > 96) r *= 0.25f, g *= 0.2f, b *= 0.35f;
                    art->pixels[y * media::kArtSize + x] =
                        0xFF000000u | (uint32_t(b) << 16) | (uint32_t(g) << 8) | uint32_t(r);
                }
            m.art = art;
            SetMediaArt(device.Get(), ui, m.art);
        }
        if (g_shotLyrics) { // sample lines (not a real song's)
            ui.wrist.lyrics = true;
            auto r = std::make_shared<lyrics::Result>();
            r->found = true;
            r->lines = { { 70, "Counting all the lights along the river" }, { 78, "Every window singing back to me" },
                { 86, "Hold the door, the night is getting colder" }, { 92, "Leave a little light on in the hallway" }, { 99, "" } };
            r->key = "demo";
            ui.watch.lyrics = r;
            // FVR_SHOT_SLIDE=<seconds>: caught that far into sliding from line 0 to line 1.
            if (const char* slide = std::getenv("FVR_SHOT_SLIDE")) {
                ui.lyricKey = r->key;
                ui.lyricPrev = 0;
                ui.lyricLine = 1;
                ui.lyricChangedAt = media::SteadyNow() - std::atof(slide);
            }
        }
    }
    // Headset and five trackers: what shows today (controllers need the DUMP grant).
    ui.watch.batteries = { { 0, 0.73f, false }, { 3, 0.86f, false }, { 3, 0.88f, false }, { 3, 0.89f, false }, { 3, 0.18f, false },
        { 3, 0.52f, true } };
    ui.watchHover = g_shotHover;
    // --stats: the performance card open, with sample numbers (out_stats.png). --press <id>:
    // add-ons' button <id> pressed, so an add-on can open its panel (out_panel.png).
    // --floating: cards as popped out.
    Offscreen cardTextures[kCardCount];
    for (Offscreen& t : cardTextures)
        t.Create(device.Get(), CardW(static_cast<int>(&t - cardTextures)), CardH(static_cast<int>(&t - cardTextures)));
    for (size_t from = 0; !g_shotPress.empty() && from <= g_shotPress.size();) { // --press a,b: several buttons, in order
        const size_t comma = g_shotPress.find(',', from);
        const std::string id = g_shotPress.substr(from, comma == std::string::npos ? std::string::npos : comma - from);
        for (auto& a : addonHost.List())
            addonHost.PressButton(*a, id);
        if (comma == std::string::npos)
            break;
        from = comma + 1;
    }
    ui.wrist.cards[kCardStats].open = g_shotStats;
    ui.wrist.cards[kCardMedia].open = g_shotMediaCard; // --media-card: Now playing open (out_media.png)
    // --sound-card: the soundboard open with sample sounds, one playing (out_sound.png).
    // The mic button: live and talking; FVR_SHOT_MUTED=1 muted.
    static sb::Board shotBoard; // never started: only its volume / "Hear it too" are read
    ui.board = &shotBoard;
    ui.micAvailable = true;
    ui.micMuted = std::getenv("FVR_SHOT_MUTED") != nullptr;
    ui.micLevel = -24.0f;
    ui.wrist.cards[kCardSound].open = g_shotSoundCard;
    ui.wrist.cards[kCardSound].floating = false;
    {
        // name, seconds, dot color, loudness, gain, level (0 new, 1 leveled, 2 by hand)
        const struct { const char* name; float s; int color; float loud, gain; int level; } samples[] = {
            { "Airhorn", 2.6f, 1, -7, 0, 0 }, { "Bruh", 0.8f, 2, -23, 3, 1 }, { "Crowd cheer", 5.2f, 5, -14, -8, 2 },
            { "Metal pipe", 1.6f, 0, -17, -3, 1 }, { "Rizz", 1.4f, 4, -19, -1, 1 }, { "Sad trombone", 3.7f, 3, -19, -1, 1 },
            { "Vine boom", 0.9f, 0, -14, -6, 1 } };
        ui.sounds.clear();
        for (const auto& d : samples) {
            sb::SoundInfo s;
            s.name = d.name;
            s.file = std::string(d.name) + ".mp3";
            s.seconds = d.s;
            s.color = d.color;
            s.loudnessDb = d.loud;
            s.gainDb = d.gain;
            s.level = static_cast<sb::SoundInfo::Level>(d.level);
            // silence: Airhorn trimmed, Crowd cheer worth trimming, Vine boom nothing to trim, the rest measured before
            if (s.name == "Airhorn")
                s.headSec = 0.3f, s.tailSec = 0.6f, s.trimmed = true;
            else if (s.name == "Crowd cheer")
                s.headSec = 0.5f, s.tailSec = 0.9f;
            else if (s.name == "Vine boom")
                s.headSec = 0.0f, s.tailSec = 0.05f;
            ui.sounds.push_back(s);
        }
        if (const char* m = std::getenv("FVR_SHOT_SOUND_MORE")) { // N extra sounds (to check paging)
            for (int i = 0, n = atoi(m); i < n; ++i) {
                sb::SoundInfo x = ui.sounds[i % 7];
                x.name = "Extra " + std::to_string(i + 1);
                x.file = x.name + ".wav";
                ui.sounds.push_back(x);
            }
        }
        if (const char* pg = std::getenv("FVR_SHOT_SOUND_PAGE"))
            ui.soundPage = atoi(pg);
        ui.soundState.index = 6;
        ui.soundState.progress = 0.58f;
        if (const char* m = std::getenv("FVR_SHOT_SOUND_LONG")) { // the playing sound N seconds long
            ui.sounds[6].seconds = static_cast<float>(std::atof(m));
            ui.soundState.progress = 0.31f;
        }
        ui.soundState.paused = std::getenv("FVR_SHOT_SOUND_PAUSED") != nullptr;
        if (const char* h = std::getenv("FVR_SHOT_SOUND_HOVER")) // the pointer on that target
            ui.cards[kCardSound].mediaHover[1] = std::atoi(h);
        if (std::getenv("FVR_SHOT_SOUND_EDIT")) { // Edit mode, the 2nd sound asking (FVR_SHOT_SOUND_EDIT=1)
            ui.soundEdit = true;
            ui.soundEditAt = 1e30;
            ui.soundAsk = ui.sounds[1].file;
            ui.soundAskAt = 1e30;
        }
        if (const char* n = std::getenv("FVR_SHOT_SOUND_NOTE")) { // the note line
            ui.soundNote = n;
            ui.soundNoteAt = 1e30;
        }
    }
    // FVR_SHOT_YT=<query>: the Files card's YouTube place searching for that for real (needs yt-dlp;
    // "" = the empty search, "setup" = as before yt-dlp is downloaded); FVR_SHOT_YT_GET=1 downloads
    // yt-dlp first. FVR_SHOT_KEYS=1: the keyboard open under it (out_keys.png), FVR_SHOT_KEYS_HOVER=<target>.
    static yt::Client shotYt;
    const char* shotYtQuery = std::getenv("FVR_SHOT_YT");
    if (shotYtQuery) {
        ui.youtube = &shotYt;
        if (std::getenv("FVR_SHOT_YT_GET") && shotYt.ToolState() != yt::Client::Tool::Ready) {
            shotYt.GetTool();
            for (int i = 0; i < 1200 && shotYt.ToolState() == yt::Client::Tool::Getting; ++i)
                Sleep(100);
        }
        if (!std::getenv("FVR_SHOT_FILES"))
            _putenv_s("FVR_SHOT_FILES", "C:\\");
    }
    if (const char* dir = std::getenv("FVR_SHOT_FILES")) { // the Files card (set up for the soundboard) on that folder (out_files.png)
        // (FVR_SHOT_PHOTOS: set up for the photos; FVR_SHOT_CRASHES: for the crash reports)
        files::Request r = std::getenv("FVR_SHOT_PHOTOS") ? PhotoFilesRequest(ui) : std::getenv("FVR_SHOT_CRASHES") ? CrashFilesRequest(ui) : std::getenv("FVR_SHOT_FOLDER") ? AddonFolderRequest(ui, "", "") : SoundFilesRequest(ui);
        r.start = dir;
        ui.files.Open(std::move(r));
        ui.wrist.cards[kCardFiles].open = true;
        if (const char* sel = std::getenv("FVR_SHOT_FILES_SEL")) { // ...that file selected and playing
            const std::filesystem::path p = std::filesystem::path(dir) / std::filesystem::path(reinterpret_cast<const char8_t*>(sel));
            ui.files.Select(p);
            ui.soundState.file = p;
            ui.soundState.fileProgress = 0.4f;
        }
        if (const char* hover = std::getenv("FVR_SHOT_FILES_HOVER")) // the pointer on that target
            ui.cards[kCardFiles].mediaHover[1] = std::atoi(hover);
        if (shotYtQuery) {
            ui.files.ShowSource(0);
            if (*shotYtQuery && std::string(shotYtQuery) != "setup") {
                ui.files.query.Set(shotYtQuery);
                ui.files.Search();
            }
        }
        if (std::getenv("FVR_SHOT_KEYS")) {
            keys::Request kr;
            kr.field = &ui.files.query;
            ui.keyboard.Open(std::move(kr));
            ui.files.typing = true;
            ui.wrist.cards[kCardKeyboard].open = true;
            if (const char* hover = std::getenv("FVR_SHOT_KEYS_HOVER"))
                ui.cards[kCardKeyboard].mediaHover[1] = std::atoi(hover);
        }
    }
    if (const char* pop = std::getenv("FVR_SHOT_POP")) // caught that many seconds into popping off the watch
        for (double& at : g_cardPopAt)
            at = media::SteadyNow() - std::atof(pop);
    if (const char* back = std::getenv("FVR_SHOT_RETURN")) // that many seconds into flying back to the watch
        for (double& at : g_cardReturnAt)
            at = media::SteadyNow() - std::atof(back);
    if (const char* off = std::getenv("FVR_SHOT_CLOSE")) // that many seconds into switching off
        for (double& at : g_cardCloseAt)
            at = media::SteadyNow() - std::atof(off);
    for (int s = 0; s < kPanelSlots; ++s)
        ui.wrist.cards[kCardAddon + s].open = addonHost.PanelAt(s).panel != nullptr;
    for (WristSettings::Card& c : ui.wrist.cards)
        c.floating = g_shotFloating;
    ui.wrist.cards[kCardFiles].floating = true;
    ui.wrist.cards[kCardKeyboard].floating = true;
    ui.wrist.cards[kCardPhoto].floating = true;
    // Notifications in VR: FVR_SHOT_POPUP=chip|card|leaving pops the newest up (FVR_SHOT_POPUP_T=<s>:
    // that far into the phase; FVR_SHOT_POPUP_HOVER=<n>: pointing at button n; FVR_SHOT_POPUP_MORE=<n>);
    // FVR_SHOT_LIST=1 opens the list card (FVR_SHOT_LIST_TAB, FVR_SHOT_LIST_HOVER=<n>, FVR_SHOT_LIST_EYE=<x,y,n>).
    ui.wrist.cards[kCardPopup].floating = ui.wrist.cards[kCardAlerts].floating = true;
    if (const char* p = std::getenv("FVR_SHOT_POPUP"); p && !alertStore.List().empty()) {
        const std::string ph = p;
        Ui::Popup& pop = ui.popup;
        pop.id = alertStore.List().front().id;
        pop.phase = ph == "card" ? Ui::Popup::Card : ph == "leaving" ? Ui::Popup::Leaving : Ui::Popup::Chip;
        pop.opened = ph != "chip";
        const char* t = std::getenv("FVR_SHOT_POPUP_T");
        pop.phaseAt = media::SteadyNow() - (t ? std::atof(t) : 100.0);
        pop.ring = 0.62f;
        if (const char* more = std::getenv("FVR_SHOT_POPUP_MORE"))
            pop.more = std::atoi(more);
        if (const char* hover = std::getenv("FVR_SHOT_POPUP_HOVER"))
            ui.cards[kCardPopup].mediaHover[1] = std::atoi(hover);
        if (const char* eye = std::getenv("FVR_SHOT_POPUP_EYE")) { // eye mode: the eyes at x,y (px), snapping to button n ("x,y,n")
            float ex = 0, ey = 0;
            int en = -1;
            std::sscanf(eye, "%f,%f,%d", &ex, &ey, &en);
            pop.eyes = true;
            ui.cards[kCardPopup].eyeOn = true;
            ui.cards[kCardPopup].eye = ImVec2(ex, ey);
            ui.cards[kCardPopup].eyeHover = en;
        }
        ui.wrist.cards[kCardPopup].open = true;
    }
    // FVR_SHOT_VOICE=<n>: in a made-up Discord voice channel with n people (the watch's headset button, the
    // voice card open); FVR_SHOT_VOICE_STATE=<kind> instead shows the card out of a call (discord::Voice::Kind).
    static discord::Client shotDiscord; // (never started)
    if (const char* n = std::getenv("FVR_SHOT_VOICE")) {
        ui.discord = &shotDiscord;
        discord::Voice& v = ui.voice;
        v.kind = discord::Voice::InCall;
        v.channel = "Late night VR";
        const char* names[] = { "Sprinki", "Moth", "a_very_long_display_name_here", "Pip", "Lumen", "Rook", "Kestrel", "Nova", "Wren", "Juniper", "Ash", "Fern" };
        for (int i = 0; i < std::min(std::atoi(n), 12); ++i) {
            discord::Member m;
            m.id = std::to_string(i);
            m.name = names[i];
            m.me = i == 0;
            m.speaking = i == 1 || i == 3;
            m.muted = i == 2;
            m.deafened = i == 4;
            if (i == 1)
                m.avatarUrl = "https://cdn.discordapp.com/embed/avatars/2.png"; // (Discord's stock avatar)
            v.members.push_back(m);
        }
        v.selfMute = std::getenv("FVR_SHOT_VOICE_MUTED") != nullptr;
        v.selfDeaf = std::getenv("FVR_SHOT_VOICE_DEAF") != nullptr;
        ui.voiceInView = std::getenv("FVR_SHOT_TALK") != nullptr; // (the list's chip instead of the watch's button)
        if (const char* k = std::getenv("FVR_SHOT_VOICE_STATE")) {
            v.kind = static_cast<discord::Voice::Kind>(std::atoi(k));
            v.text = v.kind == discord::Voice::Denied ? "Not authorized in Discord" : "Discord isn't running";
        }
        ui.wrist.cards[kCardVoice].floating = true;
        ui.wrist.cards[kCardVoice].open = true;
        if (const char* hover = std::getenv("FVR_SHOT_VOICE_HOVER"))
            ui.cards[kCardVoice].mediaHover[1] = std::atoi(hover);
    }
    // FVR_SHOT_TALK=1: the talking list in view (made-up people: talking, just stopped, fading, talking).
    if (std::getenv("FVR_SHOT_TALK")) {
        const double t = media::SteadyNow();
        ui.talk = { { "1", "Moth", "https://cdn.discordapp.com/embed/avatars/2.png", false, t - 2.3 }, { "2", "Pip", "", false, t - 0.8 },
            { "3", "a_very_long_display_name_here", "", true, 0 }, { "4", "Lumen", "", true, 0 } };
        ui.wrist.cards[kCardTalk].floating = ui.wrist.cards[kCardTalk].open = true;
        if (const char* look = std::getenv("FVR_SHOT_TALK_LOOK")) // (how far a look has got, 0..1)
            ui.talkLook = static_cast<float>(std::atof(look));
    }
    ui.eyesAvailable = std::getenv("FVR_SHOT_NO_EYES") == nullptr; // (screenshots: as with a Quest Pro, unless this)
    if (std::getenv("FVR_SHOT_LIST")) {
        ui.wrist.cards[kCardAlerts].open = true;
        if (const char* tab = std::getenv("FVR_SHOT_LIST_TAB"))
            ui.alertsTab = std::atoi(tab);
        if (const char* hover = std::getenv("FVR_SHOT_LIST_HOVER"))
            ui.cards[kCardAlerts].mediaHover[1] = std::atoi(hover);
        if (const char* eye = std::getenv("FVR_SHOT_LIST_EYE")) // looked at: the eyes at x,y (px), on button n ("x,y,n"; 7: the x)
            if (Ui::CardView& list = ui.cards[kCardAlerts]; std::sscanf(eye, "%f,%f,%d", &list.eye.x, &list.eye.y, &list.eyeHover) == 3)
                list.eyeOn = true;
    }
    // The Buttons card: FVR_SHOT_BUTTONS=1 open, =edit picking favorites; FVR_SHOT_BUTTONS_HOVER=<n>: on its n-th target
    // (0: the pill); FVR_SHOT_BUTTONS_SCROLL=<px>; FVR_SHOT_BUTTONS_FULL=1: one too many was starred.
    // FVR_SHOT_UNSTAR=<keys, "stats|mic">: those pressed while picking, in order.
    ui.wrist.cards[kCardButtons].floating = false;
    if (const char* keys = std::getenv("FVR_SHOT_UNSTAR")) {
        std::istringstream list(keys);
        for (std::string key; std::getline(list, key, '|');)
            dock::Toggle(ui.wrist, dock::Items(ui), key);
    }
    if (const char* b = std::getenv("FVR_SHOT_BUTTONS")) {
        ui.wrist.cards[kCardButtons].open = true;
        ui.buttonsEdit = std::string(b) == "edit";
        ui.perf.valid = true;
        ui.perf.fps = 87;
        if (const char* h = std::getenv("FVR_SHOT_BUTTONS_HOVER"))
            ui.cards[kCardButtons].mediaHover[1] = std::atoi(h);
        if (const char* at = std::getenv("FVR_SHOT_BUTTONS_SCROLL"))
            ui.buttonsScroll = static_cast<float>(std::atof(at));
        if (std::getenv("FVR_SHOT_BUTTONS_FULL"))
            ui.buttonsFullAt = 1e30;
    }
    if (g_shotStats) {
        perf::Stats& s = ui.perf;
        s.valid = true;
        s.fps = 87;
        s.avgFps = 84.6f;
        s.targetFps = 90;
        s.gpuMs = 8.9f;
        s.cpuMs = 12.4f;
        for (int i = 0; i < 180; ++i) {
            s.gpuHistory.push_back(8.0f + 2.5f * std::sin(i * 0.21f) + (i % 37 == 0 ? 6 : 0));
            s.cpuHistory.push_back(9.5f + 3.5f * std::sin(i * 0.13f + 1) + (i % 23 == 0 ? 9 : 0));
        }
        s.gpuLoad = 53;
        s.gpuTempC = 67;
        s.vramUsedGb = 5.7f;
        s.vramTotalGb = 8.0f;
        s.cpuLoad = 43;
        s.ramUsedGb = 22.6f;
        s.ramTotalGb = 31.9f;
        s.steamvrDropped = 3980;
        s.streamDropped = 12;
        s.reprojectedPct = 31.4f;
        if (!std::getenv("FVR_SHOT_NO_HEADSET")) { // the headset's own numbers (FVR_SHOT_NO_HEADSET=1: an older Quest app)
            s.hsValid = true;
            s.hsGpuPct = 49;
            s.hsCpuPct = 38;
            s.hsFps = 89;
            s.hsHz = 90;
            s.hsDecodeMs = 11.5f;
        }
    }

    const bool vr = !demo && InitVr(vr::VRApplication_Background, 1);
    DriverLink link;
    if (demo) {
        ui.tuneApplied = 1;                                      // show the finder's result
        if (!g_shotNoToast)
            ui.Changed("Applied the best settings", { { "bitrateMbps", 150.0f } }); // and an Undo toast
        for (int i = 0; i < 40; ++i) {
            FillDemo(link, i);
            io.DeltaTime = 1.0f / 60.0f;
            RenderTo(context.Get(), panel.rtv.Get(), link, ui);
        }
    } else {
        link.SetWanted(true);
        link.Start();
        // Collect ~5 s of stats so the sparklines have something to show.
        for (int i = 0; i < 250; ++i) {
            if (link.Sync()) {
                io.DeltaTime = 1.0f / 60.0f;
                RenderTo(context.Get(), panel.rtv.Get(), link, ui);
            }
            Sleep(20);
        }
    }
    if (shotYtQuery && shotYt.Searching()) { // the search's results, then their thumbnails
        ID3D11RenderTargetView* rtvs[kCardCount] = {};
        for (int k = 0; k < kCardCount; ++k)
            rtvs[k] = cardTextures[k].rtv.Get();
        for (int i = 0; i < 600; ++i) {
            ui.files.Update();
            io.DeltaTime = 1.0f / 60.0f;
            RenderTo(context.Get(), panel.rtv.Get(), link, ui, hudTexture.rtv.Get(), true, rtvs);
            bool all = !shotYt.Searching();
            for (const files::Result& r : ui.files.Results())
                all = all && thumbs::Get(r.thumb) != nullptr;
            if (all && i > 5)
                break;
            Sleep(100);
        }
        if (const char* sel = std::getenv("FVR_SHOT_YT_SEL"))
            ui.files.SelectResult(std::atoi(sel));
    }
    if (ui.files.IsOpen() && ui.files.Req().gallery) { // the photos: their thumbnails, and FVR_SHOT_PHOTO_VIEW=<n> opens the n-th on the photo card
        ui.files.Update();
        const char* view = std::getenv("FVR_SHOT_PHOTO_VIEW");
        if (view) {
            Ui::PhotoView& pv = ui.photoView;
            for (const files::Item& it : ui.files.Items())
                if (!it.folder)
                    pv.list.push_back(it.path);
            pv.index = std::clamp(std::atoi(view), 0, std::max(0, static_cast<int>(pv.list.size()) - 1));
            ui.wrist.cards[kCardPhoto].open = !pv.list.empty();
            if (std::getenv("FVR_SHOT_PHOTO_ARMED"))
                pv.deleteArmedUntil = media::SteadyNow() + 1000;
            if (const char* msg = std::getenv("FVR_SHOT_PHOTO_MSG")) {
                pv.message = msg;
                pv.messageAt = media::SteadyNow() + 1000;
            }
            if (const char* words = std::getenv("FVR_SHOT_PHOTO_CAPTION")) { // that caption being typed
                pv.captioning = pv.caretOn = true;
                pv.words.Set(words);
            }
            if (std::getenv("FVR_SHOT_PHOTO_CROP")) { // being cropped, the left hand on its top right corner
                pv.cropping = true;
                pv.part = { 0.18f, 0.12f, 0.8f, 0.85f };
                pv.cropGrab[0] = 2 | 4;
            }
            if (const char* hover = std::getenv("FVR_SHOT_PHOTO_HOVER"))
                ui.cards[kCardPhoto].mediaHover[1] = std::atoi(hover);
        }
        ID3D11RenderTargetView* rtvs[kCardCount] = {};
        for (int k = 0; k < kCardCount; ++k)
            rtvs[k] = cardTextures[k].rtv.Get();
        for (int i = 0; i < 300; ++i) {
            io.DeltaTime = 1.0f / 60.0f;
            RenderTo(context.Get(), panel.rtv.Get(), link, ui, hudTexture.rtv.Get(), true, rtvs);
            bool all = true;
            int n = 0;
            for (const files::Item& it : ui.files.Items())
                if (!it.folder && n++ < 16)
                    all = all && thumbs::Get("file:" + std::string(reinterpret_cast<const char*>(it.path.u8string().c_str()))) != nullptr;
            if (const std::filesystem::path* p = view ? ui.photoView.Current() : nullptr)
                all = all && thumbs::Get("big:" + std::string(reinterpret_cast<const char*>(p->u8string().c_str()))) != nullptr;
            if (all && i > 5)
                break;
            Sleep(50);
        }
    }
    if (ui.popup.phase == Ui::Popup::Card) // the opened pop-up's picture link: wait for it (up to 10 s)
        if (const alerts::Alert* al = alertStore.Find(ui.popup.id)) {
            const std::string key = "web:" + alerts::ImageLink(al->body);
            for (int i = 0; key.size() > 4 && i < 200 && !thumbs::Get(key) && !thumbs::Failed(key); ++i)
                Sleep(50);
        }
    for (int i = 0; i < 8; ++i) { // a few frames so layout settles (auto-sized cards take a couple)
        io.DeltaTime = 1.0f / 60.0f;
        if (g_shotHover >= 0 && g_shotHover < 3 && ui.watchButtons[g_shotHover].z > 0) { // --hover: the pointer dot on it too
            const ImVec4& b = ui.watchButtons[g_shotHover];
            ui.cursorOn = true;
            ui.cursor = ImVec2((b.x + b.z) * 0.5f + 6, (b.y + b.w) * 0.5f + 4);
            ui.cursorDepth = 0.03f;
        }
        // The Files card's selection rectangle (FVR_SHOT_FILES_RECT="x0,y0,x1,y1", card pixels,
        // shown mid-drag) and its menu (FVR_SHOT_FILES_MENU="x,y", on the file there;
        // FVR_SHOT_FILES_MENU_HOVER=<n>: the pointer on its n-th item). Once the list is laid out.
        if (ui.files.IsOpen())
            ui.files.Update(); // (lists the folder, like RunOverlay's loop does)
        if (i == 2 && ui.files.IsOpen()) {
            float a = 0, b = 0, c = 0, d = 0;
            if (const char* r = std::getenv("FVR_SHOT_FILES_RECT"); r && sscanf_s(r, "%f,%f,%f,%f", &a, &b, &c, &d) == 4) {
                ui.files.DragStart(ImVec2(a, b));
                ui.files.DragMove(ImVec2(c, d));
            }
            if (const char* m = std::getenv("FVR_SHOT_FILES_MENU"); m && sscanf_s(m, "%f,%f", &a, &b) == 2) {
                int row = -1;
                for (const files::Target& t : ui.files.targets)
                    if (t.kind == files::Spot::Row && a >= t.rect.x && a <= t.rect.z && b >= t.rect.y && b <= t.rect.w)
                        row = t.index;
                ui.files.OpenMenu(ImVec2(a, b), row);
            }
        }
        if (i >= 3)
            if (const char* mh = std::getenv("FVR_SHOT_FILES_MENU_HOVER"))
                for (int t = 0; t < static_cast<int>(ui.files.targets.size()); ++t)
                    if (ui.files.targets[t].kind == files::Spot::Menu && ui.files.targets[t].index == std::atoi(mh))
                        ui.cards[kCardFiles].mediaHover[1] = t;
        addonHost.Update();
        ID3D11RenderTargetView* rtvs[kCardCount] = {};
        for (int k = 0; k < kCardCount; ++k)
            rtvs[k] = cardTextures[k].rtv.Get();
        RenderTo(context.Get(), panel.rtv.Get(), link, ui, hudTexture.rtv.Get(), true, rtvs);
    }
    if (const char* anim = std::getenv("FVR_SHOT_ANIM")) { // 40 frames at 30 a second, real time: something changes at frame 5
        // (and back at frame 22): out_anim_000_w.png (the watch) and _<card>.png, to make GIFs of the small animations.
        const std::string what = anim;
        ID3D11RenderTargetView* rtvs[kCardCount] = {};
        for (int k = 0; k < kCardCount; ++k)
            rtvs[k] = cardTextures[k].rtv.Get();
        const double start = media::SteadyNow();
        for (int i = 0; i < 40; ++i) {
            while (media::SteadyNow() - start < i / 30.0)
                Sleep(1);
            if (i == 5 || i == 22) {
                const bool there = i == 5;
                if (what == "page")
                    ui.watchPage = there ? Ui::PageVoice : Ui::PageNone;
                else if (what == "tab")
                    ui.alertsTab = there ? 2 : 0;
                else if (what == "soundpage")
                    ui.soundPage = there ? 1 : 0;
                else if (what == "edit")
                    ui.soundEdit = there;
                else if (what == "follow")
                    ui.wrist.deskFollow = !ui.wrist.deskFollow;
                else if (what == "photo" && !ui.photoView.list.empty())
                    ui.photoView.index = (ui.photoView.index + (there ? 1 : -1) + static_cast<int>(ui.photoView.list.size())) % static_cast<int>(ui.photoView.list.size());
                else if (what == "full" && there) { // tried one more favorite than fits
                    ui.buttonsEdit = true;
                    ui.buttonsFullAt = media::SteadyNow();
                } else if (what == "ask" && !ui.sounds.empty()) { // a pad waiting for its second tap
                    ui.soundEdit = true;
                    ui.soundAsk = there ? ui.sounds[0].file : "";
                }
                else if (what == "buttonsedit")
                    ui.buttonsEdit = there;
                else if (what == "star") { // the second button on the watch comes off (and goes back on)
                    static std::string key;
                    const std::vector<dock::Item> items = dock::Items(ui);
                    int n = 0;
                    if (there)
                        for (const dock::Item& it : items)
                            if (it.docked && n++ == 1)
                                key = it.key;
                    if (!key.empty())
                        dock::Toggle(ui.wrist, items, key);
                }
                else if (what == "talk" && !ui.voice.members.empty())
                    for (auto& m : ui.voice.members)
                        m.speaking = !m.speaking;
            }
            io.DeltaTime = 1.0f / 30.0f;
            RenderTo(context.Get(), panel.rtv.Get(), link, ui, hudTexture.rtv.Get(), true, rtvs);
            char n[32];
            snprintf(n, sizeof(n), "_anim_%03d", i);
            const std::string stem = out.stem().string() + n;
            SavePng(device.Get(), context.Get(), hudTexture.texture.Get(), out.parent_path() / (stem + "_w.png"));
            for (int k = 0; k < kCardCount; ++k)
                if (ui.wrist.cards[k].open)
                    SavePng(device.Get(), context.Get(), cardTextures[k].texture.Get(), out.parent_path() / (stem + "_c" + std::to_string(k) + ".png"));
        }
    }
    if (const char* t = std::getenv("FVR_SHOT_DESKTEST"))
        RunDeskTest(device.Get(), context.Get(), out.parent_path() / (out.stem().string() + ".txt"), *t == '2');
    if (std::getenv("FVR_SHOT_MOVES")) { // a made-up hand stretches the watch and pulls Sounds off and back: out_000_w.png / _p.png, and out.txt
        WatchMoves moves;
        moves.Start(device.Get(), ui);
        std::ofstream log(out.parent_path() / (out.stem().string() + ".txt"));
        float hx = 0.10f, hy = 0, hz = 0.06f, u = 0, v = 0; // the hand (meters, the watch's middle is 0,0), and where its laser is on the watch
        const bool under = std::string(std::getenv("FVR_SHOT_MOVES")) == "down"; // Sounds pulled down and under the watch instead
        const bool room = std::string(std::getenv("FVR_SHOT_MOVES")) == "room"; // ... or carried off and let go in the room (it grows back)
        bool down = false;
        ui.watchLevel = 1;
        ui.wrist.watchSize = 1;
        constexpr float dt = 1 / 90.0f, width = 0.13f;
        double clock = 0;
        const double wallStart = media::SteadyNow();
        for (int i = 0; i < 540; ++i, clock += dt) {
            const float t = i * dt;
            while (room && media::SteadyNow() - wallStart < clock) // (paced to the real clock: the grow-back runs on it, for a GIF at its real speed)
                Sleep(1);
            WatchMoves::Frame f;
            f.dt = dt;
            f.watch = f.hand[1] = f.aims[1] = true;
            f.widthM = width * g_watchZoom;
            f.wearerPose = f.overlay = f.tip[1] = f.head = { { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 } } };
            f.headValid = true;
            f.head.m[2][3] = 0.4f;
            const float px = f.widthM / kHudWidth;
            auto ease = [&](float a, float b) { const float k = std::clamp((t - a) / (b - a), 0.0f, 1.0f); return k * k * (3 - 2 * k); };
            int grab = -1;
            if (t < 2.4f) { // the corner: out to large, then in to small, then back to medium
                const float way = ease(0.2f, 0.6f) * 0.05f - ease(0.9f, 1.4f) * 0.13f + ease(1.7f, 2.1f) * 0.08f;
                static float x0 = 0, y0 = 0;
                if (i == 9) {
                    x0 = (ui.hudCards[0].z - 320) * px, y0 = (ui.hudCards[0].w - kHudAnchorY) * px;
                    grab = kWatchCorner;
                }
                u = 320 + (x0 + way * 0.35f) / px, v = kHudAnchorY + (y0 + way) / px;
                down = i >= 9 && t < 2.2f;
            } else { // Sounds: pulled up and to the right, carried out, let go near the watch again
                const ImVec4& b = ui.watchButtons[kWatchSound];
                static float sx = 0, sy = 0;
                if (i == 225) {
                    sx = ((b.x + b.z) * 0.5f - 320) * px, sy = (kHudHeight * 0.5f - (b.y + b.w) * 0.5f) * px;
                    grab = kWatchSound;
                }
                const float out_ = ease(2.6f, 3.5f), back = room ? 0.0f : ease(4.2f, 4.9f);
                hx = sx + 0.16f * (out_ - back), hy = sy + 0.12f * (out_ - back);
                if (under) // (it stays on the watch while it holds on; it can go under once it's off)
                    hx = sx, hy = sy - 0.07f * (out_ - back), hz = 0.06f - 0.1f * (out_ - back);
                down = i >= 225 && t < 5.1f;
            }
            f.tip[1].m[0][3] = hx;
            f.tip[1].m[1][3] = hy;
            f.tip[1].m[2][3] = hz;
            f.trigger[1] = down ? 1.0f : 0.0f;
            f.u[1] = u;
            f.v[1] = v;
            if (grab >= 0)
                log << "# grab " << grab << " " << moves.Grab(ui, f, 1, grab) << "\n";
            const WatchMoves::Result r = moves.Update(ui, f);
            if (r.press >= 0 || r.open >= 0 || r.save || r.buzz[0] || r.buzz[1])
                log << "# t " << t << " press " << r.press << " open " << r.open << " save " << r.save << " buzz " << r.buzz[0] << r.buzz[1] << " size " << ui.wrist.watchSize << "\n";
            ID3D11RenderTargetView* none[kCardCount] = {};
            RenderTo(context.Get(), nullptr, link, ui, hudTexture.rtv.Get(), false, none, moves.Target(ui));
            if (i % 3)
                continue;
            char n[16];
            snprintf(n, sizeof(n), "_%03d", i / 3);
            SavePng(device.Get(), context.Get(), hudTexture.texture.Get(), out.parent_path() / (out.stem().string() + n + "_w.png"));
            if (ui.pull.phase)
                SavePng(device.Get(), context.Get(), moves.Texture().texture.Get(), out.parent_path() / (out.stem().string() + n + "_p.png"));
            log << i / 3 << " " << g_watchZoom << " " << ui.watchLevel << " " << ui.pull.phase << " " << moves.At()[0] << " " << moves.At()[1] << " " << moves.Roll() << " " << hx << " " << hy << " "
                << r.lean.m[0][1] << " " << r.lean.m[2][0] << " " << r.lean.m[2][1] << " " << ui.hudCards[0].z << " " << ui.hudCards[0].w << " " << u << " " << v << " " << down << " " << ui.pull.stretch << "\n";
        }
    }
    bool ok = SavePng(device.Get(), context.Get(), panel.texture.Get(), out);
    if (addonHost.HasHud() || ui.wrist.watch) { // the wrist display too, next to it
        std::filesystem::path hudOut = out;
        hudOut.replace_filename(out.stem().string() + "_wrist.png");
        ok = SavePng(device.Get(), context.Get(), hudTexture.texture.Get(), hudOut) && ok;
    }
    for (int k = 0; k < kCardCount; ++k) {
        if (!ui.wrist.cards[k].open)
            continue;
        std::filesystem::path cardOut = out;
        cardOut.replace_filename(out.stem().string() + (k == kCardStats ? "_stats.png" : k == kCardMedia ? "_media.png" : k == kCardSound ? "_sound.png" : k == kCardFiles ? "_files.png" : k == kCardKeyboard ? "_keys.png" : k == kCardPhoto ? "_photo.png" : k == kCardPopup ? "_popup.png" : k == kCardAlerts ? "_list.png" : k == kCardVoice ? "_voice.png" : k == kCardTalk ? "_talk.png" : k == kCardButtons ? "_buttons.png" : k == kCardWindows ? "_windows.png" : k == kCardAddon ? "_panel.png" : "_panel" + std::to_string(k - kCardAddon + 1) + ".png"));
        ok = SavePng(device.Get(), context.Get(), cardTextures[k].texture.Get(), cardOut) && ok;
    }
    if (ui.desk) {
        int i = 0;
        for (const auto& w : ui.desk->Windows())
            if (w->picture.texture)
                SavePng(device.Get(), context.Get(), w->picture.texture.Get(), out.parent_path() / (out.stem().string() + "_desk" + std::to_string(i++) + ".png"));
        for (const Extra& e : ui.extras) {
            ComPtr<ID3D11Resource> target;
            ComPtr<ID3D11Texture2D> texture;
            e.rtv->GetResource(&target);
            if (SUCCEEDED(target.As(&texture)))
                SavePng(device.Get(), context.Get(), texture.Get(), out.parent_path() / (out.stem().string() + (e.id < 0 ? "_deskbar.png" : "_desknote.png")));
        }
        ui.desk->Stop();
    }
    link.Stop();
    ImGui_ImplDX11_Shutdown();
    ImGui::DestroyContext();
    if (vr)
        vr::VR_Shutdown();
    return ok ? 0 : 2;
}

} // namespace panel
