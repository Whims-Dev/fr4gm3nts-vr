// Overview page: headset card, stat cards, resource breakdowns, troubleshooting, updates, body view.

#include "panel.h"

#include <array>
#include <vector>

namespace panel {

// Which of our own pieces a process is, for labels in the breakdowns.
static const char* ProcessRole(const std::string& exe)
{
    std::string e = exe;
    for (char& ch : e)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (e == "vrserver.exe")
        return "SteamVR + FragmentsVR driver";
    if (e == "fvr_settings.exe")
        return "FragmentsVR panel / VR View";
    if (e.rfind("vr", 0) == 0 && (e == "vrcompositor.exe" || e == "vrmonitor.exe" || e == "vrdashboard.exe" || e == "vrwebhelper.exe" ||
                                    e == "vrstartup.exe"))
        return "SteamVR";
    return nullptr;
}

// Full-panel overlay listing what a chip's number is made of, grouped by app.
void DrawBreakdown(DriverLink& link, Ui& ui)
{
    if (ui.breakdown < 0)
        return;
    const SystemSnapshot& sys = link.system;
    const int kind = ui.breakdown;
    const char* titles[4] = { "CPU", "RAM", "GPU", "VRAM" };
    const char* notes[4] = {
        "Share of all CPU cores, averaged over the last 2 seconds.",
        "Memory each app is using right now (its working set).",
        "How busy each app keeps the GPU's busiest engine, like Task Manager.",
        "Video memory each app has on the graphics card right now.",
    };
    auto metric = [&](const ProcInfo& p) { return kind == 0 ? p.cpu : kind == 1 ? p.ramMb : kind == 2 ? p.gpu : p.vramMb; };
    const bool percent = kind == 0 || kind == 2;
    auto fmt = [&](float v, char* out, size_t n) {
        if (percent)
            snprintf(out, n, "%.1f%%", v);
        else if (v >= 1024.0f)
            snprintf(out, n, "%.2f GB", v / 1024.0f);
        else
            snprintf(out, n, "%.0f MB", v);
    };

    // Group by app name: Discord's five processes are one row "Discord.exe x5".
    struct Group
    {
        std::string name;
        int count = 0;
        float value = 0;
    };
    std::map<std::string, Group> groups;
    for (const ProcInfo& p : sys.procs) {
        Group& g = groups[p.name];
        g.name = p.name;
        ++g.count;
        g.value += metric(p);
    }
    std::vector<Group> rows;
    for (auto& [_, g] : groups)
        if (g.value > (percent ? 0.05f : 1.0f))
            rows.push_back(g);
    std::sort(rows.begin(), rows.end(), [](const Group& a, const Group& b) { return a.value > b.value; });
    // What the listed processes don't account for: Windows' own protected processes
    // (which apps can't measure one by one), the kernel and the graphics driver.
    {
        float listed = 0;
        for (const ProcInfo& p : sys.procs)
            listed += metric(p);
        const float total = kind == 0 ? sys.cpu : kind == 1 ? sys.ramUsedMb : kind == 2 ? sys.gpu : sys.vramUsedMb;
        const float rest = total - listed;
        if (rest > (percent ? 0.5f : 64.0f))
            rows.push_back({ "Windows + protected processes", 0, rest });
    }

    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 0.55f));
    ImGui::Begin("##breakdown", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleColor();
    const float w = std::min(io.DisplaySize.x - 120 * S(), 960 * S()), h = io.DisplaySize.y - 110 * S();
    const ImVec2 cardPos((io.DisplaySize.x - w) * 0.5f, (io.DisplaySize.y - h) * 0.5f);
    ImGui::SetCursorScreenPos(cardPos);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.07f, 0.08f, 0.11f, 0.98f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(col::Accent.x, col::Accent.y, col::Accent.z, 0.35f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(28 * S(), 22 * S()));
    ImGui::BeginChild("card", ImVec2(w, h), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar);
    const bool cardHovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);

    GlitchText(g_fonts.semibold, g_fonts.base * 1.6f, titles[kind]);
    {
        char total[64];
        if (kind == 0)
            snprintf(total, sizeof(total), "%.0f%% of all cores", sys.cpu);
        else if (kind == 1)
            snprintf(total, sizeof(total), "%.1f of %.0f GB in use", sys.ramUsedMb / 1024.0f, sys.ramTotalMb / 1024.0f);
        else if (kind == 2)
            snprintf(total, sizeof(total), "%.0f%% busy", sys.gpu);
        else
            snprintf(total, sizeof(total), "%.1f of %.0f GB in use", sys.vramUsedMb / 1024.0f, std::round(sys.vramTotalMb / 1024.0f));
        ImGui::SameLine(0, 18 * S());
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + g_fonts.base * 0.45f);
        Text(g_fonts.semibold, g_fonts.base, col::Accent, total);
    }
    Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim, notes[kind]);
    ImGui::Dummy(ImVec2(0, 8 * S()));

    const float inner = ImGui::GetContentRegionAvail().x;
    const float listH = ImGui::GetContentRegionAvail().y - 60 * S();
    ImGui::BeginChild("rows", ImVec2(inner, listH), ImGuiChildFlags_None);
    const float top = rows.empty() ? 1.0f : std::max(rows.front().value, 0.001f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float rowH = g_fonts.base * 1.9f;
    if (rows.empty())
        Text(g_fonts.regular, g_fonts.base, col::Dim, "Collecting... (give it a couple of seconds)");
    for (const Group& g : rows) {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const char* role = ProcessRole(g.name);
        const ImVec4 c = role ? col::Accent : col::Text;
        if (role)
            dl->AddRectFilled(p, ImVec2(p.x + inner - 14 * S(), p.y + rowH - 4 * S()), U32(col::Accent, 0.07f), 8 * S());
        // name (+ how many processes), role tag, bar, value
        char name[160];
        if (g.count > 1)
            snprintf(name, sizeof(name), "%s  x%d", g.name.c_str(), g.count);
        else
            snprintf(name, sizeof(name), "%s", g.name.c_str());
        ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.92f);
        const float th = ImGui::GetTextLineHeight();
        dl->AddText(ImVec2(p.x + 12 * S(), p.y + (rowH - 4 * S() - th) * 0.5f), U32(c), name);
        const float nameW = ImGui::CalcTextSize(name).x;
        ImGui::PopFont();
        if (role) {
            ImGui::PushFont(g_fonts.regular, g_fonts.base * 0.75f);
            const float rh = ImGui::GetTextLineHeight();
            dl->AddText(ImVec2(p.x + 12 * S() + nameW + 12 * S(), p.y + (rowH - 4 * S() - rh) * 0.5f), U32(col::Accent2), role);
            ImGui::PopFont();
        }
        char v[32];
        fmt(g.value, v, sizeof(v));
        ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.92f);
        const float vw = ImGui::CalcTextSize(v).x;
        const float columnW = ImGui::CalcTextSize("0000.00 MB").x; // fixed, so the bars line up
        const float valueRight = p.x + inner - 30 * S();
        dl->AddText(ImVec2(valueRight - vw, p.y + (rowH - 4 * S() - th) * 0.5f), U32(col::Text), v);
        ImGui::PopFont();
        const float barL = p.x + inner * 0.55f, barR = valueRight - columnW - 18 * S(), barY = p.y + (rowH - 4 * S()) * 0.5f;
        if (barR > barL) {
            dl->AddRectFilled(ImVec2(barL, barY - 3 * S()), ImVec2(barR, barY + 3 * S()), U32(ImVec4(1, 1, 1, 0.06f)), 3 * S());
            GradientBar(dl, ImVec2(barL, barY - 3 * S()), ImVec2(barL + (barR - barL) * std::clamp(g.value / top, 0.02f, 1.0f), barY + 3 * S()),
                role ? col::Accent2 : col::Accent, role ? col::Accent2 : Mix(col::Accent, col::Accent2, 0.4f));
        }
        ImGui::Dummy(ImVec2(inner, rowH));
    }
    ImGui::EndChild();

    ImGui::Dummy(ImVec2(0, 6 * S()));
    if (GhostButton("Close"))
        ui.breakdown = -1;
    ImGui::SameLine(0, 16 * S());
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 10 * S());
    Text(g_fonts.regular, g_fonts.base * 0.8f, col::Dim, "Updates every 2 seconds. Highlighted rows are SteamVR and FragmentsVR.");
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    // Clicking outside the card closes it.
    if (!cardHovered && ImGui::IsMouseClicked(0) && ImGui::IsWindowHovered())
        ui.breakdown = -1;
    ImGui::End();
}

// ---------------------------------------------------------------- pages

