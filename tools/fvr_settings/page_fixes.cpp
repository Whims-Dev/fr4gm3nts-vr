// Home page: "Something wrong?" - start from the problem, not the settings (asked 2026-12-20). Each fix checks what
// it can from the driver's stats, says what it found in a line or two, and offers the one or two changes that help,
// as buttons. The settings pages stay underneath for people who want them.

#include "panel.h"

namespace panel {

namespace {

struct Fix
{
    const char* label;
    const char* icon; // DrawPageIcon's
};
constexpr Fix kFixes[] = {
    { "Blurry picture", "Picture" },
    { "Stutters", "Overview" },
    { "Nobody hears me", "Audio" },
    { "Too dark", "Display" },
    { "Controllers", "Controllers" },
};

float Stat(DriverLink& link, const char* key) { return link.StatF(key); }

// One finding: a colored dot and a sentence.
void Finding(const ImVec4& c, const char* text, float inner)
{
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float size = g_fonts.base * 0.95f;
    ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(p.x + 6 * S(), p.y + LineHeightOf(g_fonts.regular, size) * 0.5f), 5 * S(), U32(c), 12);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 22 * S());
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner - 22 * S());
    Text(g_fonts.regular, size, col::Text, text);
    ImGui::PopTextWrapPos();
}

// A row of action buttons; returns the one pressed, or -1.
int Actions(std::initializer_list<const char*> labels)
{
    int pressed = -1, i = 0;
    bool first = true;
    ImGui::Dummy(ImVec2(0, 4 * S()));
    for (const char* l : labels) { // (nullptr: a button not offered this time; the others keep their numbers)
        if (l) {
            if (!first)
                ImGui::SameLine(0, 12 * S());
            if (first ? PrimaryButton(l, ImVec2(22, 10)) : GhostButton(l))
                pressed = i;
            first = false;
        }
        ++i;
    }
    ImGui::Dummy(ImVec2(0, 6 * S()));
    return pressed;
}

void Set(DriverLink& link, Ui& ui, const char* key, float v, const char* what) { ApplyValues(link, ui, { { key, v } }, what); }

void StartTest(DriverLink& link, Ui& ui)
{
    link.Command("tune start");
    ui.tuneApplied = static_cast<int>(link.StatF("tuneRun")); // apply the next result, not an old one
}

void Blurry(DriverLink& link, Ui& ui, float inner)
{
    const int state = static_cast<int>(Stat(link, "tuneState"));
    if (state == 1) { // the connection test running: its progress here
        TuneProgress(link, inner);
        return;
    }
    const SettingRow* sharp = FindSetting(link, "sharpening");
    const float target = Stat(link, "bitrateTargetMbps");
    char t[200];
    if (target > 0 && target < 100) {
        snprintf(t, sizeof(t), "The stream runs at %.0f Mbps. More is sharper in motion, if your Wi-Fi holds it: the test finds out.", target);
        Finding(col::Warn, t, inner);
    } else {
        Finding(col::Good, "The bitrate is healthy. The test still checks your Wi-Fi and picks the best for it.", inner);
    }
    if (sharp && sharp->value < 0.15f)
        Finding(col::Warn, "Sharpening is low: a little makes text and edges crisper.", inner);
    Finding(col::Dim, "Games draw at the resolution set in SteamVR (Settings, Video): higher there is sharper too, but costs the graphics card.", inner);
    switch (Actions({ "Run the connection test", "Use Sharpest", sharp && sharp->value < 0.15f ? "Add sharpening" : nullptr })) {
    case 0: StartTest(link, ui); break;
    case 1: ApplyPresetNamed(link, ui, "Sharpest"); break;
    case 2: Set(link, ui, "sharpening", 0.3f, "Added sharpening"); break;
    default: break;
    }
}

