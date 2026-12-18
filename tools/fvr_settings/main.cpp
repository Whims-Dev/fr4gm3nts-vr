// fvr_settings - the FragmentsVR settings panel.
//
// Normally started by the driver when SteamVR starts: it adds a "FragmentsVR" tab to
// the SteamVR dashboard, used with the controller laser. Other modes:
//   fvr_settings.exe --desktop                       the same panel in a desktop window
//   fvr_settings.exe --vrview                        desktop mirror of the headset (our VR View)
//   fvr_settings.exe --screenshot out.png [--page N]  render one page to a PNG (for checking the design)
//   ... --demo --wrist-replay <VRChat log> --at 2026.11.28-23:51:25  with the wrist display as the
//       add-ons drew it at that moment of the log (saved as out_wrist.png)
//
// The driver owns every setting (see driver/src/live_settings.*); this app only shows
// them and sends changes, through SteamVR's driver debug channel:
//   "settings"          -> key|group|label|unit|kind|min|max|value|live|default|description lines
//   "set <key> <value>" -> "ok" or "error: ..."
//   "stats"             -> key=value lines (frame rate, bitrate, connection, ...)
//
// It only redraws while visible (and flushes each frame), so it costs nothing when the
// dashboard is closed.

#include "panel.h"
#include "photo.h"
#include "discord_voice.h"