static void HeroCard(DriverLink& link, float width)
{
    const float h = 150 * S();
    const bool connected = link.StatB("connected"), streaming = link.StatB("streaming");
    BeginBox("hero", width, h);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();

    {
        // Center the three lines (label, name, details) in the card's height.
        const float sp = ImGui::GetStyle().ItemSpacing.y;
        const float block = LineHeightOf(g_fonts.semibold, g_fonts.base * 0.72f) + 2 * S() +
                            LineHeightOf(g_fonts.semibold, g_fonts.base * 2.0f) + 4 * S() +
                            LineHeightOf(g_fonts.regular, g_fonts.base) + 4 * sp;
        ImGui::SetCursorPosY((h - block) * 0.5f);
    }
    Text(g_fonts.semibold, g_fonts.base * 0.72f, col::Dim, connected ? "YOUR HEADSET" : "NO HEADSET YET");
    ImGui::Dummy(ImVec2(0, 2 * S()));
    Text(g_fonts.bold, g_fonts.base * 2.0f, col::Text, connected ? link.Stat("headset").c_str() : "Waiting for your Quest");
    ImGui::Dummy(ImVec2(0, 4 * S()));
    // The Quest app this PC carries goes to an older app by itself (driver: questAppUpdate).
    const std::string appUpdate = link.Stat("questAppUpdate");
    const bool updSending = appUpdate == "sending", updSent = appUpdate.rfind("sent", 0) == 0;
    const std::string sub = connected
        ? link.Stat("headsetIp") + "   \xc2\xb7   HEVC over Wi-Fi   \xc2\xb7   " +
              (updSending ? "sending an app update" : updSent ? "close the Quest app to update it" : streaming ? "streaming" : "starting the stream")
        : updSending ? "Sending the Quest a newer FragmentsVR app."
        : updSent    ? "The Quest is updating FragmentsVR. Open it again in a moment."
        : link.StatB("questAppNeedsUsb") ? "Your Quest's FragmentsVR app needs a one-time update: see below."
        : link.StatB("questAppNewer")    ? "Your Quest's FragmentsVR app is newer than this PC's: see below."
                     : "Open FragmentsVR on the Quest. It finds this PC by itself.";
    Text(g_fonts.regular, g_fonts.base, col::Dim, sub.c_str());
    if (connected && !link.Stat("headsetBattery").empty() && link.StatF("headsetBattery") >= 0) {
        // Small battery gauge: outline, fill by level, nub on the right.
        const float pct = std::clamp(link.StatF("headsetBattery"), 0.0f, 100.0f);
        const bool charging = link.StatB("headsetCharging");
        const ImVec4 c = charging ? col::Accent : pct > 30 ? col::Good : pct > 15 ? col::Warn : col::Bad;
        ImGui::SameLine(0, 28 * S()); // same line as the IP: the card has no room for another row in VR
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float bw = 30 * S(), bh = 14 * S(), cy = p.y + ImGui::GetTextLineHeight() * 0.5f;
        dl->AddRect(ImVec2(p.x, cy - bh * 0.5f), ImVec2(p.x + bw, cy + bh * 0.5f), U32(col::Dim), 3 * S(), 0, 1.5f * S());
        dl->AddRectFilled(ImVec2(p.x + bw + 1 * S(), cy - 3 * S()), ImVec2(p.x + bw + 4 * S(), cy + 3 * S()), U32(col::Dim), 1 * S());
        dl->AddRectFilled(ImVec2(p.x + 3 * S(), cy - bh * 0.5f + 3 * S()),
            ImVec2(p.x + 3 * S() + (bw - 6 * S()) * pct / 100.0f, cy + bh * 0.5f - 3 * S()), U32(c), 1.5f * S());
        ImGui::Dummy(ImVec2(bw + 10 * S(), 0));
        ImGui::SameLine(0, 0);
        char b[48];
        snprintf(b, sizeof(b), charging ? "%.0f%%  charging" : "%.0f%%", pct);
        Text(g_fonts.semibold, g_fonts.base * 0.9f, c, b);
    }

    // Big status word on the right.
    const char* word = streaming ? "LIVE" : connected ? "SYNC" : "IDLE";
    {
        // A spiky burst (like the comic-panel stars in the art) in the state's color, with the word inside.
        const ImVec4 bc = streaming ? col::Good : connected ? col::Warn : col::Track;
        const float outerR = std::min(h * 0.46f, 62 * S()), innerR = outerR * 0.71f;
        const ImVec2 c(wp.x + width - outerR - 36 * S(), wp.y + h * 0.5f);
        constexpr int kPoints = 14;
        std::vector<ImVec2> star;
        for (int i = 0; i < kPoints * 2; ++i) {
            const float a = (static_cast<float>(i) / (kPoints * 2)) * 6.2831853f, r = (i & 1) ? innerR : outerR;
            star.emplace_back(c.x + std::cos(a) * r, c.y + std::sin(a) * r);
        }
        for (size_t i = 0; i < star.size(); ++i) // a triangle fan: the star is concave
            dl->AddTriangleFilled(c, star[i], star[(i + 1) % star.size()], U32(bc));
        dl->AddPolyline(star.data(), static_cast<int>(star.size()), U32(col::Ink), ImDrawFlags_Closed, std::max(2.0f, 2.2f * S()));
        const float size = g_fonts.base * 1.2f;
        ImGui::PushFont(g_fonts.bold, size);
        const ImVec2 ws = ImGui::CalcTextSize(word);
        dl->AddText(ImVec2(c.x - ws.x * 0.5f, c.y - ws.y * 0.5f), U32(col::Ink), word);
        ImGui::PopFont();
    }
    EndCard();
}


// The installed setup wizard (<install>\uninstall.exe, three folders up from this exe) on just its
// Your Quest page: puts the installed APK on a headset over USB. (Also from the desktop notice.)
static void RunInstalledSetup(const wchar_t* args)
{
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    const std::filesystem::path setup = std::filesystem::path(buf).parent_path().parent_path().parent_path().parent_path() / L"uninstall.exe";
    if (std::filesystem::exists(setup))
        ShellExecuteW(nullptr, L"open", setup.c_str(), args, setup.parent_path().c_str(), SW_SHOWNORMAL);
}

void LaunchQuestInstall() { RunInstalledSetup(L"/quest"); }

// Steam's virtual audio devices, added by the installed setup (asks Windows for administrator
// permission on the PC's screen). The driver picks them up by itself once they're there.
static void LaunchSteamAudioInstall() { RunInstalledSetup(L"/steam-audio"); }

