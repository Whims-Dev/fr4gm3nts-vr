// Settings pages (Picture, Display, Audio, Controllers, Face & eyes): setting rows, presets, quick setup.

#include "panel.h"

#include <functional>

namespace panel {

// A round outlined -/+ button for the slider rows. Returns true when pressed.
bool StepButton(const char* id, bool plus)
{
    const float d = 38 * S();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(d, d));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 c(p.x + d * 0.5f, p.y + d * 0.5f);
    if (hovered)
        dl->AddCircleFilled(c, d * 0.5f, U32(ImVec4(1, 1, 1, 0.08f)), 32);
    dl->AddCircle(c, d * 0.5f - 1, U32(col::Pale), 32, std::max(1.5f, 1.5f * S()));
    const float a = d * 0.2f, th = std::max(2.0f, 2.2f * S());
    dl->AddLine(ImVec2(c.x - a, c.y), ImVec2(c.x + a, c.y), U32(col::Text), th);
    if (plus)
        dl->AddLine(ImVec2(c.x, c.y - a), ImVec2(c.x, c.y + a), U32(col::Text), th);
    return clicked;
}

// One setting as a flat row: name, restart tag, Reset and the help text on the left; the control
// (switch, segments, or value + slider with -/+) on the right, vertically centered on the row.
static void DrawSettingCard(DriverLink& link, Ui& ui, SettingRow& r, float width)
{
    const float before = r.value; // for Undo
    ImGui::PushID(r.key.c_str());
    BeginCard("card", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    const float left = ImGui::GetCursorPosX();
    const float right = left + inner; // local x of the row's right content edge
    const float ctrlW = std::min(inner * 0.42f, 340.0f * S());
    const float textW = inner - ctrlW - 36 * S();
    const float rowTop = ImGui::GetCursorPosY();
    const float minRow = 56 * S();
    bool changed = false, stepped = false;

    // ---- left: title (+ tag + reset) and help
    Text(g_fonts.semibold, g_fonts.base * 1.05f, col::Text, r.label.c_str());
    if (!r.live) { // (quiet: the restart banner at the bottom is where it's acted on)
        ImGui::SameLine(0, 12 * S());
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 3 * S());
        Text(g_fonts.regular, g_fonts.base * 0.85f, r.pending ? col::Accent2 : col::Dim, r.pending ? "waiting for a SteamVR restart" : "needs a SteamVR restart");
    }
    // Differences too small to see (a laser drag landing at 1.003) don't count as changed.
    const bool modified = std::fabs(r.value - r.defaultValue) > std::max(1e-4f, (r.max - r.min) * 0.004f);
    if (modified) {
        ImGui::SameLine(0, 10 * S());
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 3 * S());
        if (ResetButton("##reset")) {
            r.value = r.defaultValue;
            link.Set(r);
            ui.Changed("Reset " + r.label, { { r.key, before } });
        }
    }
    if (!r.description.empty()) // the first sentence; the rest behind "More" (less to read at a glance)
        BriefHelp(r.key.c_str(), r.description.c_str(), left + textW);
    if (r.key == "micGainDb") { // how you sound right now, under its help: change the gain and watch it move
        const float level = link.Level("micRms");
        const float t = std::clamp((level + 60.0f) / 60.0f, 0.0f, 1.0f);
        ImGui::Dummy(ImVec2(0, 2 * S()));
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float w = std::min(textW, 360 * S()), h = 8 * S();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), U32(col::Track), h * 0.5f);
        if (t > 0)
            dl->AddRectFilled(p, ImVec2(p.x + w * t, p.y + h), U32(level > -6 ? col::Bad : level > -28 ? col::Good : col::Dim), h * 0.5f);
        ImGui::Dummy(ImVec2(w, h));
        Text(g_fonts.regular, g_fonts.base * 0.8f, col::Dim, level > -6 ? "Too loud: it may crackle" : level > -28 ? "Good while talking" : "Talk to see your level");
    }
    const float leftBottom = ImGui::GetCursorPosY();
    const float rowH = std::max(leftBottom - rowTop - ImGui::GetStyle().ItemSpacing.y, minRow);

    // ---- right: the control
    if (r.kind == "choice") {
        std::vector<std::string> options;
        std::stringstream ss(r.unit);
        for (std::string o; std::getline(ss, o, '/');)
            options.push_back(o);
        const float segH = LineHeightOf(g_fonts.semibold, g_fonts.base * 0.9f) + 16 * S();
        ImGui::SetCursorPos(ImVec2(left, rowTop + (rowH - segH) * 0.5f + 6 * S())); // Segmented lifts itself by 6
        if (Segmented(options, &r.value, right))
            changed = true;
    } else if (r.kind == "bool") {
        ImGui::SetCursorPos(ImVec2(right - 50 * S() - 4 * S(), CenteredY(rowTop, rowH, 28 * S())));
        bool on = r.value > 0.5f;
        if (Switch("##switch", &on)) {
            r.value = on ? 1.0f : 0.0f;
            changed = true;
        }
    } else {
        char v[64];
        if (r.kind == "int")
            snprintf(v, sizeof(v), "%d", static_cast<int>(r.value));
        else
            snprintf(v, sizeof(v), r.max - r.min <= 2.0f ? "%.2f" : "%.1f", r.value);
        std::string shown = v;
        if (!r.unit.empty())
            shown += (r.unit == "x" ? "" : " ") + r.unit;
        const float valueH = LineHeightOf(g_fonts.bold, g_fonts.base * 1.0f);
        const float sliderH = 38 * S();
        const float ctrlH = valueH + 4 * S() + sliderH;
        const float cx = right - ctrlW - 4 * S(), cy = rowTop + (rowH - ctrlH) * 0.5f;
        ImGui::SetCursorPos(ImVec2(cx, cy));
        Text(g_fonts.bold, g_fonts.base * 1.0f, col::Good, shown.c_str());
        if (const char* words = ValueWords(r.key, r.value); *words) { // ("1.30" says little; "brighter shadows" does)
            ImGui::SameLine(0, 10 * S());
            ImGui::SetCursorPosY(cy + (valueH - LineHeightOf(g_fonts.regular, g_fonts.base * 0.9f)) * 0.5f);
            Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim, words);
        }
        // -  slider  +
        const float btn = 38 * S(), gap = 8 * S();
        ImGui::SetCursorPos(ImVec2(cx, cy + valueH + 4 * S()));
        const float span = r.max - r.min;
        const float stepAmt = r.kind == "int" ? (span > 100 ? 5.0f : 1.0f) : span / 40.0f;
        if (StepButton("##minus", false)) {
            r.value = std::max(r.min, r.value - stepAmt);
            stepped = true;
        }
        ImGui::SameLine(0, gap);
        const float sliderW = ctrlW - btn * 2 - gap * 2;
        ImGui::SetNextItemWidth(sliderW);
        // The real slider is invisible; we draw the track, the pink fill and the thumb over it.
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_SliderGrab, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12 * S(), (sliderH - ImGui::GetFontSize()) * 0.5f));
        if (r.kind == "int") {
            int iv = static_cast<int>(r.value);
            if (ImGui::SliderInt("##v", &iv, static_cast<int>(r.min), static_cast<int>(r.max), "")) {
                r.value = static_cast<float>(iv);
                changed = true;
            }
        } else if (ImGui::SliderFloat("##v", &r.value, r.min, r.max, "")) {
            changed = true;
        }
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(5);
        const bool sliderActivated = ImGui::IsItemActivated(), sliderActive = ImGui::IsItemActive(),
                   sliderDeactivated = ImGui::IsItemDeactivated(), sliderReleased = ImGui::IsItemDeactivatedAfterEdit();
        {
            const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            const float knob = 13 * S(), cyy = (a.y + b.y) * 0.5f, x0 = a.x + knob, x1 = b.x - knob;
            const float t = span > 0 ? std::clamp((r.value - r.min) / span, 0.0f, 1.0f) : 0.0f;
            const float kx = x0 + (x1 - x0) * t, th = 4 * S();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(ImVec2(x0 - th, cyy - th), ImVec2(x1 + th, cyy + th), U32(col::Track), th);
            dl->AddRectFilled(ImVec2(x0 - th, cyy - th), ImVec2(kx + th, cyy + th), U32(col::Accent), th);
            if (r.defaultValue > r.min && r.defaultValue < r.max) { // tick at the default
                const float dx = x0 + (x1 - x0) * (r.defaultValue - r.min) / span;
                dl->AddRectFilled(ImVec2(dx - 1.5f * S(), cyy - 9 * S()), ImVec2(dx + 1.5f * S(), cyy + 9 * S()), U32(col::Dim, 0.8f), 2 * S());
            }
            const bool hot = ImGui::IsItemHovered() || sliderActive;
            dl->AddCircleFilled(ImVec2(kx, cyy), knob + (hot ? 5.0f : 3.0f) * S(), U32(col::Accent), 32); // pink ring
            dl->AddCircleFilled(ImVec2(kx, cyy), knob, U32(col::Ink), 32);
            dl->AddCircleFilled(ImVec2(kx, cyy), knob - 2.5f * S(), U32(col::Pale), 32);
        }
        ImGui::SameLine(0, gap);
        if (StepButton("##plus", true)) {
            r.value = std::min(r.max, r.value + stepAmt);
            stepped = true;
        }
        if (sliderActivated)
            ui.dragStart[r.key] = before;
        if (sliderActive)
            link.editing = r.key;
        if (sliderDeactivated)
            link.editing.clear();
        // Gains and offsets follow the slider live; whole-number and restart-only settings
        // apply on release so a stray laser click can't jump the stream around.
        const bool followDrag = r.live && r.kind == "float";
        // Float sliders snap to the default when let go close to it, so "back to normal" is
        // easy to hit with a laser.
        if (sliderReleased && r.kind == "float" && std::fabs(r.value - r.defaultValue) < span * 0.02f)
            r.value = r.defaultValue;
        if ((changed && followDrag) || sliderReleased || stepped)
            link.Set(r);
        if (stepped)
            ui.Changed("Changed " + r.label, { { r.key, before } });
        if (sliderReleased) {
            auto it = ui.dragStart.find(r.key);
            if (it != ui.dragStart.end() && it->second != r.value)
                ui.Changed("Changed " + r.label, { { r.key, it->second } });
        }
    }
    if (r.kind == "bool" || r.kind == "choice") {
        if (changed) {
            link.Set(r);
            ui.Changed("Changed " + r.label, { { r.key, before } });
        }
    }
    // Close the row at its full height.
    ImGui::SetCursorPos(ImVec2(left, rowTop + rowH));
    ImGui::Dummy(ImVec2(0, 0));
    EndCard();
    ImGui::PopID();
}