using namespace panel;

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR args, int)
{
    const std::wstring a = args ? args : L"";
    const size_t restart = a.find(L"--restart-steamvr");
    if (restart != std::wstring::npos) {
        OpenLog(L"fvr_restart.log");
        // --restart-steamvr "<SteamVR folder>" [--close-pid N]
        DWORD gamePid = 0;
        std::wstring rest = a.substr(restart + 17);
        const size_t cp = rest.find(L"--close-pid");
        if (cp != std::wstring::npos) {
            gamePid = static_cast<DWORD>(_wtoi(rest.c_str() + cp + 11));
            rest = rest.substr(0, cp);
        }
        rest.erase(0, rest.find_first_not_of(L" \""));
        rest.erase(rest.find_last_not_of(L" \"") + 1);
        return RunRestartSteamVr(rest, gamePid);
    }
    if (a.find(L"--test-crash") != std::wstring::npos) { // checks the crash report: log line + "<date time> Panel.dmp/.txt" in Documents\FragmentsVR\Crash reports
        OpenLog(L"fvr_crash_test.log");
        Log("test-crash: crashing on purpose");
        *static_cast<volatile int*>(nullptr) = 1;
        return 0;
    }
    if (a.find(L"--vrview") != std::wstring::npos) {
        OpenLog(L"fvr_vrview.log");
        return RunVrView(inst);
    }
    OpenLog(L"fvr_settings.log");
    if (a.find(L"--desktop") != std::wstring::npos)
        return RunDesktop(inst);
    if (a.find(L"--test-gpulog") != std::wstring::npos) { // the log's gpu: lines for 15 s (every 3 s busy, 5 s calm), to fvr_gpulog_test.log
        OpenLog(L"fvr_gpulog_test.log");
        perf::GpuLog gpuLog;
        gpuLog.Start(Log, 3, 5);
        Sleep(15500);
        return 0;
    }
    if (a.find(L"--test-updater") != std::wstring::npos) {
        // Check, download and verify against FVR_UPDATE_API (see updater.cpp); prints to fvr_updater_test.log, never installs.
        OpenLog(L"fvr_updater_test.log");
        Log("IsNewer 0.2.0-beta>0.1.0-beta %d, 0.1.0>0.1.0-beta %d, 0.1.0-beta>0.1.0 %d, 0.1.0-beta10>0.1.0-beta9 %d, same %d",
            Updater::IsNewer("0.2.0-beta", "0.1.0-beta"), Updater::IsNewer("0.1.0", "0.1.0-beta"),
            Updater::IsNewer("0.1.0-beta", "0.1.0"), Updater::IsNewer("0.1.0-beta10", "0.1.0-beta9"), Updater::IsNewer("0.1.0-beta", "0.1.0-beta"));
        g_updater.AllowPanelOnly();
        g_updater.CheckNow();
        for (int i = 0; i < 200 && g_updater.Get().state == Updater::State::Checking; ++i)
            Sleep(100);
        Updater::Snapshot s = g_updater.Get();
        Log("panel only: %d", s.panelOnly);
        Log("check: state %d latest '%s' error '%s' page '%s' notes '%.60s'", (int)s.state, s.latest.c_str(), s.error.c_str(), s.pageUrl.c_str(), s.notes.c_str());
        if (s.state == Updater::State::Available) {
            g_updater.Download();
            for (int i = 0; i < 600 && g_updater.Get().state == Updater::State::Downloading; ++i)
                Sleep(100);
            s = g_updater.Get();
            Log("download: state %d error '%s' progress %.2f", (int)s.state, s.error.c_str(), s.progress);
        }
        return 0;
    }
    if (const size_t ts = a.find(L"--test-store"); ts != std::wstring::npos) {
        // --test-store <folder>: loads the store list (FVR_STORE_URL, see store.cpp) and installs every entry into <folder>.
        OpenLog(L"fvr_store_test.log");
        std::wstring folder = a.substr(ts + 12);
        folder.erase(0, folder.find_first_not_of(L" \""));
        folder.erase(folder.find_last_not_of(L" \"") + 1);
        std::filesystem::create_directories(folder);
        g_store.Refresh();
        for (int i = 0; i < 200 && g_store.Get().state == Store::State::Loading; ++i)
            Sleep(100);
        Store::Snapshot s = g_store.Get();
        Log("list: state %d, %d entries, error '%s'", (int)s.state, (int)s.entries.size(), s.error.c_str());
        for (const StoreEntry& e : s.entries) {
            g_store.Install(e, folder);
            Sleep(300);
            for (int i = 0; i < 300 && !g_store.Get().busyFile.empty(); ++i)
                Sleep(100);
            const Store::Snapshot r = g_store.Get();
            Log("install %s v%s: %s%s", e.file.c_str(), e.version.c_str(), r.messageBad ? "FAILED: " : "", r.message.c_str());
        }
        Log("safe names: '../x.lua' %d, 'a.lua' %d, 'a b.lua' %d, 'a.exe' %d", Store::SafeFileName("../x.lua"), Store::SafeFileName("a.lua"),
            Store::SafeFileName("a b.lua"), Store::SafeFileName("a.exe"));
        return 0;
    }
    if (const size_t tp = a.find(L"--test-photo"); tp != std::wstring::npos) {
        // --test-photo <folder>: the popped-out photo's buttons and its burst, as PNGs (no SteamVR).
        std::wstring dir = a.substr(tp + 12);
        dir.erase(0, dir.find_first_not_of(L" \""));
        dir.erase(dir.find_last_not_of(L" \"") + 1);
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        photo::Camera cam;
        if (!cam.TestRender(dir))
            return 2;
        // Captions: on the test's GIF and on card pictures, short and long.
        const std::string longer = "When you finally get the viewfinder to make a GIF and everybody in the world walks through it";
        const std::filesystem::path out(dir);
        return !caption::Make(out / "clip.gif", "Text Here", out / "caption.gif").empty() &&
               !caption::Make(out / "card_plain.png", longer, out / "caption_long.png").empty() &&
               !caption::Make(out / "develop_100.png", "Text Here", out / "caption_short.png").empty() &&
               // Crops; and an extra.gif put there (one that clears, see-through, interlaced...) goes through both.
               !caption::Crop(out / "clip.gif", { 0.25f, 0.1f, 0.9f, 0.75f }, out / "crop.gif").empty() &&
               !caption::Crop(out / "caption.gif", { 0.25f, 0.1f, 0.9f, 0.75f }, out / "crop_caption.gif").empty() &&
               !caption::Crop(out / "card_plain.png", { 0.25f, 0.1f, 0.9f, 0.75f }, out / "crop.png").empty() &&
               (!std::filesystem::exists(out / "extra.gif") ||
                   (!caption::Crop(out / "extra.gif", { 0.25f, 0.1f, 0.9f, 0.75f }, out / "extra_crop.gif").empty() &&
                       !caption::Make(out / "extra.gif", "Text Here", out / "extra_caption.gif").empty())) ? 0 : 3;
    }
    if (const size_t tm = a.find(L"--test-mirror"); tm != std::wstring::npos) {
        std::wstring dir = a.substr(tm + 13);
        dir.erase(0, dir.find_first_not_of(L" \""));
        dir.erase(dir.find_last_not_of(L" \"") + 1);
        OpenLog(L"fvr_mirror_test.log");
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        return photo::TestMirror(dir) ? 0 : 2;
    }
    if (const size_t tb = a.find(L"--test-bundled"); tb != std::wstring::npos) {
        // --test-bundled <bundled folder>: starts the add-on host with that bundled folder (user folder: FVR_ADDONS_DIR) and logs what it did.
        OpenLog(L"fvr_bundled_test.log");
        std::wstring dir = a.substr(tb + 14);
        dir.erase(0, dir.find_first_not_of(L" \""));
        dir.erase(dir.find_last_not_of(L" \"") + 1);
        addons::Host host;
        host.SetLogger([](const std::string& line) { Log("%s", line.c_str()); });
        host.Start(dir);
        Log("started");
        // The plugin setup, live: the VRChat add-on follows the real log and the others get its events.
        // Updates as the panel's loop makes them (~64 a second), for at least 0.9 s and until every add-on
        // has caught up on its log and events (at most a minute); the slowest Update is the panel's worst hitch.
        auto show = [&](const char* label) {
            LARGE_INTEGER freq{}, start{}, t0{}, t1{};
            QueryPerformanceFrequency(&freq);
            QueryPerformanceCounter(&start);
            double slowest = 0, elapsed = 0;
            int updates = 0;
            auto catching = [&] {
                for (const auto& addon : host.List())
                    if (addon->L && addon->catchUp != 0)
                        return true;
                return false;
            };
            double caughtUpAt = -1; // (then 0.3 s more, so on_update has run since)
            while (elapsed < 60 && (elapsed < 0.9 || caughtUpAt < 0 || elapsed < caughtUpAt + 0.3)) {
                if (caughtUpAt < 0 && !catching())
                    caughtUpAt = elapsed;
                QueryPerformanceCounter(&t0);
                host.Update();
                QueryPerformanceCounter(&t1);
                const double ms = (t1.QuadPart - t0.QuadPart) * 1000.0 / freq.QuadPart;
                slowest = std::max(slowest, ms);
                if (ms > 15)
                    Log("slow update: %.1f ms (update %d)", ms, updates);
                ++updates;
                Sleep(15);
                elapsed = (t1.QuadPart - start.QuadPart) / static_cast<double>(freq.QuadPart);
            }
            Log("--- %s (%d updates in %.1f s, the slowest %.1f ms)", label, updates, elapsed, slowest);
            for (const auto& addon : host.List()) {
                std::string hud;
                for (const auto& l : addon->hud)
                    hud += " | " + l.text;
                Log("%s: %s%s%s%s", addon->fileName.c_str(), addon->L ? "running" : "stopped", addon->waiting.empty() ? "" : (" (waiting for " + addon->waiting + ")").c_str(),
                    addon->error.empty() ? "" : (" ERROR " + addon->error).c_str(), (hud + (addon->note.empty() ? "" : "  NOTE: " + addon->note)).c_str());
            }
            for (const std::string& line : host.SourceStatus())
                Log("source %s", line.c_str());
        };
        show("after start");
        for (const auto& addon : host.List())
            if (addon->fileName == "vrchat.lua") {
                host.SetEnabled(*addon, false);
                show("vrchat.lua turned off");
                host.SetEnabled(*addon, true);
                show("vrchat.lua turned on again");
                break;
            }
        return 0;
    }
    if (a.find(L"--discord-test") != std::wstring::npos) {
        // --discord-test: connect to Discord (asking to Authorize the first time) and log what the voice
        // channel looks like for 3 minutes (counts and states only, no names), in fvr_discord_test.log.
        OpenLog(L"fvr_discord_test.log");
        discord::Client client;
        client.Start();
        uint64_t seen = 0;
        for (int i = 0; i < 1800; ++i) {
            Sleep(100);
            if (client.Version() == seen)
                continue;
            seen = client.Version();
            const discord::Voice v = client.Get();
            int speaking = 0, muted = 0, avatars = 0;
            for (const auto& m : v.members)
                speaking += m.speaking, muted += m.muted, avatars += !m.avatarUrl.empty();
            Log("test: kind %d, \"%s\", %zu in the channel (%d speaking, %d muted, %d avatars), me muted %d deafened %d",
                (int)v.kind, v.text.c_str(), v.members.size(), speaking, muted, avatars, (int)v.selfMute, (int)v.selfDeaf);
        }
        client.Stop();
        return 0;
    }
    const size_t addonTest = a.find(L"--test-addons");
    if (addonTest != std::wstring::npos) {
        // --test-addons "<VRChat log>": run the bundled add-ons over it (see addons::Host::TestRun).
        OpenLog(L"fvr_addon_test.log");
        std::wstring file = a.substr(addonTest + 13);
        file.erase(0, file.find_first_not_of(L" \""));
        file.erase(file.find_last_not_of(L" \"") + 1);
        addons::Host host;
        host.SetLogger([](const std::string& line) { Log("%s", line.c_str()); });
        host.SetDevices([] { // (no SteamVR here: two made-up devices, so fvr.devices() can be tried)
            addons::DeviceInfo hmd{ "headset", "", "Test headset", "TEST-HMD", 0.62f, false, true };
            addons::DeviceInfo foot{ "tracker", "left_foot", "Test tracker", "TEST-LEFT_FOOT", 0.08f, false, true };
            return std::vector<addons::DeviceInfo>{ hmd, foot };
        });
        host.TestRun(ExeDir() / "addons", file);
        return 0;
    }
    const size_t shot = a.find(L"--screenshot");
    if (shot != std::wstring::npos) {
        // --screenshot <path> [--page N] [--vr]
        std::wistringstream in(a.substr(shot + 12));
        std::wstring path;
        in >> path;
        int page = 0;
        const size_t pp = a.find(L"--page");
        if (pp != std::wstring::npos)
            page = std::clamp(_wtoi(a.c_str() + pp + 6), 0, IM_ARRAYSIZE(kPages) - 1);
        const float size = a.find(L"--vr") != std::wstring::npos ? 26.0f : 18.0f;
        const size_t bd = a.find(L"--breakdown");
        const int breakdown = bd == std::wstring::npos ? -1 : std::clamp(_wtoi(a.c_str() + bd + 11), 0, 3);
        g_demoHealthy = a.find(L"--healthy") != std::wstring::npos;
        g_demoOldQuest = a.find(L"--old-quest") != std::wstring::npos;
        g_demoNoMic = a.find(L"--no-mic") != std::wstring::npos;
        g_shotStore = a.find(L"--demo-store") != std::wstring::npos;
        if (const size_t du = a.find(L"--demo-update"); du != std::wstring::npos)
            g_shotUpdate = _wtoi(a.c_str() + du + 13);
        g_shotNoToast = a.find(L"--no-toast") != std::wstring::npos;
        if (const size_t be = a.find(L"--bind-edit"); be != std::wstring::npos) // Play space page with the controls editor open
            g_shotBindEdit = std::clamp(_wtoi(a.c_str() + be + 11), 0, 3);
        g_shotFloor = a.find(L"--floor") != std::wstring::npos;
        if (const size_t sc = a.find(L"--scroll"); sc != std::wstring::npos)
            g_shotScroll = _wtoi(a.c_str() + sc + 8);
        g_shotNoWatch = a.find(L"--no-watch") != std::wstring::npos;
        g_shotNoMedia = a.find(L"--no-media") != std::wstring::npos;
        g_shotLyrics = a.find(L"--lyrics") != std::wstring::npos;
        g_shotNoArt = a.find(L"--no-art") != std::wstring::npos;
        g_shotMediaCard = a.find(L"--media-card") != std::wstring::npos;
        g_shotSoundCard = a.find(L"--sound-card") != std::wstring::npos;
        if (const size_t wb = a.find(L"--watch-buttons "); wb != std::wstring::npos)
            g_shotWatchButtons = _wtoi(a.c_str() + wb + 16);
        g_shotStats = a.find(L"--stats") != std::wstring::npos;
        if (const size_t pr = a.find(L"--press "); pr != std::wstring::npos) {
            std::wistringstream pin(a.substr(pr + 8));
            std::wstring id;
            pin >> id;
            g_shotPress = Utf8String(id.c_str());
        }
        g_shotFloating = a.find(L"--floating") != std::wstring::npos;
        if (const size_t hv = a.find(L"--hover"); hv != std::wstring::npos)
            g_shotHover = _wtoi(a.c_str() + hv + 7);
        // --wrist-replay <VRChat log> --at 2026.11.28-23:51:25: the wrist display as the
        // bundled add-ons drew it at that moment of the log.
        const size_t wr = a.find(L"--wrist-replay");
        const size_t at = a.find(L"--at");
        if (wr != std::wstring::npos && at != std::wstring::npos) {
            std::wistringstream logIn(a.substr(wr + 14));
            logIn >> g_wristReplayLog;
            std::tm tm{};
            if (swscanf_s(a.c_str() + at + 4, L" %d.%d.%d-%d:%d:%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
                    &tm.tm_hour, &tm.tm_min, &tm.tm_sec) == 6) {
                tm.tm_year -= 1900;
                tm.tm_mon -= 1;
                tm.tm_isdst = -1;
                g_wristReplayAt = static_cast<double>(std::mktime(&tm));
            }
        }
        return RunScreenshot(path, page, size, a.find(L"--demo") != std::wstring::npos, breakdown);
    }
    return RunOverlay();
}