// Looks at the live stats for common problems and says, in plain words, what's going on.
static std::vector<std::pair<std::string, Issue>> DetectIssues(DriverLink& link, Ui& ui)
{
    std::vector<std::pair<std::string, Issue>> out;
    char t[160], d[512];
    auto add = [&](const char* key, const ImVec4& c, int action = 0) { out.push_back({ key, Issue{ t, d, c, action } }); };
    const SystemSnapshot& sys = ui.system();

    // A Quest app of another protocol version is looking for this PC (driver: discovery probes).
    // With a headset connected it's a second one: say so, and keep checking the connected one.
    const bool other = link.StatB("connected");
    if (link.StatB("questAppNeedsUsb")) {
        snprintf(t, sizeof(t), other ? "Another Quest has an older FragmentsVR app" : "Your Quest has an older FragmentsVR app");
        snprintf(d, sizeof(d), "This version of FragmentsVR can't stream to it, and it is too old to update itself. Plug the Quest into "
                               "this PC with a USB cable, put it on, and install the new app below. After this one time, it updates "
                               "itself over Wi-Fi.");
        add("0quest", col::Warn, 5);
        if (!other)
            return out;
    } else if (link.StatB("questAppNewer")) {
        snprintf(t, sizeof(t), other ? "Another Quest's FragmentsVR app is newer than this PC's" : "Your Quest's FragmentsVR app is newer than this PC's");
        snprintf(d, sizeof(d), "Update FragmentsVR on this PC (Check for updates, at the bottom of this page), then it connects.");
        add("0quest", col::Warn);
        if (!other)
            return out;
    }
    // Steam's devices are there but turned off in Sound settings (driver: steamAudioOff).
    if (link.StatB("steamAudioOff")) {
        snprintf(t, sizeof(t), "Steam's audio devices are turned off");
        snprintf(d, sizeof(d), "Headset sound and mic go through Steam's audio devices, and some are turned off in Windows' Sound "
                               "settings. Turn them back on.");
        add("1audio", col::Warn, 7);
    } else if (link.Stat("micDevice") == "0") { // Steam's virtual mic is missing (driver: micDevice; older drivers don't say)
        snprintf(t, sizeof(t), "No headset mic on this PC yet");
        snprintf(d, sizeof(d), "FragmentsVR passes your mic to games through Steam's virtual microphone, which isn't on this PC. Add it "
                               "(Windows asks for permission on the PC's screen, once).%s",
            link.Stat("gameSource") == "2" ? " Until then game sound also plays on this PC's speakers." : "");
        add("1audio", col::Warn, 6);
    } else if (link.Stat("micFormats") == "0") {
        // The driver gives the recording side the playback side's format; this shows when Windows refused.
        snprintf(t, sizeof(t), "Your mic may sound slowed or choppy");
        snprintf(d, sizeof(d), "The two sides of Steam's virtual microphone have different formats. In Windows' Sound settings, give "
                               "'Speakers (Steam Streaming Microphone)' (Playback) and 'Microphone (Steam Streaming Microphone)' "
                               "(Recording) the same Default Format, under Properties, Advanced.");
        add("1micfmt", col::Warn);
    }
    if (!link.StatB("connected")) {
        snprintf(t, sizeof(t), "Headset not connected");
        snprintf(d, sizeof(d), "Open FragmentsVR on the Quest, on the same network as this PC. If it keeps searching, check that "
                               "Windows Firewall allows SteamVR (vrserver.exe) on private networks.");
        add("0connect", col::Warn);
        return out;
    }
    if (!link.StatB("streaming"))
        return out; // just connected: the stream is starting

    const float renderFps = link.StatF("renderFps"), wait = link.StatF("frameWaitMs");
    const bool gpuFull = sys.valid && sys.gpu >= 90;
    if (wait > 4.0f) {
        snprintf(t, sizeof(t), "Frames wait %.0f ms on the GPU before streaming", wait);
        if (link.Stat("gpuPriority") == "unchanged")
            snprintf(d, sizeof(d), "Windows didn't give FragmentsVR high GPU priority, so each frame queues behind the game's "
                                   "next one and the game gets slowed down. Restarting SteamVR usually fixes this.");
        else
            snprintf(d, sizeof(d), "The GPU is too busy to pick up each frame on time. Lower the game's graphics settings or "
                                   "SteamVR's resolution (SteamVR settings, Video).");
        add("1wait", wait > 8.0f ? col::Bad : col::Warn, 4);
    }
    if (renderFps > 1.0f && renderFps < 85.0f && wait <= 4.0f) {
        snprintf(t, sizeof(t), "The game runs at %.0f of 90 fps", renderFps);
        if (gpuFull)
            snprintf(d, sizeof(d), "Your GPU is maxed out (%.0f%%). Lower the game's graphics settings or SteamVR's resolution "
                                   "(SteamVR settings, Video).", sys.gpu);
        else
            snprintf(d, sizeof(d), "The GPU has room, so the game itself is slow, usually its CPU work: busy worlds and many "
                                   "avatars. In VRChat, hiding or limiting avatars helps most.");
        add("2fps", renderFps < 60.0f ? col::Bad : col::Warn, gpuFull ? 4 : 0);
    }

    const float lost = link.StatF("videoLostRecent");
    if (lost > 0) {
        const float mhz = link.StatF("wifiMhz"), rssi = link.StatF("wifiRssi");
        snprintf(t, sizeof(t), "Wi-Fi lost %.0f video frame%s recently", lost, lost == 1 ? "" : "s");
        if (mhz > 0 && mhz < 3000)
            snprintf(d, sizeof(d), "The headset is on 2.4 GHz, which is slow and crowded. Connect it to your router's 5 or 6 GHz network.");
        else if (rssi < 0 && rssi <= -67)
            snprintf(d, sizeof(d), "The headset's signal is weak (%.0f dBm). Being closer to the router, with nothing in between, helps most.", rssi);
        else if (!link.StatB("autoBitrate"))
            snprintf(d, sizeof(d), "Each lost frame shows as a hiccup. Auto bitrate eases off while the Wi-Fi is struggling.");
        else
            snprintf(d, sizeof(d), "Auto bitrate is easing off. If it keeps happening, other Wi-Fi traffic may be getting in the "
                                   "way: try the connection test for a bitrate that holds up.");
        add("3lost", lost > 20 ? col::Bad : col::Warn, link.StatB("autoBitrate") ? 1 : 2);
    }

    const float enc = link.StatF("encodeMs");
    if (enc >= 10.0f || link.StatF("framesSkipped") > 4) {
        snprintf(t, sizeof(t), "The encoder is at its limit (%.1f ms a frame)", enc);
        const SettingRow* preset = FindSetting(link, "encoderPreset"); // (it starts at its lowest: only suggest it when it can go lower)
        snprintf(d, sizeof(d), preset && preset->value > 1.5f ? "At 90 Hz each frame has 11 ms. Lower Encoder quality or Foveation center detail on the Picture page."
                                                              : "At 90 Hz each frame has 11 ms. Lower Foveation center detail on the Picture page.");
        add("4encode", col::Warn);
    }
    if (link.StatF("sendErrors") > 0) {
        snprintf(t, sizeof(t), "Network send errors");
        snprintf(d, sizeof(d), "This PC couldn't send some video. Check its network connection: a wired connection to the router works best.");
        add("5send", col::Warn);
    }
    if (sys.valid && sys.vramTotalMb > 0 && sys.vramUsedMb / sys.vramTotalMb > 0.93f) {
        snprintf(t, sizeof(t), "VRAM is almost full (%.1f of %.0f GB)", sys.vramUsedMb / 1024.0f, std::round(sys.vramTotalMb / 1024.0f));
        snprintf(d, sizeof(d), "When it fills up, textures spill into slower memory and games stutter. Close what you don't need.");
        add("6vram", col::Warn, 3);
    }
    if (sys.valid && sys.ramTotalMb > 0 && sys.ramUsedMb / sys.ramTotalMb > 0.92f) {
        snprintf(t, sizeof(t), "RAM is almost full (%.1f of %.0f GB)", sys.ramUsedMb / 1024.0f, sys.ramTotalMb / 1024.0f);
        snprintf(d, sizeof(d), "Windows starts swapping to disk, which causes long hitches. Close programs you don't need.");
        add("7ram", col::Warn);
    }
    const float battery = link.StatF("headsetBattery");
    if (!link.Stat("headsetBattery").empty() && battery >= 0 && battery < 20 && !link.StatB("headsetCharging")) {
        snprintf(t, sizeof(t), "Headset battery at %.0f%%", battery);
        snprintf(d, sizeof(d), "Plug it in soon. A long USB-C cable lets you keep playing while it charges.");
        add("8battery", battery < 10 ? col::Bad : col::Warn);
    }
    return out;
}

static void UpdateIssues(DriverLink& link, Ui& ui)
{
    const double now = ImGui::GetTime();
    // 4 times a second is plenty: the driver's numbers come twice a second, and an issue counts as current for 3 s. (Not
    // tied to link.statsVersion: when the driver stops sending, its issues must stay current.)
    static double checkedAt = -1;
    if (now - checkedAt >= 0.25 || now < checkedAt) {
        checkedAt = now;
        for (auto& [key, issue] : DetectIssues(link, ui))
            ui.issues[key] = { issue, now };
    }
    const bool testing = static_cast<int>(link.StatF("tuneState")) == 1; // (an issue whose test is running stays, to show its progress)
    for (auto it = ui.issues.begin(); it != ui.issues.end();)
        it = now - it->second.second > 10.0 && !(testing && it->second.first.action == 1) ? ui.issues.erase(it) : std::next(it); // cleared 10 s ago
}

static void TroubleshootCard(DriverLink& link, Ui& ui, float width)
{
    const double now = ImGui::GetTime();
    BeginBox("trouble", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    CardLabel("TROUBLESHOOTING");
    ImDrawList* dl = ImGui::GetWindowDrawList();
    auto dot = [&](const ImVec4& c) {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        dl->AddCircleFilled(ImVec2(p.x + 6 * S(), p.y + ImGui::GetTextLineHeight() * 0.55f), 5 * S(), U32(c));
        ImGui::Dummy(ImVec2(20 * S(), 0));
        ImGui::SameLine(0, 0);
    };
    if (ui.issues.empty()) {
        dot(col::Good);
        Text(g_fonts.semibold, g_fonts.base, col::Good, "Everything looks healthy");
        ImGui::SameLine(0, 12 * S());
        Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim, "Problems with the stream, Wi-Fi or your PC show up here.");
    }
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
    bool first = true;
    for (auto& [key, entry] : ui.issues) {
        const Issue& is = entry.first;
        const bool current = now - entry.second < 3.0;
        if (!first)
            ImGui::Dummy(ImVec2(0, 8 * S()));
        first = false;
        dot(current ? is.color : col::Line);
        Text(g_fonts.semibold, g_fonts.base, current ? col::Text : col::Dim, current ? is.title.c_str() : (is.title + "  (cleared)").c_str());
        ImGui::Indent(20 * S());
        Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim, is.detail.c_str());
        ImGui::Dummy(ImVec2(0, 2 * S()));
        const char* label = is.action == 1 ? "Run the connection test" : is.action == 2 ? "Turn on auto bitrate"
                          : is.action == 3 ? "Show what's using VRAM" : is.action == 4 ? "Show what's using the GPU"
                          : is.action == 5 ? "Install on my Quest" : is.action == 6 ? "Add the audio devices" : is.action == 7 ? "Turn them on" : nullptr;
        if (is.action == 1 && static_cast<int>(link.StatF("tuneState")) == 1) {
            TuneProgress(link, inner - 20 * S()); // the test this button started (the result shows as a note at the bottom when done)
        } else if (label && current) {
            ImGui::PushID(key.c_str());
            if (GhostButton(label)) {
                if (is.action == 1) {
                    link.Command("tune start");
                    ui.tuneApplied = static_cast<int>(link.StatF("tuneRun"));
                } else if (is.action == 2) {
                    ApplyValues(link, ui, { { "autoBitrate", 1.0f } }, "Turned on auto bitrate");
                } else if (is.action == 5) {
                    LaunchQuestInstall();
                } else if (is.action == 6 || is.action == 7) { // 7 needs no permission prompt
                    LaunchSteamAudioInstall();
                } else {
                    ui.breakdown = is.action == 3 ? 3 : 2;
                }
            }
            ImGui::PopID();
        }
        ImGui::Unindent(20 * S());
    }
    ImGui::PopTextWrapPos();
    EndCard();
}