SettingRow* FindSetting(DriverLink& link, const char* key)
{
    for (SettingRow& r : link.settings)
        if (r.key == key)
            return &r;
    return nullptr;
}

// Sets several settings at once, as one undoable change.
void ApplyValues(DriverLink& link, Ui& ui, const std::vector<std::pair<const char*, float>>& values, std::string what)
{
    std::vector<std::pair<std::string, float>> undo;
    for (const auto& [key, v] : values) {
        if (SettingRow* r = FindSetting(link, key)) {
            if (std::fabs(r->value - v) < 1e-4f)
                continue;
            undo.emplace_back(r->key, r->value);
            r->value = v;
            link.Set(*r);
        }
    }
    if (!undo.empty())
        ui.Changed(std::move(what), std::move(undo));
}

struct Preset
{
    const char* name;
    const char* blurb;
    std::vector<std::pair<const char*, float>> values;
};
// Display page: picture looks (the headset's colors, on top of the game's).
static const std::vector<Preset>& DisplayPresets()
{
    static const std::vector<Preset> presets = {
        { "Natural", "As the game made it",
            { { "localDimming", 0.0f }, { "gamma", 1.0f }, { "brightness", 0.0f }, { "contrast", 1.0f }, { "saturation", 1.0f } } },
        { "Dark games", "See into the shadows",
            { { "localDimming", 2.0f }, { "gamma", 1.3f }, { "brightness", 0.05f }, { "contrast", 1.0f }, { "saturation", 1.0f } } },
        { "Vivid", "Punchier color, deep blacks",
            { { "localDimming", 1.0f }, { "gamma", 1.0f }, { "brightness", 0.0f }, { "contrast", 1.1f }, { "saturation", 1.25f } } },
    };
    return presets;
}

// Controllers page: how strong games' vibrations feel.
static const std::vector<Preset>& HapticPresets()
{
    static const std::vector<Preset> presets = {
        { "Light", "Exactly what games send", { { "hapticStrength", 1.0f }, { "hapticMinMs", 10.0f } } },
        { "Normal", "Like other headsets", { { "hapticStrength", 1.5f }, { "hapticMinMs", 15.0f } } },
        { "Strong", "Feel every click", { { "hapticStrength", 2.5f }, { "hapticMinMs", 25.0f } } },
    };
    return presets;
}

static const std::vector<Preset>& Presets()
{
    static const std::vector<Preset> presets = {
        { "Sharpest", "Strong Wi-Fi, router nearby",
            { { "bitrateMbps", 200.0f }, { "sharpening", 0.3f }, { "foveationDensity", 1.4f }, { "foveationCenterSize", 0.5f }, { "autoBitrate", 1.0f } } },
        { "Balanced", "Good for most setups",
            { { "bitrateMbps", 150.0f }, { "sharpening", 0.25f }, { "foveationDensity", 1.3f }, { "foveationCenterSize", 0.5f }, { "autoBitrate", 1.0f } } },
        { "Smoothest", "Busy or far-away Wi-Fi",
            { { "bitrateMbps", 90.0f }, { "sharpening", 0.2f }, { "foveationDensity", 1.2f }, { "foveationCenterSize", 0.55f }, { "autoBitrate", 1.0f } } },
    };
    return presets;
}

// A finished connection test's result goes in once, whichever page started the test (called
// every frame from DrawPanel; it used to live on the Picture page, so a test started from the
// Overview's troubleshooting card never got applied).
void ApplyTuneResult(DriverLink& link, Ui& ui)
{
    const int state = static_cast<int>(link.StatF("tuneState")), run = static_cast<int>(link.StatF("tuneRun"));
    if (state != 2 || run <= 0 || ui.tuneApplied == -1 || ui.tuneApplied >= run)
        return;
    const float mbps = link.StatF("tuneRecommendedMbps");
    char what[96];
    snprintf(what, sizeof(what), "Connection test done: bitrate set to %.0f Mbps", mbps);
    ApplyValues(link, ui, { { "bitrateMbps", mbps }, { "autoBitrate", 1.0f } }, what);
    ui.tuneApplied = run;
}

// While the connection test runs: the step it's at and a progress bar, `width` wide.
void TuneProgress(DriverLink& link, float width)
{
    char b[96];
    snprintf(b, sizeof(b), "Testing your connection at %.0f Mbps...", link.StatF("tuneStepMbps"));
    Text(g_fonts.semibold, g_fonts.base, col::Text, b);
    ImGui::Dummy(ImVec2(0, 4 * S()));
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float h = 8 * S();
    dl->AddRectFilled(p, ImVec2(p.x + width, p.y + h), U32(ImVec4(1, 1, 1, 0.08f)), h * 0.5f);
    GradientBar(dl, p, ImVec2(p.x + std::max(h, width * std::clamp(link.StatF("tuneProgress"), 0.0f, 1.0f)), p.y + h), col::Accent, col::Accent2);
    ImGui::Dummy(ImVec2(width, h + 4 * S()));
    Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim, "About 12 seconds. The picture may soften or hiccup for a moment while it finds the limit.");
}