void Stutters(DriverLink& link, Ui& ui, float inner)
{
    const float fps = Stat(link, "sendFps");
    float refresh = 90;
    for (float hz : { 72.0f, 80.0f, 90.0f, 120.0f })
        if (std::fabs(fps - hz) < std::fabs(fps - refresh))
            refresh = hz;
    const float budget = 1000.0f / refresh;
    const float lost = Stat(link, "videoLostRecent"), enc = Stat(link, "encodeMs"), wait = Stat(link, "frameWaitMs"), game = Stat(link, "renderFps");
    char t[220];
    bool found = false;
    int wifi = 0, pc = 0, gpu = 0;
    if (lost > 0) {
        snprintf(t, sizeof(t), "Wi-Fi lost %.0f video frames lately: busy Wi-Fi shows as stutters. A lower bitrate rides it out.", lost);
        Finding(col::Bad, t, inner);
        found = true, wifi = 1;
    }
    if (enc > budget * 0.85f) {
        snprintf(t, sizeof(t), "The PC takes %.1f ms to encode each frame, of %.1f ms it has. Less detail in the center gives it room.", enc, budget);
        Finding(col::Bad, t, inner);
        found = true, pc = 1;
    }
    if (wait > 6) {
        snprintf(t, sizeof(t), "Frames wait %.0f ms for the graphics card: it's too busy. Lower the game's graphics or SteamVR's resolution.", wait);
        Finding(col::Bad, t, inner);
        found = true, gpu = 1;
    }
    if (game > 0 && game < refresh - 5) {
        snprintf(t, sizeof(t), "The game itself runs at %.0f fps, below the headset's %.0f Hz: that's the game, not the stream.", game, refresh);
        Finding(col::Warn, t, inner);
        found = true;
    }
    if (!found)
        Finding(col::Good, "Nothing looks wrong right now. If it comes back, open this while it's happening: it reads the last few seconds.", inner);
    int pressed;
    if (gpu)
        pressed = Actions({ "Show what's using the graphics card", wifi || pc ? "Use Smoothest" : nullptr });
    else
        pressed = Actions({ "Use Smoothest", "Run the connection test" });
    if (gpu && pressed == 0)
        ui.breakdown = 2;
    else if ((gpu && pressed == 1) || (!gpu && pressed == 0))
        ApplyPresetNamed(link, ui, "Smoothest");
    else if (!gpu && pressed == 1)
        StartTest(link, ui);
}

void CantHear(DriverLink& link, Ui& ui, float inner)
{
    const SettingRow* muted = FindSetting(link, "micMuted");
    const SettingRow* mode = FindSetting(link, "micMode");
    if (muted && muted->value > 0.5f) {
        Finding(col::Bad, "Your mic is muted.", inner);
        if (Actions({ "Unmute" }) == 0)
            Set(link, ui, "micMuted", 0, "Unmuted the mic");
        return;
    }
    if (!link.StatB("mic"))
        Finding(col::Bad, "No sound is coming from the headset's mic. Is something covering it? The headset app needs its microphone permission too.", inner);
    else
        Finding(col::Good, "The headset's mic is sending.", inner);
    Finding(col::Dim, "In VRChat and Discord, pick the one named \"Steam Streaming Microphone\" as your input.", inner);
    const bool thin = mode && mode->value < 0.5f;
    if (thin)
        Finding(col::Dim, "If you sound thin, like a walkie talkie, Speech mode keeps more of your voice.", inner);
    switch (Actions({ "Set my mic level", thin ? "Use Speech mode" : nullptr })) {
    case 0:
        ui.page = PageOf("Audio");
        ui.micCheckAt = ImGui::GetTime();
        ui.micCheckHeard.clear();
        ui.micCheckResult.clear();
        break;
    case 1: Set(link, ui, "micMode", 1, "Microphone mode: Speech"); break;
    default: break;
    }
}