// Update check (updater.cpp): a card when a newer release is out, and a small status row at the bottom of Overview.
Updater g_updater;
Store g_store;
bool g_updaterStarted = false;

static void OpenInBrowser(const std::string& url)
{
    // Only GitHub's own pages (or whatever the test override points at).
    if (url.rfind("https://github.com/", 0) != 0 && !std::getenv("FVR_UPDATE_API"))
        return;
    ShellExecuteW(nullptr, L"open", std::wstring(url.begin(), url.end()).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// One-click update: "Update now" downloads, then the installer takes over (closes the game and
// SteamVR, installs, starts SteamVR again). A running game is asked about here first. When only the panel
// changes (Snapshot::panelOnly), nothing closes and there's nothing to ask: this panel quits and comes back.
bool g_quitForUpdate = false;
static double g_updateLaunchedAt = 0;
static bool g_updateWhenReady = false, g_updateLaunched = false;
static unsigned long g_updateGamePid = 0;
static double g_updateConfirmUntil = -1;
static std::string g_updateGame;

static void StartOneClickUpdate(unsigned long gamePid)
{
    g_updateGamePid = gamePid;
    g_updateWhenReady = true;
    g_updateConfirmUntil = -1;
    if (g_updater.Get().state == Updater::State::Ready)
        return; // launched below, on this frame
    g_updater.Download();
}

static void UpdateResultCard(float width, const Updater::Snapshot& s)
{
    BeginCard("updated", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    CardLabel(s.resultOk ? "UPDATED" : "UPDATE DIDN'T FINISH", s.resultOk ? col::Good : col::Bad);
    std::string line = s.resultOk ? "FragmentsVR " + s.resultText + " is installed." : s.resultText;
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
    Text(g_fonts.semibold, g_fonts.base * (s.resultOk ? 1.1f : 0.95f), col::Text, line.c_str());
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, 6 * S()));
    if (!s.resultOk) {
        if (GhostButton("Try again"))
            g_updater.CheckNow();
        ImGui::SameLine(0, 10 * S());
    }
    if (GhostButton(s.resultOk ? "OK" : "Dismiss"))
        g_updater.DismissResult();
    EndCard();
    ImGui::Dummy(ImVec2(0, 4 * S()));
}

// A release's notes (GitHub markdown) drawn as formatted text: "#" headings, "- " / "* " bullets,
// **bold**, `code` and [links](url) (the link's text only). The sections about how to update
// ("Updating from ...") and which file to download ("Files") are left out: the card already
// does both.
static void ReleaseNotes(const std::string& md, float width)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float size = g_fonts.base * 0.85f, lineH = LineHeightOf(g_fonts.regular, size);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    float y = 0;
    bool skipping = false, needGap = false;

    // One block (heading, bullet or paragraph): words laid out left to right, wrapping at `right`.
    auto block = [&](const std::string& text, float indent, ImFont* baseFont, float fontSize, ImVec4 baseColor) {
        struct Word { std::string s; bool bold, code; bool spaceBefore; };
        std::vector<Word> words;
        bool bold = false, code = false, space = false;
        std::string cur;
        auto flush = [&] {
            if (cur.empty())
                return; // (a space before a style change stays with the next word)
            words.push_back({ cur, bold, code, space });
            space = false;
            cur.clear();
        };
        for (size_t i = 0; i < text.size(); ++i) {
            const char ch = text[i];
            if (!code && ch == '*' && i + 1 < text.size() && text[i + 1] == '*') { flush(); bold = !bold; ++i; continue; }
            if (ch == '`') { flush(); code = !code; continue; }
            if (!code && ch == '[') { // [text](url) -> text
                const size_t close = text.find("](", i);
                const size_t end = close == std::string::npos ? close : text.find(')', close);
                if (end != std::string::npos) {
                    for (size_t j = i + 1; j < close; ++j) {
                        if (text[j] == ' ') { flush(); space = true; }
                        else cur += text[j];
                    }
                    i = end;
                    continue;
                }
            }
            if (ch == ' ') { flush(); space = true; continue; }
            cur += ch;
        }
        flush();
        const float spaceW = baseFont->CalcTextSizeA(fontSize, FLT_MAX, 0, " ").x;
        float x = indent;
        const float lh = LineHeightOf(baseFont, fontSize);
        bool lineStart = true;
        for (const Word& w : words) {
            ImFont* f = w.bold && baseFont == g_fonts.regular ? g_fonts.semibold : baseFont;
            const ImVec4 c = w.code ? col::Accent2 : w.bold ? col::Text : baseColor;
            const float ww = f->CalcTextSizeA(fontSize, FLT_MAX, 0, w.s.c_str()).x;
            float gap = !lineStart && w.spaceBefore ? spaceW : 0;
            if (!lineStart && x + gap + ww > width) {
                x = indent;
                y += lh;
                gap = 0;
            }
            x += gap;
            dl->AddText(f, fontSize, ImVec2(origin.x + x, origin.y + y), ImGui::GetColorU32(c), w.s.c_str());
            x += ww;
            lineStart = false;
        }
        y += lh;
    };

    std::string para;
    auto endPara = [&] {
        if (!para.empty()) {
            if (needGap) y += lineH * 0.45f;
            block(para, 0, g_fonts.regular, size, col::Dim);
            needGap = true;
        }
        para.clear();
    };
    size_t from = 0;
    while (from <= md.size()) {
        size_t nl = md.find('\n', from);
        if (nl == std::string::npos) nl = md.size();
        std::string line = md.substr(from, nl - from);
        from = nl + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t lead = line.find_first_not_of(' ');
        const std::string body = lead == std::string::npos ? "" : line.substr(lead);
        if (body.empty()) { endPara(); continue; }
        if (body[0] == '#') {
            endPara();
            const std::string h = body.substr(std::min(body.find_first_not_of('#'), body.size()));
            const std::string title = h.substr(std::min(h.find_first_not_of(' '), h.size()));
            skipping = title.rfind("Updating", 0) == 0 || title == "Files";
            if (skipping) continue;
            if (needGap) y += lineH * 0.8f;
            block(title, 0, g_fonts.semibold, g_fonts.base * 0.95f, col::Text);
            y += lineH * 0.15f;
            needGap = false;
            continue;
        }
        if (skipping) continue;
        if ((body[0] == '-' || body[0] == '*') && body.size() > 1 && body[1] == ' ') {
            endPara();
            if (needGap) y += lineH * 0.3f;
            const float indent = 16 * S();
            dl->AddCircleFilled(ImVec2(origin.x + 6 * S(), origin.y + y + lineH * 0.5f), 2.5f * S(), ImGui::GetColorU32(col::Accent), 12);
            block(body.substr(2), indent, g_fonts.regular, size, col::Dim);
            needGap = true;
            continue;
        }
        if (!para.empty()) para += ' ';
        para += body;
    }
    endPara();
    ImGui::Dummy(ImVec2(width, y));
}
static void UpdateCard(float width)
{
    const Updater::Snapshot s = g_updater.Get();
    if (s.resultShown)
        UpdateResultCard(width, s);
    if (g_updateWhenReady && !g_updateLaunched && s.state == Updater::State::Ready) {
        g_updateLaunched = g_updater.LaunchUpdate(g_updateGamePid);
        if (!g_updateLaunched)
            g_updateWhenReady = false; // the installer didn't start: the card offers it again
        g_updateLaunchedAt = ImGui::GetTime();
    }
    if (g_updateWhenReady && s.state == Updater::State::Failed)
        g_updateWhenReady = false;
    const bool newer = !s.latest.empty() && Updater::IsNewer(s.latest, Updater::Version());
    const bool show = s.state == Updater::State::Available || s.state == Updater::State::Downloading ||
                      s.state == Updater::State::Ready || (s.state == Updater::State::Failed && newer);
    if (!show)
        return;
    BeginBox("update", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    CardLabel("UPDATE AVAILABLE", col::Accent);
    char title[160];
    snprintf(title, sizeof title, "FragmentsVR %s is out  (you have %s)", s.latest.c_str(), Updater::Version());
    Text(g_fonts.semibold, g_fonts.base * 1.1f, col::Text, title);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
    if (!s.notes.empty() && s.state == Updater::State::Available) {
        ImGui::Dummy(ImVec2(0, 2 * S()));
        ReleaseNotes(s.notes, inner);
    }
    ImGui::Dummy(ImVec2(0, 6 * S()));
    const bool confirming = ImGui::GetTime() < g_updateConfirmUntil;
    auto updateButton = [&] {
        if (confirming) {
            const std::string q = "This also closes " + g_updateGame + ".";
            Text(g_fonts.semibold, g_fonts.base * 0.9f, col::Warn, q.c_str());
            ImGui::Dummy(ImVec2(0, 4 * S()));
            if (PrimaryButton("Update anyway")) {
                std::string name;
                StartOneClickUpdate(RunningGame(&name));
            }
            return;
        }
        if (PrimaryButton("Update now")) {
            std::string game;
            if (!s.panelOnly && RunningGame(&game)) {
                g_updateGame = game; // ask here in VR, not on the desktop
                g_updateConfirmUntil = ImGui::GetTime() + 8.0;
            } else {
                StartOneClickUpdate(0);
            }
        }
    };
    if (g_updateLaunched && s.panelOnly) {
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Text, "Updating... this panel closes and comes back in a few seconds.");
        if (ImGui::GetTime() - g_updateLaunchedAt > 0.7) // (long enough to see that line)
            g_quitForUpdate = true;
        g_panelAnimating = true;
    } else if (g_updateLaunched) {
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Text,
            "Updating... SteamVR closes, FragmentsVR installs, and SteamVR starts again by itself (about a minute). "
            "Your headset reconnects on its own.");
    } else if (s.state == Updater::State::Downloading) {
        char t[160];
        snprintf(t, sizeof t, g_updateWhenReady && s.panelOnly ? "Downloading and checking...  %d%%   Then only this panel restarts."
                              : g_updateWhenReady ? "Downloading and checking...  %d%%   Then SteamVR restarts by itself to install it."
                                                  : "Downloading and checking the installer...  %d%%",
            (int)(s.progress * 100));
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Text, t);
    } else if (s.state == Updater::State::Ready) {
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Text,
            s.panelOnly ? "Downloaded and checked. Only this panel restarts: SteamVR and your game keep running." :
            "Downloaded and checked. Updating closes SteamVR, installs, and starts SteamVR again by itself (about a minute).");
        ImGui::Dummy(ImVec2(0, 6 * S()));
        updateButton();
        if (!confirming) {
            ImGui::SameLine(0, 10 * S());
            if (GhostButton("Open the full installer"))
                g_updater.LaunchInstaller();
        }
    } else if (s.state == Updater::State::Failed) {
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Bad, s.error.c_str());
        ImGui::Dummy(ImVec2(0, 6 * S()));
        if (GhostButton("Try again"))
            g_updater.CheckNow();
    } else {
        Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim,
            s.panelOnly ? "Only this panel restarts (a few seconds). SteamVR and your game keep running."
                        : "SteamVR restarts by itself to install it (about a minute).");
        ImGui::Dummy(ImVec2(0, 4 * S()));
        updateButton();
        if (!confirming) {
            ImGui::SameLine(0, 10 * S());
            if (!s.pageUrl.empty() && GhostButton("Release notes"))
                OpenInBrowser(s.pageUrl);
        }
    }
    ImGui::PopTextWrapPos();
    EndCard();
    ImGui::Dummy(ImVec2(0, 4 * S()));
}