// Plain-words result of the connection test, line by line.
static std::vector<std::pair<std::string, ImVec4>> TuneExplanation(DriverLink& link)
{
    std::vector<std::pair<std::string, ImVec4>> lines;
    char b[256];
    const float mhz = link.StatF("wifiMhz"), linkMbps = link.StatF("wifiLinkMbps"), rssi = link.StatF("wifiRssi");
    if (linkMbps > 0) {
        const char* band = mhz < 3000 ? "2.4 GHz" : mhz < 5900 ? "5 GHz" : "6 GHz";
        const char* signal = rssi > -55 ? "excellent" : rssi > -67 ? "good" : rssi > -75 ? "fair" : "weak";
        snprintf(b, sizeof(b), "Wi-Fi: %s band, %.0f Mbps link, signal %.0f dBm (%s), round trip %.0f ms.", band, linkMbps, rssi, signal,
            link.StatF("tuneRttMs"));
        lines.emplace_back(b, col::Text);
    }
    const float ok = link.StatF("tuneMaxOkMbps"), failed = link.StatF("tuneFailedAtMbps");
    if (ok > 0 && failed > 0)
        snprintf(b, sizeof(b), "The stream held up to %.0f Mbps with no lost frames and started losing them at %.0f.", ok, failed);
    else if (ok > 0)
        snprintf(b, sizeof(b), "The stream held up all the way to %.0f Mbps, the most it tests.", ok);
    else
        snprintf(b, sizeof(b), "Frames were lost even at %.0f Mbps: the Wi-Fi is struggling right now.", failed);
    lines.emplace_back(b, col::Text);
    const float enc = link.StatF("tuneEncodeMs");
    if (enc > 0) {
        const std::string gpu = link.system.gpuName.empty() ? "your GPU" : link.system.gpuName;
        snprintf(b, sizeof(b), enc < 9.5f ? "Encoder: %.1f ms per frame on %s, fine for 90 Hz." : "Encoder: %.1f ms per frame on %s, near its limit for 90 Hz.",
            enc, gpu.c_str());
        lines.emplace_back(b, enc < 9.5f ? col::Text : col::Warn);
    }
    snprintf(b, sizeof(b), "Set the bitrate to %.0f Mbps, with auto bitrate on to ride out busy moments.", link.StatF("tuneRecommendedMbps"));
    lines.emplace_back(b, col::Accent);
    if (linkMbps > 0 && mhz < 3000)
        lines.emplace_back("Tip: 2.4 GHz is slow and crowded. If your router has 5 or 6 GHz, connect the headset to that.", col::Warn);
    else if (linkMbps > 0 && rssi <= -67)
        lines.emplace_back("Tip: the signal is on the weak side. Being closer to the router helps most.", col::Warn);
    if (enc >= 9.5f) { // (Encoder quality starts at its lowest: only suggest it when it can go lower)
        const SettingRow* preset = FindSetting(link, "encoderPreset");
        lines.emplace_back(preset && preset->value > 1.5f ? "Tip: lower Encoder quality, or set a lower Foveation center detail, to give the encoder room."
                                                          : "Tip: set a lower Foveation center detail, or a lower bitrate, to give the encoder room.", col::Warn);
    }
    return lines;
}

// The preset tiles' icons, drawn from lines and arcs on a 64-unit grid (no icon font): a
// target (sharpest), a half-filled dial (balanced), a wave over a line (smoothest). Drawn
// twice, periwinkle offset under pink, like the page's other "sticker" shadows.
static void DrawPresetIcon(ImDrawList* dl, int which, ImVec2 at, float size)
{
    const float u = size / 64.0f;
    for (int layer = 0; layer < 2; ++layer) {
        const ImVec2 o(at.x + (layer == 0 ? 5 * u : 0), at.y + (layer == 0 ? 5 * u : 0));
        const ImU32 c = U32(layer == 0 ? col::Accent2 : col::Accent);
        auto P = [&](float x, float y) { return ImVec2(o.x + x * u, o.y + y * u); };
        const float w = 5 * u;
        if (which == 0) {
            dl->AddCircle(P(30, 30), 20 * u, c, 40, w);
            dl->AddCircleFilled(P(30, 30), 7 * u, c, 20);
            dl->AddLine(P(30, 2), P(30, 12), c, w);
            dl->AddLine(P(30, 48), P(30, 58), c, w);
            dl->AddLine(P(2, 30), P(12, 30), c, w);
            dl->AddLine(P(48, 30), P(58, 30), c, w);
        } else if (which == 1) {
            dl->AddCircle(P(30, 30), 21 * u, c, 40, w);
            dl->PathArcTo(P(30, 30), 21 * u, -1.5707963f, 1.5707963f, 20);
            dl->PathFillConvex(c);
        } else {
            dl->PathLineTo(P(4, 36));
            dl->PathBezierCubicCurveTo(P(12, 16), P(18, 16), P(22, 36));
            dl->PathBezierCubicCurveTo(P(26, 56), P(32, 56), P(40, 36));
            dl->PathBezierCubicCurveTo(P(48, 16), P(50, 16), P(56, 30));
            dl->PathStroke(c, ImDrawFlags_None, w);
            dl->AddLine(P(8, 52), P(52, 52), c, 4 * u);
        }
    }
}

// Big preset tiles (Picture, Display, Controllers): the one in use outlined pale with a periwinkle shadow and an ON tag.
static void PresetTiles(DriverLink& link, Ui& ui, const std::vector<Preset>& presets, float inner, void (*icons)(ImDrawList*, int, ImVec2, float))
{
    const float gap = 16 * S(), shadow = 7 * S();
    const float bw = (inner - gap * 2 - shadow) / 3;
    const float tileH = g_fonts.base * 8.4f, rounding = 16 * S();
    for (size_t i = 0; i < presets.size(); ++i) {
        const Preset& pr = presets[i];
        bool active = true;
        float presetMbps = 0;
        for (const auto& [key, v] : pr.values) {
            const SettingRow* r = FindSetting(link, key);
            if (!r || std::fabs(r->value - v) > 1e-3f)
                active = false;
            if (std::strcmp(key, "bitrateMbps") == 0)
                presetMbps = v;
        }
        if (i)
            ImGui::SameLine(0, gap);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const ImVec2 q(p.x + bw, p.y + tileH);
        ImGui::PushID(static_cast<int>(i));
        const bool clicked = ImGui::InvisibleButton("preset", ImVec2(bw, tileH + shadow));
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        if (active)
            dl->AddRectFilled(ImVec2(p.x + shadow, p.y + shadow), ImVec2(q.x + shadow, q.y + shadow), U32(col::Accent2), rounding);
        dl->AddRectFilled(p, q, active ? U32(ImVec4(0.110f, 0.102f, 0.200f, 1.0f)) : hovered ? U32(col::CardHover) : U32(col::Tile), rounding);
        dl->AddRect(p, q, active ? U32(col::Pale) : hovered ? U32(col::Dim, 0.5f) : U32(col::Line), rounding, 0, 2.0f * S());
        const float padX = 28 * S(), padY = 24 * S();
        const float icon = 46 * S();
        icons(dl, static_cast<int>(i), ImVec2(p.x + padX, p.y + padY), icon);
        const float nameSize = g_fonts.base * 1.45f, blurbSize = g_fonts.base * 0.95f;
        const float nameY = p.y + padY + icon + 14 * S();
        dl->AddText(g_fonts.bold, nameSize, ImVec2(p.x + padX, nameY), U32(col::Text), pr.name);
        char blurb[96];
        const bool waiting = std::any_of(pr.values.begin(), pr.values.end(), [&](const auto& kv) { // (e.g. foveation: only when SteamVR starts)
            const SettingRow* r = FindSetting(link, kv.first);
            return r && r->pending;
        });
        if (active && waiting)
            snprintf(blurb, sizeof(blurb), "Restart SteamVR to finish");
        else if (active && presetMbps > 0)
            snprintf(blurb, sizeof(blurb), "%s \xc2\xb7 %.0f Mbps", pr.blurb, presetMbps);
        else
            snprintf(blurb, sizeof(blurb), "%s", pr.blurb);
        dl->AddText(g_fonts.regular, blurbSize, ImVec2(p.x + padX, nameY + LineHeightOf(g_fonts.bold, nameSize) + 4 * S()), U32(col::Dim), blurb);
        if (active) { // "ON" tag with a drawn check mark (top right)
            ImGui::PushFont(g_fonts.bold, g_fonts.base * 0.8f);
            const ImVec2 ts = ImGui::CalcTextSize("ON");
            ImGui::PopFont();
            const float check = ts.y * 0.6f, tagPadX = 12 * S(), tagH = ts.y + 8 * S();
            const float tagW = tagPadX * 2 + check + 6 * S() + ts.x;
            const ImVec2 ta(q.x - 20 * S() - tagW, p.y + 18 * S());
            dl->AddRectFilled(ta, ImVec2(ta.x + tagW, ta.y + tagH), U32(col::Pale), tagH * 0.5f);
            const float cx = ta.x + tagPadX, cy = ta.y + tagH * 0.5f;
            const ImVec2 tick[3] = { ImVec2(cx, cy), ImVec2(cx + check * 0.38f, cy + check * 0.38f), ImVec2(cx + check, cy - check * 0.45f) };
            dl->AddPolyline(tick, 3, U32(col::Ink), ImDrawFlags_None, 2.2f * S());
            dl->AddText(g_fonts.bold, g_fonts.base * 0.8f, ImVec2(cx + check + 6 * S(), ta.y + 4 * S()), U32(col::Ink), "ON");
        }
        if (clicked && !active)
            ApplyValues(link, ui, pr.values, std::string("Applied ") + pr.name);
    }

}