void TooDark(DriverLink& link, Ui& ui, float inner)
{
    const SettingRow* dimming = FindSetting(link, "localDimming");
    const bool dimmingOn = dimming && dimming->value < 1.5f;
    Finding(col::Dim, "The Dark games look lifts the shadows without washing out the bright parts.", inner);
    if (dimmingOn)
        Finding(col::Warn, "Local dimming can make dark scenes much darker: off keeps them visible.", inner);
    switch (Actions({ "Use Dark games", dimmingOn ? "Turn local dimming off" : nullptr })) {
    case 0: ApplyPresetNamed(link, ui, "Dark games"); break;
    case 1: Set(link, ui, "localDimming", 2, "Local dimming: off"); break;
    default: break;
    }
}

void Controllers(DriverLink& link, Ui& ui, float inner)
{
    const SettingRow* strength = FindSetting(link, "hapticStrength");
    const SettingRow* fingers = FindSetting(link, "fingerCurl");
    Finding(col::Dim, "Weak vibration: Quest motors feel faint at what games ask for. Strong pushes them harder.", inner);
    Finding(col::Dim, "Models off in your hands: nudge them on the Controllers page, under More settings.", inner);
    const bool noFingers = fingers && fingers->value < 0.5f;
    if (noFingers)
        Finding(col::Warn, "Finger tracking is off, so your avatar's fingers won't curl.", inner);
    switch (Actions({ strength && strength->value >= 2.4f ? "Open Controllers" : "Use Strong vibration", "Open Controllers", noFingers ? "Turn on finger tracking" : nullptr })) {
    case 0:
        if (strength && strength->value >= 2.4f) {
            ui.page = PageOf("Controllers");
            ui.moreOpen["Controllers"] = true;
        } else {
            ApplyPresetNamed(link, ui, "Strong");
        }
        break;
    case 1:
        ui.page = PageOf("Controllers");
        ui.moreOpen["Controllers"] = true;
        break;
    case 2: Set(link, ui, "fingerCurl", 1, "Finger tracking on (after a SteamVR restart)"); break;
    default: break;
    }
}

} // namespace

void FixCard(DriverLink& link, Ui& ui, float width)
{
    BeginBox("fix", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    CardLabel("SOMETHING WRONG?");
    // The problems as pills, wrapping to a second row when they don't fit.
    const float left = ImGui::GetCursorPosX(), gap = 12 * S(), h = 52 * S();
    float x = left, y = ImGui::GetCursorPosY();
    for (int i = 0; i < IM_ARRAYSIZE(kFixes); ++i) {
        const float w = 18 * S() + 26 * S() + 12 * S() + g_fonts.semibold->CalcTextSizeA(g_fonts.base, FLT_MAX, 0, kFixes[i].label).x + 24 * S();
        if (x > left && x + w > left + inner)
            x = left, y += h + gap;
        ImGui::SetCursorPos(ImVec2(x, y));
        if (SectionPill(kFixes[i].label, -1, ui.fix == i, false, kFixes[i].icon))
            ui.fix = ui.fix == i ? -1 : i; // (again: closes it)
        x += w + gap;
    }
    ImGui::SetCursorPos(ImVec2(left, y + h + 10 * S()));
    ImGui::Dummy(ImVec2(0, 0));
    if (ui.fix >= 0) {
        if (!link.StatB("streaming") && ui.fix != 3) {
            Finding(col::Warn, "Connect your headset first: these checks read the live stream.", inner);
        } else {
            ImGui::Dummy(ImVec2(0, 4 * S()));
            switch (ui.fix) {
            case 0: Blurry(link, ui, inner); break;
            case 1: Stutters(link, ui, inner); break;
            case 2: CantHear(link, ui, inner); break;
            case 3: TooDark(link, ui, inner); break;
            case 4: Controllers(link, ui, inner); break;
            default: break;
            }
        }
    }
    if (ui.fix < 0) { // the first-run setup, again
        ImGui::Dummy(ImVec2(0, 2 * S()));
        if (GhostButton("Run the setup again"))
            ui.setupStep = 0;
    }
    EndCard();
}

} // namespace panel