static void UpdateRow(float width)
{
    const Updater::Snapshot s = g_updater.Get();
    BeginCard("updaterow", width);
    CardLabel("UPDATES");
    std::string status = std::string("FragmentsVR ") + Updater::Version();
    ImVec4 color = col::Dim;
    switch (s.state) {
    case Updater::State::Checking: status += "  \xc2\xb7  checking..."; break;
    case Updater::State::UpToDate: status += "  \xc2\xb7  up to date"; color = col::Good; break;
    case Updater::State::Available: case Updater::State::Downloading: case Updater::State::Ready:
        status += "  \xc2\xb7  " + s.latest + " is available"; color = col::Accent; break;
    case Updater::State::Failed: status += "  \xc2\xb7  " + s.error; color = col::Warn; break;
    default: break;
    }
    Text(g_fonts.regular, g_fonts.base * 0.9f, color, status.c_str());
    ImGui::Dummy(ImVec2(0, 4 * S()));
    if (GhostButton("Check for updates"))
        g_updater.CheckNow();
    const float buttonH = ImGui::GetItemRectSize().y;
    ImGui::SameLine(0, 24 * S());
    bool on = g_updater.AutoCheck();
    if (LabeledSwitch("##autoupdate", &on, "Check automatically", buttonH))
        g_updater.SetAutoCheck(on);
    if (ImGui::IsItemHovered())
        Hint("Asks GitHub once a day for a newer release. Nothing is installed without your click.");
    EndCard();
}