// Display presets' icons: a sun, a moon, a drop of color (two layers like DrawPresetIcon).
static void DrawLookIcon(ImDrawList* dl, int which, ImVec2 at, float size)
{
    const float u = size / 64.0f;
    for (int layer = 0; layer < 2; ++layer) {
        const ImVec2 o(at.x + (layer == 0 ? 5 * u : 0), at.y + (layer == 0 ? 5 * u : 0));
        const ImU32 c = U32(layer == 0 ? col::Accent2 : col::Accent);
        auto P = [&](float x, float y) { return ImVec2(o.x + x * u, o.y + y * u); };
        const float w = 5 * u;
        if (which == 0) {
            dl->AddCircleFilled(P(30, 30), 12 * u, c, 24);
            for (int k = 0; k < 8; ++k) {
                const float a = k * 0.785398f;
                dl->AddLine(P(30 + std::cos(a) * 19, 30 + std::sin(a) * 19), P(30 + std::cos(a) * 27, 30 + std::sin(a) * 27), c, w);
            }
        } else if (which == 1) { // a crescent: an arc out and a deeper arc back
            dl->PathArcTo(P(30, 30), 24 * u, 0.9f, 5.4f, 28);
            dl->PathArcTo(P(40, 24), 18 * u, 4.2f, 1.9f, 20);
            dl->PathFillConcave(c);
        } else {
            dl->PathLineTo(P(30, 4));
            dl->PathBezierCubicCurveTo(P(40, 20), P(52, 30), P(52, 40));
            dl->PathArcTo(P(30, 40), 22 * u, 0.0f, 3.14159f, 20);
            dl->PathBezierCubicCurveTo(P(8, 30), P(20, 20), P(30, 4));
            dl->PathFillConcave(c);
        }
    }
}

// Vibration presets' icons: one, two or three waves beside a dot.
static void DrawBuzzIcon(ImDrawList* dl, int which, ImVec2 at, float size)
{
    const float u = size / 64.0f;
    for (int layer = 0; layer < 2; ++layer) {
        const ImVec2 o(at.x + (layer == 0 ? 5 * u : 0), at.y + (layer == 0 ? 5 * u : 0));
        const ImU32 c = U32(layer == 0 ? col::Accent2 : col::Accent);
        auto P = [&](float x, float y) { return ImVec2(o.x + x * u, o.y + y * u); };
        dl->AddCircleFilled(P(14, 30), 8 * u, c, 20);
        for (int k = 0; k <= which; ++k) {
            dl->PathArcTo(P(14, 30), (20 + k * 12) * u, -0.8f, 0.8f, 12);
            dl->PathStroke(c, ImDrawFlags_None, 5 * u);
        }
    }
}

// Applies a preset by its name, from any page's list (the Home page's fixes). False: no such preset.
bool ApplyPresetNamed(DriverLink& link, Ui& ui, const char* name)
{
    for (const std::vector<Preset>* list : { &Presets(), &DisplayPresets(), &HapticPresets() })
        for (const Preset& p : *list)
            if (std::strcmp(p.name, name) == 0) {
                ApplyValues(link, ui, p.values, std::string("Applied ") + p.name);
                return true;
            }
    return false;
}

// A card of preset tiles for the Display and Controllers pages.
static void PresetCard(DriverLink& link, Ui& ui, float width, const char* id, const char* label, const std::vector<Preset>& presets,
    void (*icons)(ImDrawList*, int, ImVec2, float), const std::function<void(float)>& below = nullptr)
{
    BeginBox(id, width);
    const float inner = ImGui::GetContentRegionAvail().x;
    CardLabel(label);
    PresetTiles(link, ui, presets, inner, icons);
    if (below) {
        ImGui::Dummy(ImVec2(0, 14 * S()));
        below(inner);
    }
    EndCard();
    ImGui::Dummy(ImVec2(0, 4 * S()));
}

// Audio page: "Set my mic level" listens for 5 s while you talk, then sets Microphone gain so your voice sits around
// -20 dBFS (loud and clear in VRChat and Discord, with room before it clips). The meter reads after the gain, so the
// change is the difference from where you are.
void MicCheckBody(DriverLink& link, Ui& ui, float inner)
{
    constexpr double kListen = 5.0;
    SettingRow* gain = FindSetting(link, "micGainDb");
    SettingRow* muted = FindSetting(link, "micMuted");
    const bool streaming = link.StatB("streaming");
    const double now = ImGui::GetTime();
    if (ui.micCheckAt > 0) {
        const float rms = link.Level("micRms");
        if (rms > -55.0f) // (speaking, not the room)
            ui.micCheckHeard.push_back(rms);
        const float t = static_cast<float>((now - ui.micCheckAt) / kListen);
        Text(g_fonts.semibold, g_fonts.base * 1.0f, col::Text, "Talk normally, like you would to a friend...");
        ImGui::Dummy(ImVec2(0, 6 * S()));
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float h = 10 * S();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p, ImVec2(p.x + inner, p.y + h), U32(col::Track), h * 0.5f);
        dl->AddRectFilled(p, ImVec2(p.x + inner * std::min(t, 1.0f), p.y + h), U32(col::Accent), h * 0.5f);
        ImGui::Dummy(ImVec2(inner, h));
        if (t >= 1 && gain) {
            ui.micCheckAt = 0;
            std::vector<float>& heard = ui.micCheckHeard;
            if (heard.size() < 20) {
                ui.micCheckResult = "Didn't hear you. Is the mic muted, or the headset's mic blocked?";
            } else {
                std::sort(heard.begin(), heard.end());
                const float voice = heard[heard.size() * 7 / 10], loudest = heard.back();
                float change = -20.0f - voice;
                change = std::min(change, -6.0f - loudest); // (the loudest moment stays clear of clipping)
                const float was = gain->value;
                gain->value = std::clamp(std::round((was + change) * 2) / 2, gain->min, gain->max);
                char line[160];
                if (std::fabs(gain->value - was) < 0.75f) {
                    snprintf(line, sizeof(line), "You sound just right. Microphone gain stays at %+.1f dB.", was);
                } else {
                    link.Set(*gain);
                    ui.Changed("Set the mic level", { { gain->key, was } });
                    snprintf(line, sizeof(line), "You were a little %s. Microphone gain: %+.1f dB -> %+.1f dB.", gain->value > was ? "quiet" : "loud", was, gain->value);
                }
                ui.micCheckResult = line;
            }
            heard.clear();
        }
    } else {
        const bool canListen = streaming && gain && !(muted && muted->value > 0.5f);
        ImGui::BeginDisabled(!canListen);
        if (GhostButton("Set my mic level")) {
            ui.micCheckAt = now;
            ui.micCheckHeard.clear();
            ui.micCheckResult.clear();
        }
        ImGui::EndDisabled();
        const ImVec2 bMax = ImGui::GetItemRectMax(), bMin = ImGui::GetItemRectMin();
        const float hintSize = g_fonts.base * 0.9f;
        ImGui::GetWindowDrawList()->AddText(g_fonts.regular, hintSize,
            ImVec2(bMax.x + 18 * S(), CenteredY(bMin.y, bMax.y - bMin.y, LineHeightOf(g_fonts.regular, hintSize))), U32(col::Dim),
            !streaming ? "Connect your headset first." : muted && muted->value > 0.5f ? "Unmute first." : "Talk for 5 seconds; it sets how loud others hear you.");
        if (!ui.micCheckResult.empty()) {
            ImGui::Dummy(ImVec2(0, 6 * S()));
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
            Text(g_fonts.regular, g_fonts.base * 0.9f, col::Good, ui.micCheckResult.c_str());
            ImGui::PopTextWrapPos();
        }
    }
}

