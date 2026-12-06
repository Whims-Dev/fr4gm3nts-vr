// Settings pages (Picture, Display, Audio, Controllers, Face & eyes): setting rows, presets, quick setup.

#include "panel.h"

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
    if (!r.live) {
        ImGui::SameLine(0, 12 * S());
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 1 * S());
        Tag("RESTART STEAMVR", col::Accent2);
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
    if (!r.description.empty()) {
        ImGui::PushTextWrapPos(left + textW);
        Text(g_fonts.regular, g_fonts.base * 0.88f, col::Dim, r.description.c_str());
        ImGui::PopTextWrapPos();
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
    if (enc >= 9.5f)
        lines.emplace_back("Tip: lower Encoder quality, or set a lower Foveation center detail, to give the encoder room.", col::Warn);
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

static void QuickSetupCard(DriverLink& link, Ui& ui, float width)
{
    BeginCard("quick", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    CardLabel("QUICK SETUP");

    // Presets: big tiles, the one in use outlined pale with a periwinkle shadow and an ON tag.
    const float gap = 16 * S(), shadow = 7 * S();
    const float bw = (inner - gap * 2 - shadow) / 3;
    const float tileH = g_fonts.base * 8.4f, rounding = 22 * S();
    for (size_t i = 0; i < Presets().size(); ++i) {
        const Preset& pr = Presets()[i];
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
        DrawPresetIcon(dl, static_cast<int>(i), ImVec2(p.x + padX, p.y + padY), icon);
        const float nameSize = g_fonts.base * 1.45f, blurbSize = g_fonts.base * 0.95f;
        const float nameY = p.y + padY + icon + 14 * S();
        dl->AddText(g_fonts.bold, nameSize, ImVec2(p.x + padX, nameY), U32(col::Text), pr.name);
        char blurb[96];
        if (active && presetMbps > 0)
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
            ApplyValues(link, ui, pr.values, std::string("Applied the ") + pr.name + " preset");
    }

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
    EndCard();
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
    }
    for (SettingRow& r : link.settings) {
        if (r.group == group)
            DrawSettingCard(link, ui, r, width);
    }
    ImGui::Dummy(ImVec2(0, 10 * S()));
}

} // namespace panel