// Body tracking: a small 3D skeleton you can turn by dragging, built from the headset, the
// controllers and any trackers. Joints SteamVR doesn't report are estimated and drawn grey.
static void DrawBodyCard(Ui& ui, float width)
{
    const float k = S();
    Ui::BodyView& b = ui.body;
    ImGui::PushID("body");
    {
        const float y = ImGui::GetCursorPosY();
        Text(g_fonts.bold, g_fonts.base * 1.2f, col::Text, "Body tracking");
        ImGui::SameLine(0, 14 * k);
        ImGui::SetCursorPosY(y + 4 * k);
        char sub[64];
        snprintf(sub, sizeof(sub), b.trackers.empty() ? "No trackers" : "%d tracker%s", static_cast<int>(b.trackers.size()),
            b.trackers.size() == 1 ? "" : "s");
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim, sub);
    }
    ImGui::Dummy(ImVec2(0, 2 * k));
    const float viewH = 340 * k, listW = std::min(width * 0.34f, 400.0f * k), viewW = width - listW - 24 * k;
    // view presets
    {
        struct P { const char* n; float yaw, pitch; };
        const P presets[] = { { "Back", 0, 8 }, { "Side", 90, 8 }, { "Front", 180, 8 }, { "Top", 0, 80 } };
        for (const P& p : presets) {
            if (GhostButton(p.n, ImVec2(14, 5))) {
                ui.viewYaw = p.yaw;
                ui.viewPitch = p.pitch;
                ui.viewAuto = false;
            }
            ImGui::SameLine(0, 8 * k);
        }
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 2 * k);
        bool a = ui.viewAuto;
        if (Switch("##auto", &a))
            ui.viewAuto = a;
        ImGui::SameLine(0, 10 * k);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 3 * k);
        Text(g_fonts.regular, g_fonts.base * 0.88f, col::Dim, "Auto-turn");
    }
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##view", ImVec2(viewW, viewH));
    if (ImGui::IsItemActive()) {
        const ImVec2 d = ImGui::GetIO().MouseDelta;
        ui.viewYaw += d.x * 0.5f;
        ui.viewPitch = std::clamp(ui.viewPitch + d.y * 0.4f, -80.0f, 80.0f);
        ui.viewAuto = false;
    } else if (ui.viewAuto) {
        ui.viewYaw += ImGui::GetIO().DeltaTime * 22.0f;
        g_panelAnimating = true;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(p0, ImVec2(p0.x + viewW, p0.y + viewH), true);
    const ImVec2 c(p0.x + viewW * 0.5f, p0.y + viewH * 0.44f);
    const float scale = viewH * 0.46f; // pixels per metre
    const float ya = ui.viewYaw * 3.14159265f / 180.0f, pa = ui.viewPitch * 3.14159265f / 180.0f;
    const float yawH = std::atan2(b.headFwd[0], -b.headFwd[1]);
    // Body-local coordinates: x to your right, y up, z backward (so forward is -z), origin on the floor under the head.
    struct Pt { ImVec2 s; float depth, persp; };
    auto proj = [&](const float* p) {
        const float x = p[0], y = p[1] - 0.9f, z = p[2];
        const float xr = x * std::cos(ya) + z * std::sin(ya), zr = -x * std::sin(ya) + z * std::cos(ya);
        const float yr = y * std::cos(pa) - zr * std::sin(pa), z2 = y * std::sin(pa) + zr * std::cos(pa);
        const float s = 5.2f / (5.2f + z2); // a little perspective, like the mock
        return Pt{ ImVec2(c.x + xr * s * scale, c.y - yr * s * scale), z2, s };
    };
    auto toLocal = [&](const float* w, float* o) {
        const float x = w[0] - b.head[0], z = w[2] - b.head[2];
        o[0] = x * std::cos(yawH) + z * std::sin(yawH);
        o[1] = w[1];
        o[2] = -x * std::sin(yawH) + z * std::cos(yawH);
    };
    // floor ring + front arrow
    {
        ImVec2 ring[40];
        for (int i = 0; i < 40; ++i) {
            const float t = i / 40.0f * 6.2831853f, q[3] = { std::cos(t) * 0.5f, 0, std::sin(t) * 0.5f };
            ring[i] = proj(q).s;
        }
        dl->AddPolyline(ring, 40, U32(ImVec4(0.227f, 0.204f, 0.322f, 1)), ImDrawFlags_Closed, 2.0f * k);
        const float o[3] = { 0, 0, 0 }, f[3] = { 0, 0, -0.5f };
        const Pt a = proj(o), fp = proj(f);
        dl->AddLine(a.s, fp.s, U32(col::Accent, 0.8f), 3.0f * k);
        dl->AddCircleFilled(fp.s, 6 * k, U32(col::Accent));
        dl->AddText(g_fonts.bold, g_fonts.base * 0.72f, ImVec2(fp.s.x + 10 * k, fp.s.y - 2 * k), U32(col::Accent), "Front");
    }
    // The skeleton: joints at standard body proportions (Drillis & Contini, as fractions of your
    // height H; the headset sits at eye height, 0.936 H), moved to where your trackers say.
    // Trackers sit on the body, not on joints: a thigh tracker on the thigh, an ankle tracker
    // at the ankle, the hip tracker on the pelvis, the chest tracker on the chest.
    enum { Head, Neck, SL, SR, EL, ER, HL, HR, Chest, Pelvis, PL, PR, KL, KR, AL, AR, TL, TR, JN };
    const float H = std::max(b.head[1], 1.2f) / 0.936f;
    // (side, up, back) as fractions of H; left side first.
    const float def[JN][3] = { { 0, 0.936f, 0 }, { 0, 0.830f, 0.02f }, { -0.129f, 0.818f, 0.02f }, { 0.129f, 0.818f, 0.02f },
        { -0.150f, 0.630f, 0.03f }, { 0.150f, 0.630f, 0.03f }, { -0.170f, 0.485f, -0.03f }, { 0.170f, 0.485f, -0.03f },
        { 0, 0.720f, -0.01f }, { 0, 0.560f, 0.01f }, { -0.085f, 0.530f, 0.01f }, { 0.085f, 0.530f, 0.01f },
        { -0.090f, 0.285f, -0.01f }, { 0.090f, 0.285f, -0.01f }, { -0.090f, 0.039f, 0.02f }, { 0.090f, 0.039f, 0.02f },
        { -0.110f, 0.008f, -0.095f }, { 0.110f, 0.008f, -0.095f } };
    const float thighLen = 0.245f * H, shinLen = 0.246f * H, upperArm = 0.186f * H, foreArm = 0.146f * H;
    float J[JN][3];
    bool real[JN] = {};
    for (int i = 0; i < JN; ++i)
        for (int a = 0; a < 3; ++a)
            J[i][a] = def[i][a] * H;
    J[Head][1] = std::max(b.head[1], 1.2f);
    real[Head] = true;
    auto find = [&](int role) -> const Ui::BodyView::Tracker* {
        for (const auto& t : b.trackers)
            if (t.role == role)
                return &t;
        return nullptr;
    };
    auto local = [&](const float* w, float* o) { toLocal(w, o); };
    auto vsub = [](const float* a, const float* c, float* o) {
        for (int i = 0; i < 3; ++i)
            o[i] = a[i] - c[i];
    };
    auto len = [](const float* v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); };
    // Two bones from `root` toward `end` (lengths l1, l2), the middle joint pushed toward `hint`.
    auto twoBone = [&](const float* root, const float* end, float l1, float l2, const float* hint, float* mid) {
        float d[3];
        vsub(end, root, d);
        const float dist = std::clamp(len(d), 1e-3f, (l1 + l2) * 0.999f);
        const float n = std::max(len(d), 1e-3f);
        for (float& v : d)
            v /= n;
        const float along = (l1 * l1 - l2 * l2 + dist * dist) / (2 * dist), off = std::sqrt(std::max(0.0f, l1 * l1 - along * along));
        float h[3] = { hint[0], hint[1], hint[2] }; // the hint, minus its part along d
        const float hd = h[0] * d[0] + h[1] * d[1] + h[2] * d[2];
        for (int i = 0; i < 3; ++i)
            h[i] -= hd * d[i];
        const float hn = std::max(len(h), 1e-4f);
        for (int i = 0; i < 3; ++i)
            mid[i] = root[i] + d[i] * along + h[i] / hn * off;
    };
    // Torso: hip and chest trackers. Without a chest tracker the chest sits on the spine.
    if (const auto* t = find(Ui::Hip)) {
        local(t->p, J[Pelvis]);
        real[Pelvis] = true;
    }
    if (const auto* t = find(Ui::Chest)) {
        local(t->p, J[Chest]);
        real[Chest] = true;
    } else if (real[Pelvis]) {
        for (int a = 0; a < 3; ++a)
            J[Chest][a] = J[Neck][a] + (J[Pelvis][a] - J[Neck][a]) * 0.40f;
    }
    // Hip joints: either side of the pelvis, a little below the hip tracker.
    for (int s2 = 0; s2 < 2; ++s2) {
        const int pj = s2 ? PR : PL;
        J[pj][0] = J[Pelvis][0] + (s2 ? 0.085f : -0.085f) * H;
        J[pj][1] = J[Pelvis][1] - 0.030f * H;
        J[pj][2] = J[Pelvis][2];
    }
    // Where each tracker is drawn: on its bone, filled in below.
    std::vector<std::array<float, 3>> at(b.trackers.size());
    std::vector<bool> placed(b.trackers.size());
    auto place = [&](const Ui::BodyView::Tracker* t, const float* p) {
        if (!t)
            return;
        const size_t i = static_cast<size_t>(t - b.trackers.data());
        at[i] = { p[0], p[1], p[2] };
        placed[i] = true;
    };
    place(find(Ui::Hip), J[Pelvis]);
    place(find(Ui::Chest), J[Chest]);
    // Legs: hip joint -> knee -> ankle -> toes. A thigh tracker gives the thigh's direction (the
    // knee is one thigh length down it); an ankle tracker gives the ankle. The knee bends forward.
    for (int s2 = 0; s2 < 2; ++s2) {
        const int pj = s2 ? PR : PL, kn = s2 ? KR : KL, an = s2 ? AR : AL, to = s2 ? TR : TL;
        const auto* thigh = find(s2 ? Ui::RightKnee : Ui::LeftKnee);
        const auto* ankle = find(s2 ? Ui::RightFoot : Ui::LeftFoot);
        if (ankle) {
            local(ankle->p, J[an]);
            real[an] = true;
        }
        if (thigh) {
            float tp[3], d[3];
            local(thigh->p, tp);
            vsub(tp, J[pj], d);
            const float n = len(d);
            if (n > 0.02f) {
                for (int a = 0; a < 3; ++a)
                    J[kn][a] = J[pj][a] + d[a] / n * thighLen;
            }
            float onBone[3]; // the tracker, kept on the thigh between hip and knee
            const float f = std::clamp(n / thighLen, 0.25f, 0.85f);
            for (int a = 0; a < 3; ++a)
                onBone[a] = J[pj][a] + (J[kn][a] - J[pj][a]) * f;
            place(thigh, onBone);
            if (!ankle) // hangs straight down from the knee
                J[an][0] = J[kn][0], J[an][1] = std::max(J[kn][1] - shinLen, 0.039f * H), J[an][2] = J[kn][2] + 0.02f * H;
        } else if (ankle) {
            const float fwd[3] = { 0, 0, -1 };
            twoBone(J[pj], J[an], thighLen, shinLen, fwd, J[kn]);
        } else { // nothing on this leg: it stands under the hip joint
            J[kn][0] = J[an][0] = J[pj][0];
            J[kn][2] = J[pj][2] - 0.02f * H, J[an][2] = J[pj][2] + 0.01f * H;
        }
        place(ankle, J[an]);
        // Toes: one foot length forward of the ankle, on the floor, turned out a little.
        J[to][0] = J[an][0] + (s2 ? 0.02f : -0.02f) * H;
        J[to][1] = std::max(J[an][1] - 0.031f * H, 0.0f);
        J[to][2] = J[an][2] - 0.115f * H;
    }
    // Arms: shoulder -> elbow -> hand (the controller), the elbow bending back and out.
    for (int s2 = 0; s2 < 2; ++s2) {
        const int sh = s2 ? SR : SL, el = s2 ? ER : EL, hd = s2 ? HR : HL;
        if (b.hand[s2]) {
            local(b.handPos[s2], J[hd]);
            real[hd] = true;
        }
        if (const auto* t = find(s2 ? Ui::RightShoulder : Ui::LeftShoulder))
            place(t, J[sh]);
        const auto* elbowT = find(s2 ? Ui::RightElbow : Ui::LeftElbow);
        if (elbowT) {
            local(elbowT->p, J[el]);
            real[el] = true;
            place(elbowT, J[el]);
        } else {
            const float hint[3] = { s2 ? 0.5f : -0.5f, -0.3f, 1.0f };
            twoBone(J[sh], J[hd], upperArm, foreArm, hint, J[el]);
        }
    }
    const ImVec4 estC(0.42f, 0.40f, 0.56f, 1);
    static const int bones[][2] = { { Head, Neck }, { Neck, SL }, { Neck, SR }, { SL, EL }, { SR, ER }, { EL, HL }, { ER, HR }, { Neck, Chest },
        { Chest, Pelvis }, { Pelvis, PL }, { Pelvis, PR }, { PL, KL }, { PR, KR }, { KL, AL }, { KR, AR }, { AL, TL }, { AR, TR } };
    Pt P[JN];
    for (int i = 0; i < JN; ++i)
        P[i] = proj(J[i]);
    for (const auto& bn : bones) {
        const Pt &a = P[bn[0]], &e = P[bn[1]];
        const float fade = std::clamp(1.0f - (a.depth + e.depth) / 4.4f, 0.4f, 1.0f);
        dl->AddLine(a.s, e.s, U32(estC, fade), 5.0f * k * (a.persp + e.persp) * 0.5f);
    }
    // Joints: small grey dots where the bones bend (a tracker draws its own square on top).
    for (int i : { Neck, SL, SR, EL, ER, KL, KR, AL, AR }) {
        if (real[i])
            continue;
        const float fade = std::clamp(1.0f - P[i].depth / 2.2f, 0.45f, 1.0f);
        dl->AddCircleFilled(P[i].s, 4.5f * k * P[i].persp, U32(estC, fade));
    }
    // headset: dark disc, pale rim, a visor bar
    {
        const Pt& h = P[Head];
        const float r = 24 * k * h.persp;
        dl->AddCircleFilled(h.s, r, U32(col::Bg));
        dl->AddCircle(h.s, r, U32(ImVec4(0.847f, 0.859f, 0.941f, 1)), 32, 4 * k * h.persp);
        dl->AddRectFilled(ImVec2(h.s.x - r * 0.75f, h.s.y - r * 0.25f), ImVec2(h.s.x + r * 0.75f, h.s.y + r * 0.33f),
            U32(ImVec4(0.847f, 0.859f, 0.941f, 1)), r * 0.3f);
    }
    // controllers (pink with L / R)
    for (int i = 0; i < 2; ++i) {
        const Pt& h = P[i ? HR : HL];
        const float r = 14 * k * h.persp;
        dl->AddCircleFilled(h.s, r, U32(b.hand[i] ? col::Accent : estC));
        dl->AddCircle(h.s, r, U32(ImVec4(0.07f, 0.024f, 0.043f, 1)), 24, 2 * k);
        ImGui::PushFont(g_fonts.bold, g_fonts.base * 0.62f);
        const ImVec2 ts = ImGui::CalcTextSize(i ? "R" : "L");
        ImGui::PopFont();
        dl->AddText(g_fonts.bold, g_fonts.base * 0.62f, ImVec2(h.s.x - ts.x * 0.5f, h.s.y - ts.y * 0.5f), U32(ImVec4(0.07f, 0.024f, 0.043f, 1)), i ? "R" : "L");
    }
    // trackers: dark rounded squares with a coloured outline and a centre dot; selected = pale ring
    for (size_t i = 0; i < b.trackers.size(); ++i) {
        if (!placed[i])
            continue;
        const auto& t = b.trackers[i];
        const Pt q = proj(at[i].data());
        const bool low = t.battery >= 0 && t.battery < 0.2f;
        const ImVec4 tc = low ? col::Warn : col::Good;
        const float r = 13 * k * q.persp;
        if (static_cast<int>(i) == ui.selTracker)
            dl->AddCircle(q.s, r * 1.9f, U32(col::Text), 32, 3 * k);
        dl->AddRectFilled(ImVec2(q.s.x - r, q.s.y - r), ImVec2(q.s.x + r, q.s.y + r), U32(col::Bg), 8 * k);
        dl->AddRect(ImVec2(q.s.x - r, q.s.y - r), ImVec2(q.s.x + r, q.s.y + r), U32(tc), 8 * k, 0, 5 * k * q.persp);
        dl->AddCircleFilled(q.s, 4 * k, U32(tc));
    }
    dl->PopClipRect();
    // legend
    {
        float lx = p0.x + 4 * k;
        const float ly = p0.y + viewH - 4 * k - g_fonts.base * 0.7f;
        auto key = [&](const ImVec4& cl, const char* text, bool square) {
            if (square)
                dl->AddRectFilled(ImVec2(lx, ly + 3 * k), ImVec2(lx + 10 * k, ly + 13 * k), U32(cl), 2 * k);
            else
                dl->AddCircleFilled(ImVec2(lx + 5 * k, ly + 8 * k), 5 * k, U32(cl));
            dl->AddText(g_fonts.regular, g_fonts.base * 0.7f, ImVec2(lx + 16 * k, ly), U32(col::Dim), text);
            ImGui::PushFont(g_fonts.regular, g_fonts.base * 0.7f);
            lx += 16 * k + ImGui::CalcTextSize(text).x + 16 * k;
            ImGui::PopFont();
        };
        key(ImVec4(0.847f, 0.859f, 0.941f, 1), "Headset", false);
        key(col::Accent, "Controllers", false);
        key(col::Good, "Trackers", true);
        key(col::Warn, "Low battery", true);
        key(ImVec4(0.42f, 0.40f, 0.56f, 1), "Estimated", false);
    }
    // tracker list
    ImGui::SetCursorScreenPos(ImVec2(p0.x + viewW + 24 * k, p0.y));
    ImGui::BeginChild("##trk", ImVec2(listW, viewH), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    if (b.trackers.empty()) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + listW);
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim,
            "No trackers found. Turn on body trackers (SlimeVR, Vive...) and they show up here, so the body above follows you.");
        ImGui::PopTextWrapPos();
    }
    static const char* roleName[Ui::RoleCount] = { "Hip", "Left ankle", "Right ankle", "Tracker", "Chest", "Left thigh", "Right thigh",
        "Left elbow", "Right elbow", "Left shoulder", "Right shoulder" };
    for (size_t i = 0; i < b.trackers.size(); ++i) {
        const auto& t = b.trackers[i];
        ImGui::PushID(static_cast<int>(i));
        const ImVec2 rp = ImGui::GetCursorScreenPos();
        // Rows shrink to fit (up to eleven trackers); the battery bar sits at the row's bottom.
        const float rh = std::min(54 * k, viewH / static_cast<float>(b.trackers.size()));
        if (ImGui::InvisibleButton("##t", ImVec2(listW, rh)))
            ui.selTracker = ui.selTracker == static_cast<int>(i) ? -1 : static_cast<int>(i);
        const bool sel = ui.selTracker == static_cast<int>(i);
        if (sel || ImGui::IsItemHovered())
            dl->AddRectFilled(rp, ImVec2(rp.x + listW, rp.y + rh), U32(ImVec4(1, 1, 1, sel ? 0.10f : 0.05f)), 10 * k);
        const bool low = t.battery >= 0 && t.battery < 0.2f;
        dl->AddRectFilled(ImVec2(rp.x + 10 * k, rp.y + rh * 0.5f - 7 * k), ImVec2(rp.x + 24 * k, rp.y + rh * 0.5f + 7 * k),
            U32(low ? col::Warn : col::Good), 3 * k);
        const char* name = roleName[std::clamp(t.role, 0, Ui::RoleCount - 1)];
        dl->AddText(g_fonts.semibold, g_fonts.base * 0.95f, ImVec2(rp.x + 36 * k, rp.y + 6 * k), U32(col::Text), name);
        {
            ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.95f);
            const float nameW = ImGui::CalcTextSize(name).x;
            ImGui::PopFont();
            const char* st = low ? "Low battery" : sel ? "Ringed in the figure" : "Tap to find it";
            dl->AddText(g_fonts.regular, g_fonts.base * 0.75f, ImVec2(rp.x + 36 * k + std::max(150 * k, nameW + 16 * k), rp.y + 10 * k),
                U32(low ? col::Warn : col::Dim), st);
        }
        if (t.battery >= 0) {
            const float bx = rp.x + 36 * k, by = rp.y + rh - 20 * k, bw = listW - 100 * k;
            dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw, by + 8 * k), U32(col::Track), 4 * k);
            dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw * std::clamp(t.battery, 0.0f, 1.0f), by + 8 * k), U32(low ? col::Warn : col::Good), 4 * k);
            char pc[16];
            snprintf(pc, sizeof(pc), "%.0f%%", t.battery * 100);
            dl->AddText(g_fonts.semibold, g_fonts.base * 0.8f, ImVec2(bx + bw + 10 * k, by - 6 * k), U32(low ? col::Warn : col::Dim), pc);
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + viewH));
    ImGui::Dummy(ImVec2(0, 6 * k));
    Text(g_fonts.regular, g_fonts.base * 0.82f, col::Dim, "Drag to turn the view. Grey joints are estimated from your trackers, headset and controllers.");
    ImGui::PopID();
}