static void MicCheckCard(DriverLink& link, Ui& ui, float width)
{
    BeginBox("miccheck", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    CardLabel("MIC CHECK");
    MicCheckBody(link, ui, inner);
    EndCard();
    ImGui::Dummy(ImVec2(0, 4 * S()));
}

void PictureChoice(DriverLink& link, Ui& ui, float inner)
{
    PresetTiles(link, ui, Presets(), inner, DrawPresetIcon);

    // The connection test, under the tiles.
    ImGui::Dummy(ImVec2(0, 14 * S()));
    const int state = static_cast<int>(link.StatF("tuneState"));
    const bool streaming = link.StatB("streaming");
    const int run = static_cast<int>(link.StatF("tuneRun"));
    if (state == 1) {
        TuneProgress(link, inner);
    } else {
        const float rowY = ImGui::GetCursorPosY();
        ImGui::BeginDisabled(!streaming);
        if (GhostButton("Find the best settings for my setup")) {
            link.Command("tune start");
            ui.tuneApplied = run; // apply the next result, not an old one
        }
        ImGui::EndDisabled();
        const float buttonH = ImGui::GetItemRectSize().y;
        // (drawn, not ImGui::Text: next to a button that would sit at the button's text offset, too low)
        const ImVec2 bMax = ImGui::GetItemRectMax(), bMin = ImGui::GetItemRectMin();
        const float hintSize = g_fonts.base * 0.9f;
        ImGui::GetWindowDrawList()->AddText(g_fonts.regular, hintSize,
            ImVec2(bMax.x + 18 * S(), CenteredY(bMin.y, buttonH, LineHeightOf(g_fonts.regular, hintSize))), U32(col::Dim),
            streaming ? "Checks your Wi-Fi, PC and a live test, then sets the bitrate." : "Connect your headset first: it needs a live stream.");
        ImGui::SetCursorPosY(rowY + buttonH);
        ImGui::Dummy(ImVec2(0, 0));
        if (state == 2 && ui.tuneApplied == run && run > 0) {
            ImGui::Dummy(ImVec2(0, 8 * S()));
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
            for (const auto& [line, c] : TuneExplanation(link))
                Text(g_fonts.regular, g_fonts.base * 0.9f, c, line.c_str());
            ImGui::PopTextWrapPos();
        }
    }
}

static void QuickSetupCard(DriverLink& link, Ui& ui, float width)
{
    BeginBox("quick", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    CardLabel("QUICK SETUP");
    PictureChoice(link, ui, inner);
    EndCard();
}

// The level icon (sliders): three faders with caps, on a 24-unit grid centered on c.
static void DrawLevelIcon(ImDrawList* dl, ImVec2 c, float s, ImU32 color)
{
    const float u = s / 24.0f, th = 2.4f * u;
    auto P = [&](float x, float y) { return ImVec2(c.x + (x - 12) * u, c.y + (y - 12) * u); };
    dl->AddLine(P(3, 8), P(7, 8), color, th);
    dl->AddLine(P(3, 16), P(7, 16), color, th);
    dl->AddLine(P(17, 8), P(21, 8), color, th);
    dl->AddLine(P(17, 16), P(21, 16), color, th);
    dl->AddLine(P(8, 5), P(8, 19), color, th);
    dl->AddLine(P(12, 8), P(12, 16), color, th);
    dl->AddLine(P(16, 5), P(16, 19), color, th);
}

// Audio page: the soundboard's sounds, each with a preview button, how loud it is (a gain
// slider in dB) and a level button; "Level all" and auto-leveling for new sounds.
static void SoundboardCard(Ui& ui, float width)
{
    sb::Board* board = ui.board;
    if (!board)
        return;
    const float k = S();
    BeginCard("soundboard", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    const float left = ImGui::GetCursorPosX();
    CardLabel("SOUNDBOARD");
    ImGui::PushTextWrapPos(left + inner);
    Text(g_fonts.regular, g_fonts.base * 0.88f, col::Dim,
        "Sounds play into your mic from the watch. Add them from your PC's folders here; each one's slider sets how loud it is.");
    ImGui::PopTextWrapPos();
    if (board->Running() && !board->MicFound())
        Text(g_fonts.regular, g_fonts.base * 0.88f, col::Warn, "Steam's virtual microphone wasn't found, so sounds only play for you.");
    if (!ui.soundNote.empty() && media::SteadyNow() - ui.soundNoteAt < 4.0) // "Removed X (it's in the Recycle Bin)"
        Text(g_fonts.semibold, g_fonts.base * 0.88f, col::Good, ui.soundNote.c_str());
    ImGui::Dummy(ImVec2(0, 8 * k));

    // Level all   [o] Level new sounds automatically          Open sounds folder
    const float barTop = ImGui::GetCursorPosY(), barH = 52 * k;
    ImGui::SetCursorPos(ImVec2(left, barTop + (barH - (LineHeightOf(g_fonts.semibold, g_fonts.base) + 20 * k)) * 0.5f));
    if (PrimaryButton("        Level all", ImVec2(20, 10)))
        board->LevelAll();
    {
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        DrawLevelIcon(ImGui::GetWindowDrawList(), ImVec2(a.x + 36 * k, (a.y + b.y) * 0.5f), 24 * k, U32(col::Ink));
    }
    ImGui::SameLine(0, 14 * k);
    if (GhostButton("        Trim all", ImVec2(20, 10)))
        board->TrimAll();
    {
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        DrawScissorsIcon(ImGui::GetWindowDrawList(), ImVec2(a.x + 36 * k, (a.y + b.y) * 0.5f), 24 * k, U32(ImGui::IsItemHovered() ? col::Good : col::Text));
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Leave out the silence at the start and end of every sound (the files aren't changed)");
    }
    ImGui::SameLine(0, 30 * k);
    {
        ImGui::SetCursorPosY(CenteredY(barTop, barH, 28 * k));
        bool on = board->AutoLevel();
        if (Switch("##autolevel", &on))
            board->SetAutoLevel(on);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 sw = ImGui::GetItemRectMin();
        const float tx = sw.x + 62 * k;
        const float t1 = g_fonts.base * 0.92f, t2 = g_fonts.base * 0.75f;
        const float h = LineHeightOf(g_fonts.regular, t1) + LineHeightOf(g_fonts.regular, t2);
        const float ty = sw.y + 14 * k - h * 0.5f;
        dl->AddText(g_fonts.regular, t1, ImVec2(tx, ty), U32(col::Text), "Level new sounds automatically");
        dl->AddText(g_fonts.regular, t2, ImVec2(tx, ty + LineHeightOf(g_fonts.regular, t1)), U32(col::Dim),
            "Evens out each sound's loudness when you add it, like Soundpad");
    }
    {
        ImGui::PushFont(g_fonts.semibold, g_fonts.base);
        const float bw = ImGui::CalcTextSize("+  Add sounds").x + 36 * k;
        ImGui::PopFont();
        ImGui::SetCursorPos(ImVec2(left + inner - bw - 4 * k, barTop + (barH - (LineHeightOf(g_fonts.semibold, g_fonts.base) + 16 * k)) * 0.5f));
        if (GhostButton("+  Add sounds", ImVec2(18, 8)))
            ui.soundFilesWanted = true; // the Files card, in front of you
    }
    ImGui::SetCursorPos(ImVec2(left, barTop + barH + 14 * k));

    // The sounds.
    if (ui.sounds.empty()) {
        ImGui::GetWindowDrawList()->AddLine(ImGui::GetCursorScreenPos(), ImVec2(ImGui::GetCursorScreenPos().x + inner, ImGui::GetCursorScreenPos().y), U32(col::Line), 1.5f * k);
        ImGui::Dummy(ImVec2(0, 14 * k));
        Text(g_fonts.regular, g_fonts.base * 0.92f, col::Dim, "No sounds yet. Press Add sounds to pick MP3, WAV, M4A or FLAC files from your PC; they show up here and on the watch.");
        ImGui::Dummy(ImVec2(0, 4 * k));
        EndCard();
        return;
    }
    // "much louder than the rest": against the middle of the others, as they'll be heard.
    std::vector<float> heard;
    for (const sb::SoundInfo& s : ui.sounds)
        if (!s.failed && !s.measuring && s.loudnessDb > -99)
            heard.push_back(s.loudnessDb + s.gainDb);
    std::sort(heard.begin(), heard.end());
    const float middle = heard.empty() ? -20.0f : heard[heard.size() / 2];
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float rowH = 70 * k, playD = 46 * k, nameW = 250 * k, dbW = 92 * k, lvW = 58 * k, gap = 18 * k;
    // Removing: a row's trash button turns into a red "Remove" for a second press (for 4 s).
    static const char* shotAsk = std::getenv("FVR_SHOT_SOUND_ASK"); // (screenshots: that file asking)
    static std::string askFile = shotAsk ? shotAsk : "";
    static double askAt = shotAsk ? 1e30 : 0;
    if (!askFile.empty() && ImGui::GetTime() - askAt > 4.0)
        askFile.clear();
    const float removePx = g_fonts.base * 0.9f;
    const float removeW = g_fonts.semibold->CalcTextSizeA(removePx, FLT_MAX, 0, "Remove").x + 32 * k;
    for (int i = 0; i < static_cast<int>(ui.sounds.size()); ++i) {
        sb::SoundInfo& s = ui.sounds[i];
        ImGui::PushID(i);
        const bool asking = askFile == s.file;
        const float binW = asking ? removeW : lvW, tail = binW + gap; // (everything right of the slider moves over for it)
        const float trimSlot = lvW + gap; // the trim button, left of the trash
        const float top = ImGui::GetCursorPosY();
        const ImVec2 row = ImGui::GetCursorScreenPos();
        dl->AddLine(row, ImVec2(row.x + inner, row.y), U32(col::Line), 1.5f * k);
        const float cy = row.y + rowH * 0.5f;
        // preview (for you only)
        ImGui::SetCursorPos(ImVec2(left, top + (rowH - playD) * 0.5f));
        const bool previewing = ui.soundState.previewIndex == i;
        if (ImGui::InvisibleButton("##play", ImVec2(playD, playD)) && !s.failed)
            board->Preview(i);
        {
            const bool hot = ImGui::IsItemHovered();
            const ImVec2 c(row.x + playD * 0.5f, cy);
            dl->AddCircle(c, playD * 0.5f - 1.5f * k, U32(previewing || hot ? col::Good : col::Pale, s.failed ? 0.3f : 1.0f), 32, 2.5f * k);
            if (previewing) {
                dl->AddRectFilled(ImVec2(c.x - 7 * k, c.y - 7 * k), ImVec2(c.x + 7 * k, c.y + 7 * k), U32(col::Good), 2 * k);
                dl->PathArcTo(c, playD * 0.5f + 4 * k, -1.5708f, -1.5708f + 6.2832f * ui.soundState.previewProgress, 32);
                dl->PathStroke(U32(col::Good), ImDrawFlags_None, 3 * k);
            } else {
                dl->AddTriangleFilled(ImVec2(c.x - 5 * k, c.y - 9 * k), ImVec2(c.x + 9 * k, c.y), ImVec2(c.x - 5 * k, c.y + 9 * k), U32(col::Text, s.failed ? 0.3f : 0.9f));
            }
            if (hot)
                ImGui::SetTooltip("Play it for you only (not into the mic)");
        }
        // name and status
        {
            const float nx = row.x + playD + gap;
            const float n1 = g_fonts.base * 1.0f, n2 = g_fonts.base * 0.78f;
            const float h = LineHeightOf(g_fonts.semibold, n1) + LineHeightOf(g_fonts.regular, n2);
            const float ny = cy - h * 0.5f;
            dl->PushClipRect(ImVec2(nx, row.y), ImVec2(nx + nameW, row.y + rowH), true);
            dl->AddText(g_fonts.semibold, n1, ImVec2(nx, ny), U32(col::Text), s.name.c_str());
            dl->PopClipRect();
            char status[96];
            const int secs = static_cast<int>(std::ceil(s.Length()));
            const float heardDb = s.loudnessDb + s.gainDb;
            const char* what = "";
            ImVec4 sc = col::Dim;
            if (s.failed) {
                what = "can't read this file";
                sc = col::Warn;
            } else if (s.measuring) {
                what = "measuring loudness\xE2\x80\xA6";
            } else if (heard.size() > 1 && heardDb > middle + 6) {
                what = "much louder than the rest";
                sc = col::Warn;
            } else if (heard.size() > 1 && heardDb < middle - 8) {
                what = "much quieter than the rest";
                sc = col::Warn;
            } else if (s.level == sb::SoundInfo::Leveled) {
                what = "leveled";
            } else if (s.level == sb::SoundInfo::ByHand) {
                what = "set by hand";
            }
            if (s.failed || s.measuring)
                snprintf(status, sizeof(status), "%s", what);
            else
                snprintf(status, sizeof(status), *what ? "%d:%02d  \xC2\xB7  %s" : "%d:%02d", secs / 60, secs % 60, what);
            const ImVec2 sp(nx, ny + LineHeightOf(g_fonts.semibold, n1));
            dl->AddText(g_fonts.regular, n2, sp, U32(sc), status);
            // then the silence: "trimmed 0.9 s" (green) or "1.4 s of silence"
            char silence[48] = "";
            if (!s.failed && !s.measuring && s.trimming)
                snprintf(silence, sizeof(silence), "finding the silence\xE2\x80\xA6");
            else if (!s.failed && !s.measuring && s.headSec >= 0 && s.headSec + s.tailSec >= sb::SoundInfo::kMinTrim)
                snprintf(silence, sizeof(silence), s.trimmed ? "trimmed %.1f s" : "%.1f s of silence", s.headSec + s.tailSec);
            if (*silence) {
                const char* dot = "  \xC2\xB7  ";
                const float sx = sp.x + g_fonts.regular->CalcTextSizeA(n2, FLT_MAX, 0, status).x;
                dl->AddText(g_fonts.regular, n2, ImVec2(sx, sp.y), U32(col::Dim), dot);
                dl->AddText(g_fonts.regular, n2, ImVec2(sx + g_fonts.regular->CalcTextSizeA(n2, FLT_MAX, 0, dot).x, sp.y),
                    U32(s.trimmed ? col::Good : col::Dim), silence);
            }
        }
        // gain slider, then its dB
        const float sx0 = left + playD + gap + nameW + gap, sx1 = left + inner - tail - trimSlot - lvW - gap - dbW - gap;
        ImGui::SetCursorPos(ImVec2(sx0, top + (rowH - 38 * k) * 0.5f));
        ImGui::SetNextItemWidth(sx1 - sx0);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_SliderGrab, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12 * k, (38 * k - ImGui::GetFontSize()) * 0.5f));
        float g = s.gainDb;
        if (ImGui::SliderFloat("##gain", &g, sb::Board::kMinDb, sb::Board::kMaxDb, "")) {
            g = std::round(g * 2) / 2;
            if (std::fabs(g) < 0.75f)
                g = 0; // easy to land on 0 dB
            s.gainDb = g;
            s.level = sb::SoundInfo::ByHand;
            board->SetGainDb(i, g);
        }
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(5);
        {
            const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            const float knob = 12 * k, y = (a.y + b.y) * 0.5f, x0 = a.x + knob, x1 = b.x - knob, th = 4 * k;
            const float span = sb::Board::kMaxDb - sb::Board::kMinDb;
            const float t = std::clamp((s.gainDb - sb::Board::kMinDb) / span, 0.0f, 1.0f), zx = x0 + (x1 - x0) * (-sb::Board::kMinDb / span);
            const float kx = x0 + (x1 - x0) * t;
            dl->AddRectFilled(ImVec2(x0 - th, y - th), ImVec2(x1 + th, y + th), U32(col::Track), th);
            dl->AddRectFilled(ImVec2(x0 - th, y - th), ImVec2(kx + th, y + th), U32(col::Good), th);
            dl->AddRectFilled(ImVec2(zx - 1.5f * k, y - 10 * k), ImVec2(zx + 1.5f * k, y + 10 * k), U32(col::Dim, 0.8f), 2 * k); // 0 dB
            const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
            dl->AddCircleFilled(ImVec2(kx, y), knob + (hot ? 3.0f : 0.0f) * k, U32(col::Text), 32);
            char db[24];
            if (std::fabs(s.gainDb) < 0.05f)
                snprintf(db, sizeof(db), "0 dB");
            else
                snprintf(db, sizeof(db), "%s%.1f dB", s.gainDb > 0 ? "+" : "\xE2\x88\x92", std::fabs(s.gainDb));
            const float px = g_fonts.base * 0.95f;
            const ImVec2 ts = g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0, db);
            const float dbRight = row.x + inner - tail - trimSlot - lvW - gap;
            dl->AddText(g_fonts.semibold, px, ImVec2(dbRight - ts.x, cy - ts.y * 0.5f), U32(s.gainDb < -0.05f ? col::Warn : col::Good), db);
        }
        // level this one
        ImGui::SetCursorPos(ImVec2(left + inner - tail - trimSlot - lvW, top + (rowH - 42 * k) * 0.5f));
        if (ImGui::InvisibleButton("##level", ImVec2(lvW, 42 * k)) && !s.failed && !s.measuring)
            board->Level(i);
        {
            const bool hot = ImGui::IsItemHovered();
            const bool done = s.level == sb::SoundInfo::Leveled;
            const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            const ImVec4 c = hot ? col::Good : done ? ImVec4(0.43f, 0.42f, 0.55f, 1) : col::Accent2;
            dl->AddRect(a, b, U32(c), (b.y - a.y) * 0.5f, 0, 2.5f * k);
            DrawLevelIcon(dl, ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), 26 * k, U32(c));
            if (hot)
                ImGui::SetTooltip(done ? "Already leveled" : "Level this sound (even out its loudness)");
        }
        // trim: leave out the silence at the start and end (pressed again: put it back)
        ImGui::SetCursorPos(ImVec2(left + inner - tail - lvW, top + (rowH - 42 * k) * 0.5f));
        if (ImGui::InvisibleButton("##trim", ImVec2(lvW, 42 * k)) && !s.failed && !s.trimming && (s.trimmed || s.Trimmable()))
            board->SetTrimmed(i, !s.trimmed);
        {
            const bool hot = ImGui::IsItemHovered();
            const bool none = !s.trimmed && !s.Trimmable(); // measured: nothing worth trimming
            const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            const ImVec4 c = none ? ImVec4(0.29f, 0.27f, 0.38f, 1) : hot || s.trimmed ? col::Good : col::Accent2;
            dl->AddRect(a, b, U32(c), (b.y - a.y) * 0.5f, 0, 2.5f * k);
            DrawScissorsIcon(dl, ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), 24 * k, U32(c));
            if (hot)
                ImGui::SetTooltip(s.trimming ? "Finding the silence\xE2\x80\xA6" : s.trimmed ? "Trimmed: press to play the whole file again"
                    : none ? "No silence to trim" : "Trim the silence at the start and end (the file isn't changed)");
        }
        // remove: first press asks, the second sends the file to the Recycle Bin
        ImGui::SetCursorPos(ImVec2(left + inner - binW, top + (rowH - 42 * k) * 0.5f));
        if (ImGui::InvisibleButton("##remove", ImVec2(binW, 42 * k))) {
            if (asking) {
                board->RemoveFile(board->Folder() / std::filesystem::path(reinterpret_cast<const char8_t*>(s.file.c_str())));
                askFile.clear();
            } else {
                askFile = s.file;
                askAt = ImGui::GetTime();
            }
        }
        {
            const bool hot = ImGui::IsItemHovered();
            const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            if (asking) {
                dl->AddRectFilled(a, b, U32(col::Warn), (b.y - a.y) * 0.5f);
                if (hot)
                    dl->AddRect(ImVec2(a.x - 3 * k, a.y - 3 * k), ImVec2(b.x + 3 * k, b.y + 3 * k), U32(col::Warn), (b.y - a.y) * 0.5f + 3 * k, 0, 2 * k);
                const ImVec2 ts = g_fonts.semibold->CalcTextSizeA(removePx, FLT_MAX, 0, "Remove");
                dl->AddText(g_fonts.semibold, removePx, ImVec2((a.x + b.x - ts.x) * 0.5f, CapsY(g_fonts.semibold, removePx, (a.y + b.y) * 0.5f)), U32(col::Ink), "Remove");
                if (hot)
                    ImGui::SetTooltip("Press again to remove it (it goes to the Recycle Bin)");
            } else {
                const ImVec4 c = hot ? col::Warn : col::Dim;
                dl->AddRect(a, b, U32(c), (b.y - a.y) * 0.5f, 0, 2.5f * k);
                DrawTrashIcon(dl, ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), 22 * k, U32(c));
                if (hot)
                    ImGui::SetTooltip("Remove from the soundboard");
            }
        }
        ImGui::SetCursorPos(ImVec2(left, top + rowH));
        ImGui::Dummy(ImVec2(0, 0));
        ImGui::PopID();
    }
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        dl->AddLine(p, ImVec2(p.x + inner, p.y), U32(col::Line), 1.5f * k);
    }
    ImGui::Dummy(ImVec2(0, 6 * k));
    EndCard();
}

