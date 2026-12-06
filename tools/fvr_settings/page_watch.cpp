// Watch page: the watch's switches and the wrist display's placement.

#include "panel.h"

namespace panel {

// A labeled slider in the settings pages' style: label left, value right, track below.
static bool WristSlider(const char* label, float* v, float mn, float mx, float def, const char* fmt, float width)
{
    ImGui::BeginGroup();
    ImGui::PushID(label);
    // Label and value drawn directly: as ImGui text they'd shift with the line's baseline
    // when two sliders sit side by side.
    char value[32];
    snprintf(value, sizeof(value), fmt, *v);
    const float px = g_fonts.base * 0.9f;
    const ImVec2 top = ImGui::GetCursorScreenPos();
    const float vw = g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, value).x;
    ImGui::GetWindowDrawList()->AddText(g_fonts.semibold, px, top, U32(col::Text), label);
    ImGui::GetWindowDrawList()->AddText(g_fonts.semibold, px, ImVec2(top.x + width - vw, top.y), U32(col::Accent), value);
    ImGui::Dummy(ImVec2(width, px * 1.3f));
    ImGui::SetNextItemWidth(width);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_SliderGrab, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, ImVec4(0, 0, 0, 0));
    const bool changed = ImGui::SliderFloat("##v", v, mn, mx, "");
    ImGui::PopStyleColor(5);
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    const float knob = 11 * S(), cy = (a.y + b.y) * 0.5f, x0 = a.x + knob, x1 = b.x - knob, th = 3 * S();
    const float t = std::clamp((*v - mn) / (mx - mn), 0.0f, 1.0f), kx = x0 + (x1 - x0) * t;
    const ImVec4 end = Mix(col::Accent, col::Accent2, t);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(x0 - th, cy - th), ImVec2(x1 + th, cy + th), U32(ImVec4(0.16f, 0.18f, 0.23f, 1)), th);
    GradientBar(dl, ImVec2(x0 - th, cy - th), ImVec2(kx + th, cy + th), col::Accent, end);
    const float dx = x0 + (x1 - x0) * (def - mn) / (mx - mn); // tick at the default
    dl->AddRectFilled(ImVec2(dx - 1 * S(), cy + th + 5 * S()), ImVec2(dx + 1 * S(), cy + th + 10 * S()), U32(col::Dim, 0.6f));
    if (ImGui::IsItemHovered() || ImGui::IsItemActive())
        dl->AddCircleFilled(ImVec2(kx, cy), knob + 8 * S(), U32(end, 0.25f), 32);
    dl->AddCircleFilled(ImVec2(kx, cy), knob, U32(col::Text), 32);
    dl->AddCircleFilled(ImVec2(kx, cy), knob - 4.5f * S(), U32(end), 32);
    ImGui::PopID();
    ImGui::EndGroup();
    return changed;
}

static void WristCard(Ui& ui, float width)
{
    WristSettings& w = ui.wrist;
    const WristSettings before = w;
    BeginCard("wrist", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    CardLabel("PLACEMENT");
    Text(g_fonts.semibold, g_fonts.base, col::Text, "Hand");
    if (Segmented({ "Left", "Right" }, &w.hand, inner) && w.custom)
        MirrorPose(w.pose); // keep your placement, on the other wrist
    ImGui::Dummy(ImVec2(0, 8 * S()));
    // One row as tall as the switch; the labels sit in its middle.
    const float previewTop = ImGui::GetCursorPosY(), previewH = 28 * S();
    ImGui::SetCursorPosY(CenteredY(previewTop, previewH, LineHeightOf(g_fonts.semibold, g_fonts.base)));
    Text(g_fonts.semibold, g_fonts.base, col::Text, "Preview");
    ImGui::SameLine(0, 10 * S());
    ImGui::SetCursorPosY(CenteredY(previewTop, previewH, LineHeightOf(g_fonts.regular, g_fonts.base * 0.85f)));
    Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim, "With the watch off: shows a sample while you line it up.");
    ImGui::SameLine(inner - 50 * S());
    ImGui::SetCursorPosY(previewTop);
    Switch("preview", &w.preview);
    ImGui::Dummy(ImVec2(0, 10 * S()));

    const float gap = 40 * S(), colW = (inner - gap) * 0.5f;
    const WristSettings def;
    WristSlider("Size", &w.size, 5, 25, def.size, "%.0f cm", colW);
    ImGui::SameLine(0, gap);
    ImGui::BeginGroup();
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + colW);
    Text(g_fonts.semibold, g_fonts.base * 0.9f, col::Text, "Move it by hand");
    Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim,
        "With the SteamVR menu open, reach over with your other hand, hold grip on the watch and move or turn it. Let go to keep it there.");
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, 4 * S()));
    if (GhostButton("Reset position")) {
        WristSettings fresh; // only the position resets
        fresh.hand = w.hand;
        fresh.size = w.size;
        fresh.preview = w.preview;
        fresh.watch = w.watch;
        fresh.media = w.media;
        fresh.batteries = w.batteries;
        fresh.lookToShow = w.lookToShow;
        std::copy(std::begin(w.cards), std::end(w.cards), std::begin(fresh.cards));
        w = fresh;
    }
    ImGui::EndGroup();
    EndCard();
    const bool placed = before.hand != w.hand || before.size != w.size || before.custom != w.custom ||
                        std::memcmp(before.pose, w.pose, sizeof(w.pose)) != 0;
    if (placed || before.preview != w.preview)
        ++ui.wristVersion;
    if (placed && ui.addons)
        SaveWrist(ui.addons->Folder(), w);
}

void DrawWatchPage(Ui& ui, float width)
{
    WristSettings& w = ui.wrist;
    const WristSettings before = w;
    BeginCard("watch", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    CardLabel("WATCH");
    auto row = [&](const char* id, const char* title, const char* detail, bool* value, bool enabled) {
        ImGui::BeginDisabled(!enabled);
        const float y = ImGui::GetCursorPosY();
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner - 80 * S());
        Text(g_fonts.semibold, g_fonts.base, enabled ? col::Text : col::Dim, title);
        Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim, detail);
        ImGui::PopTextWrapPos();
        const float after = ImGui::GetCursorPosY();
        const float textH = after - y - ImGui::GetStyle().ItemSpacing.y; // title + detail, without the gap below
        ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + inner - 50 * S(), CenteredY(y, textH, 28 * S())));
        Switch(id, value);
        ImGui::SetCursorPosY(std::max(after, ImGui::GetCursorPosY()) + 10 * S());
        ImGui::Dummy(ImVec2(0, 0)); // (ImGui wants an item after moving the cursor)
        ImGui::EndDisabled();
    };
    row("watch", "Watch", "Time and date on your wrist. Add-ons show under it.", &w.watch, true);
    row("media", "Media",
        "What's playing on the PC (Spotify, browsers, anything in Windows' media controls), with previous, play/pause and "
        "next. Point your other controller at a button and pull the trigger.",
        &w.media, w.watch);
    row("batteries", "Batteries", "Headset, controllers and trackers that report their battery to SteamVR.", &w.batteries, w.watch);
    row("look", "Only when you look at it",
        "Fades in as you turn your wrist toward you. Always shown while the SteamVR menu is open, so you can move it.", &w.lookToShow,
        true);
    EndCard();
    if (before.watch != w.watch || before.media != w.media || before.batteries != w.batteries || before.lookToShow != w.lookToShow) {
        ++ui.wristVersion;
        if (ui.addons)
            SaveWrist(ui.addons->Folder(), w);
    }
    ImGui::Dummy(ImVec2(0, 4 * S()));
    WristCard(ui, width);
}

} // namespace panel