void DrawOverview(DriverLink& link, Ui& ui, float width)
{
    const float gap = 16 * S();
    const float cardW = (width - gap * 2) / 3;
    char v[64];
    UpdateIssues(link, ui);
    HeroCard(link, width);
    ImGui::Dummy(ImVec2(0, 4 * S()));
    UpdateCard(width);
    if (!ui.issues.empty()) { // problems go where they're seen first
        TroubleshootCard(link, ui, width);
        ImGui::Dummy(ImVec2(0, 4 * S()));
    }
    FixCard(link, ui, width); // start from the problem
    ImGui::Dummy(ImVec2(0, 4 * S()));

    const bool streaming = link.StatB("streaming");
    const float fps = link.StatF("sendFps");
    // The headset's refresh rate, from the frame rate (72 / 80 / 90 / 120 Hz): the frame-time budget.
    float refresh = 90;
    for (float hz : { 72.0f, 80.0f, 90.0f, 120.0f })
        if (std::fabs(fps - hz) < std::fabs(fps - refresh))
            refresh = hz;
    const float budgetMs = 1000.0f / refresh;
    snprintf(v, sizeof(v), "%.0f", streaming ? fps : 0.0f);
    const std::vector<float>& fpsHistory = ui.history["sendFps"];
    bool steady = fpsHistory.size() >= 6;
    for (size_t i = fpsHistory.size() > 10 ? fpsHistory.size() - 10 : 0; steady && i < fpsHistory.size(); ++i)
        steady = std::fabs(fpsHistory[i] - refresh) <= 3.0f;
    StatCard("fps", "FRAME RATE", v, "fps", !streaming ? col::Line : fps >= 85 ? col::Good : fps >= 60 ? col::Warn : col::Bad, cardW,
        &fpsHistory, streaming ? (steady ? "steady" : "uneven") : nullptr, steady ? &col::Good : &col::Warn);
    ImGui::SameLine(0, gap);
    snprintf(v, sizeof(v), "%.0f", streaming ? link.StatF("mbps") : 0.0f);
    const bool autoRate = link.StatB("autoBitrate");
    const bool autoLowered = autoRate && link.StatF("bitrateTargetMbps") > 0 && link.StatF("bitrateTargetMbps") + 0.5f < link.StatF("bitrateMaxMbps");
    char rateTag[32];
    snprintf(rateTag, sizeof(rateTag), autoLowered ? "auto, lowered to %.0f" : "auto", link.StatF("bitrateTargetMbps"));
    StatCard("mbps", "BITRATE", v, "Mbps", streaming ? (autoLowered ? col::Warn : col::Accent) : col::Line, cardW, &ui.history["mbps"],
        autoRate && streaming ? rateTag : nullptr, autoLowered ? &col::Warn : &col::Good);
    ImGui::SameLine(0, gap);
    const float enc = link.StatF("encodeMs");
    snprintf(v, sizeof(v), "%.1f", enc);
    char budget[32];
    snprintf(budget, sizeof(budget), "of %.1f ms", budgetMs);
    const ImVec4& encColor = enc <= 0 ? col::Line : enc < budgetMs * 0.8f ? col::Good : enc < budgetMs ? col::Warn : col::Bad;
    StatCard("enc", "ENCODE TIME", v, "ms", encColor, cardW, &ui.history["encodeMs"], enc > 0 ? budget : nullptr);

    ImGui::Dummy(ImVec2(0, 4 * S()));
    snprintf(v, sizeof(v), "%.0f", link.StatF("trackingHz"));
    StatCard("trk", "HEAD TRACKING", v, "Hz", link.StatF("trackingHz") > 60 ? col::Accent2 : col::Line, cardW, &ui.history["trackingHz"]);
    ImGui::SameLine(0, gap);
    DualCard("aud", "AUDIO", "Game sound", link.StatB("gameAudio"), "Mic", link.StatB("mic"), "live", "quiet", cardW);
    if (HasFaceEyes(link)) {
        ImGui::SameLine(0, gap);
        DualCard("face", "FACE & EYES", "Eyes", link.StatB("eyes"), "Face", link.StatB("face"), "tracking", "off", cardW);
    }

    // The headset's own load (sent by newer Quest apps about once a second while streaming).
    if (!link.Stat("hsGpuPct").empty()) {
        ImGui::Dummy(ImVec2(0, 4 * S()));
        const float hz = link.StatF("hsDisplayHz") > 0 ? link.StatF("hsDisplayHz") : refresh;
        const float frameMs = 1000.0f / hz;
        // GPU: the whole headset's load. Past ~60% the Quest Pro's compositor starts showing a
        // diagonal seam now and then (2026-12-08), so warn early.
        const float gpu = link.StatF("hsGpuPct"), appGpu = link.StatF("hsAppGpuMs");
        snprintf(v, sizeof(v), gpu >= 0 ? "%.0f" : "-", gpu);
        char gpuTag[48] = "";
        if (appGpu >= 0)
            snprintf(gpuTag, sizeof(gpuTag), "app %.1f of %.1f ms", appGpu, frameMs);
        const ImVec4& gpuColor = gpu < 0 ? col::Line : gpu < 60 ? col::Good : gpu < 80 ? col::Warn : col::Bad;
        StatCard("hsgpu", "HEADSET GPU", v, "%", gpuColor, cardW, &ui.history["hsGpuPct"], appGpu >= 0 ? gpuTag : nullptr,
            appGpu >= 0 && appGpu > frameMs * 0.5f ? &col::Warn : &col::Good);
        ImGui::SameLine(0, gap);
        // Frames the headset showed from us, and any it had to repeat.
        const float appFps = link.StatF("hsAppFps");
        const int dropped = static_cast<int>(link.StatF("hsDropped"));
        snprintf(v, sizeof(v), "%.0f", appFps);
        char frameTag[48];
        if (dropped > 0)
            snprintf(frameTag, sizeof(frameTag), "%d repeated", dropped);
        else
            snprintf(frameTag, sizeof(frameTag), "of %.0f Hz", hz);
        StatCard("hsfps", "HEADSET FRAMES", v, "fps", appFps >= hz - 3 ? col::Good : appFps >= hz * 0.75f ? col::Warn : col::Bad, cardW,
            &ui.history["hsAppFps"], frameTag, dropped > 0 ? &col::Warn : &col::Good);
        ImGui::SameLine(0, gap);
        // Decoding the video on the headset, and the whole trip (head pose -> picture on screen).
        const float dec = link.StatF("hsDecodeMs"), age = link.StatF("hsPoseAgeMs");
        snprintf(v, sizeof(v), dec >= 0 ? "%.1f" : "-", dec);
        char latTag[48] = "";
        if (age >= 0)
            snprintf(latTag, sizeof(latTag), "latency %.0f ms", age);
        StatCard("hsdec", "DECODE TIME", v, "ms", dec < 0 ? col::Line : dec < 15 ? col::Accent2 : dec < 25 ? col::Warn : col::Bad, cardW,
            &ui.history["hsDecodeMs"], age >= 0 ? latTag : nullptr, age >= 0 && age > 80 ? &col::Warn : &col::Good);
    }

    ImGui::Dummy(ImVec2(0, 8 * S()));
    if (GhostButton("Open VR View")) {
        // Same exe in VR View mode (SteamVR's own VR View stays black with our headset).
        wchar_t exe[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --vrview";
        STARTUPINFOW si{ sizeof(si) };
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }
    if (ImGui::IsItemHovered())
        Hint("A desktop window showing what you see, for recording or for people watching.");
    // CPU / RAM / GPU / VRAM chips, right-aligned on the same row. Click one for what it's made of.
    if (ui.system().valid) {
        const SystemSnapshot& sys = ui.system();
        const ImVec2 bMin = ImGui::GetItemRectMin(), bMax = ImGui::GetItemRectMax();
        const float rightX = ImGui::GetWindowPos().x + ImGui::GetCursorStartPos().x + width;
        char vals[4][32];
        snprintf(vals[0], 32, sys.cpu >= 0 ? "%.0f%%" : "...", sys.cpu);
        snprintf(vals[1], 32, "%.1f / %.0f GB", sys.ramUsedMb / 1024.0f, sys.ramTotalMb / 1024.0f);
        snprintf(vals[2], 32, sys.gpu >= 0 ? "%.0f%%" : "...", sys.gpu);
        snprintf(vals[3], 32, "%.1f / %.0f GB", sys.vramUsedMb / 1024.0f, std::round(sys.vramTotalMb / 1024.0f));
        const float fill[4] = { sys.cpu / 100.0f, sys.ramTotalMb > 0 ? sys.ramUsedMb / sys.ramTotalMb : 0,
            sys.gpu / 100.0f, sys.vramTotalMb > 0 ? sys.vramUsedMb / sys.vramTotalMb : 0 };
        const char* labels[4] = { "CPU", "RAM", "GPU", "VRAM" };
        const float chipGap = 10 * S(), h = bMax.y - bMin.y;
        float widths[4], total = 0;
        for (int i = 0; i < 4; ++i) {
            ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.85f);
            widths[i] = ImGui::CalcTextSize(vals[i]).x;
            ImGui::PopFont();
            ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.68f);
            widths[i] += ImGui::CalcTextSize(labels[i]).x + 3 * 12 * S();
            ImGui::PopFont();
            total += widths[i] + (i ? chipGap : 0);
        }
        float x = rightX - total;
        for (int i = 0; i < 4; ++i) {
            ImGui::SetCursorScreenPos(ImVec2(x, bMin.y));
            if (ResourceChip(labels[i], vals[i], std::clamp(fill[i], 0.0f, 1.0f), ImVec2(widths[i], h)))
                ui.breakdown = i;
            x += widths[i] + chipGap;
        }
    }

    ImGui::Dummy(ImVec2(0, 16 * S()));
    DrawBodyCard(ui, width);
    if (ui.issues.empty()) {
        ImGui::Dummy(ImVec2(0, 8 * S()));
        TroubleshootCard(link, ui, width);
    }
    ImGui::Dummy(ImVec2(0, 8 * S()));
    UpdateRow(width);
}

} // namespace panel