files::Request SoundFilesRequest(Ui& ui)
{
    files::Request r;
    sb::Board* board = ui.board;
    if (!board)
        return r;
    const std::filesystem::path folder = board->Folder();
    auto inBoard = [folder](const std::filesystem::path& p) { return !folder.empty() && p.parent_path() == folder; };
    r.title = "Add a sound";
    r.types = { L".mp3", L".wav", L".m4a", L".aac", L".flac", L".wma" };
    r.places.push_back({ "Your sounds", folder, files::Icon::Grid, std::to_string(ui.sounds.size()) });
    r.action = [board, inBoard](const std::filesystem::path& p) -> std::string {
        if (inBoard(p))
            return "Remove from soundboard";
        return board->HasFile(p) ? "" : "+  Add to soundboard";
    };
    r.confirm = inBoard; // removing: a second press first
    r.pick = [board, inBoard](const std::filesystem::path& p) {
        if (inBoard(p))
            board->RemoveFile(p);
        else
            board->AddFile(p);
    };
    r.tag = [board, inBoard](const std::filesystem::path& p) { return !inBoard(p) && board->HasFile(p) ? std::string("on board") : std::string(); };
    r.preview = [board](const std::filesystem::path& p) { board->PreviewFile(p); };
    r.previewState = [&ui](const std::filesystem::path& p) {
        if (ui.soundState.file != p)
            return -1.0f;
        return ui.soundState.fileLoading ? -2.0f : ui.soundState.fileProgress;
    };
    r.closed = [board, &ui] {
        ui.youtubePreview.clear();
        if (!ui.soundState.file.empty())
            board->PreviewFile(ui.soundState.file); // the same file again = stop
    };
    if (yt::Client* y = ui.youtube) { // YouTube, under ONLINE: search, listen first, save the sound
        files::Source s;
        s.label = "YouTube";
        s.icon = files::Icon::Video;
        s.hint = "Search YouTube";
        s.setupNote = [y]() -> std::string {
            std::string note = "YouTube search uses yt-dlp, a free, open-source tool (about 18 MB, from github.com/yt-dlp). "
                               "It's downloaded once, checked, and keeps itself up to date.";
            if (y->ToolState() == yt::Client::Tool::Failed)
                note += "\n\nThe last try didn't work: " + y->ToolError();
            return note;
        };
        s.setupButton = [y]() -> std::string {
            const yt::Client::Tool t = y->ToolState();
            return t == yt::Client::Tool::Ready ? "" : t == yt::Client::Tool::Failed ? "Try again" : "Download yt-dlp";
        };
        s.setupBusy = [y] { return y->ToolState() == yt::Client::Tool::Getting ? y->ToolProgress() : -1.0f; };
        s.setup = [y] { y->GetTool(); };
        s.search = [y](const std::string& q) { y->Search(q); };
        s.version = [y] { return y->Version(); };
        s.busy = [y] { return y->Searching(); };
        s.results = [y] {
            std::vector<files::Result> out;
            for (const yt::Video& v : y->Results())
                out.push_back({ v.id, v.title, v.channel, v.seconds, v.thumb });
            return out;
        };
        s.note = [y] { return y->SearchError(); };
        s.action = [y](const files::Result& r) -> std::string {
            const yt::SaveState st = y->Saving(r.id);
            if (st.active)
                return "Saving\xE2\x80\xA6"; // (ends in "...": not pressable)
            if (st.done)
                return "";
            return st.failed ? "Try again" : "+  Add to soundboard";
        };
        s.pick = [y, board](const files::Result& r) {
            yt::Video v;
            v.id = r.id;
            v.title = r.title;
            y->Save(v, board->Folder());
        };
        s.status = [y](const files::Result& r) -> std::string {
            const yt::SaveState st = y->Saving(r.id);
            if (st.active)
                return "Saving to your sounds\xE2\x80\xA6 " + std::to_string(static_cast<int>(st.progress * 100)) + "%";
            if (st.done)
                return "\xE2\x9C\x93 On the soundboard";
            return st.failed ? st.error : std::string();
        };
        s.preview = [y, board, &ui](const files::Result& r) {
            const std::string url = y->StreamUrl(r.id);
            if (ui.youtubePreview == r.id) { // still fetching its link: never mind
                ui.youtubePreview.clear();
            } else if (!url.empty() && ui.soundState.file == std::filesystem::path(url)) { // playing: stop
                board->PreviewFile(url);
            } else {
                if (!ui.soundState.file.empty())
                    board->PreviewFile(ui.soundState.file); // (stop what's playing)
                ui.youtubePreview = r.id; // RunOverlay plays it once the link is there
                y->WantStream(r.id);
            }
        };
        s.previewState = [y, &ui](const files::Result& r) {
            if (ui.youtubePreview == r.id)
                return -2.0f;
            const std::string url = y->StreamUrl(r.id);
            if (url.empty() || ui.soundState.file != std::filesystem::path(url))
                return -1.0f;
            return ui.soundState.fileLoading ? -2.0f : ui.soundState.fileProgress;
        };
        r.online.push_back(std::move(s));
    }
    return r;
}

// The Sound tab's Soundboard page (it was the bottom of the Audio page: split off 2026-12-20 so each is short).
void DrawSoundboardPage(Ui& ui, float width)
{
    PageTitleRow("Soundboard", "", width, {}); // (the card says what it is)
    SoundboardCard(ui, width);
}

void DrawSettingsPage(DriverLink& link, Ui& ui, const char* group, float width)
{
    // Title row: page name, how many settings differ from the defaults, and Reset page.
    int changedCount = 0;
    for (const SettingRow& r : link.settings)
        if (r.group == group && std::fabs(r.value - r.defaultValue) > std::max(1e-4f, (r.max - r.min) * 0.004f))
            ++changedCount;
    {
        char sub[48];
        snprintf(sub, sizeof(sub), changedCount ? "%d changed" : "All defaults", changedCount);
        if (PageTitleRow(group, sub, width, { { "Reset page", changedCount > 0 } }) == 0) {
            std::vector<std::pair<std::string, float>> undo;
            for (SettingRow& r : link.settings) {
                if (r.group == group && r.value != r.defaultValue) {
                    undo.emplace_back(r.key, r.value);
                    r.value = r.defaultValue;
                    link.Set(r);
                }
            }
            if (!undo.empty())
                ui.Changed(std::string("Reset the ") + group + " page", std::move(undo));
        }
    }
    if (std::strcmp(group, "Picture") == 0) {
        QuickSetupCard(link, ui, width);
        ImGui::Dummy(ImVec2(0, 4 * S()));
    }
    if (std::strcmp(group, "Audio") == 0) {
        LevelsCard(link, ui, width);
        ImGui::Dummy(ImVec2(0, 4 * S()));
        MicCheckCard(link, ui, width);
    }
    if (std::strcmp(group, "Display") == 0)
        PresetCard(link, ui, width, "looks", "QUICK LOOKS", DisplayPresets(), DrawLookIcon);
    if (std::strcmp(group, "Controllers") == 0)
        PresetCard(link, ui, width, "buzz", "VIBRATION", HapticPresets(), DrawBuzzIcon, [&](float) {
            // Feel it: a pulse like a game's (40% strength, 10 ms) on both hands, through the same strength and
            // shortest-pulse settings the driver gives games' vibrations.
            const SettingRow* strength = FindSetting(link, "hapticStrength");
            const SettingRow* shortest = FindSetting(link, "hapticMinMs");
            const bool streaming = link.StatB("streaming");
            ImGui::BeginDisabled(!streaming);
            if (GhostButton("Feel it")) {
                const float amp = std::clamp(0.4f * (strength ? strength->value : 1.5f), 0.0f, 1.0f);
                const float secs = std::max(0.01f, (shortest ? shortest->value : 15.0f) / 1000.0f);
                char c[64];
                for (int hand = 0; hand < 2; ++hand) {
                    snprintf(c, sizeof(c), "buzz %d %.3f 0 %.2f", hand, secs, amp);
                    link.Command(c);
                }
            }
            ImGui::EndDisabled();
            const ImVec2 bMax = ImGui::GetItemRectMax(), bMin = ImGui::GetItemRectMin();
            const float hint = g_fonts.base * 0.9f;
            ImGui::GetWindowDrawList()->AddText(g_fonts.regular, hint,
                ImVec2(bMax.x + 18 * S(), CenteredY(bMin.y, bMax.y - bMin.y, LineHeightOf(g_fonts.regular, hint))), U32(col::Dim),
                streaming ? "Buzzes both controllers like a game would." : "Connect your headset first.");
        });
    // Settings most people never touch wait under "More settings" at the bottom, so a page opens with only what
    // matters (asked 2026-12-20: "not throwing so much information at the user").
    static const char* const kMore[] = { "foveationDensity", "foveationCenterSize", "steamvrCompositor", "encoderPreset", "showPreviewWindow",
        "followDistanceDeg", "showFovea", "brightness", "contrast", "compositorFilter", "readyForOtherHeadsets", "controllerOffsetX",
        "controllerOffsetY", "controllerOffsetZ", "controllerPitch", "controllerYaw", "controllerRoll", "hapticMinMs", "vrchatOscPort" };
    auto isMore = [](const SettingRow& r) { // (one waiting for a restart stays out, so the restart bar's reason is in sight)
        return !r.pending && std::any_of(std::begin(kMore), std::end(kMore), [&](const char* k) { return r.key == k; });
    };
    int moreCount = 0, moreChanged = 0;
    for (SettingRow& r : link.settings) {
        if (r.group != group)
            continue;
        if (isMore(r)) {
            ++moreCount;
            moreChanged += std::fabs(r.value - r.defaultValue) > std::max(1e-4f, (r.max - r.min) * 0.004f);
            continue;
        }
        DrawSettingCard(link, ui, r, width);
    }
    if (moreCount) {
        bool& open = ui.moreOpen[group];
        ImGui::Dummy(ImVec2(0, 4 * S()));
        char label[64];
        if (moreChanged)
            snprintf(label, sizeof(label), "%s settings (%d, %d changed)", open ? "Fewer" : "More", moreCount, moreChanged);
        else
            snprintf(label, sizeof(label), "%s settings (%d)", open ? "Fewer" : "More", moreCount);
        if (GhostButton(label))
            open = !open;
        ImGui::Dummy(ImVec2(0, 4 * S()));
        if (open)
            for (SettingRow& r : link.settings)
                if (r.group == group && isMore(r))
                    DrawSettingCard(link, ui, r, width);
    }
    ImGui::Dummy(ImVec2(0, 10 * S()));
}

} // namespace panel
