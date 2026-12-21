// Watch page: the watch's switches and the wrist display's placement.

#include "panel.h"
#include "files.h"
#include "photo.h"

namespace panel {

// Saving wrist.ini: while a slider is held its value changes every frame, so the file is written
// once when it's let go (FlushWristSave, every frame the page draws) instead of 60-90 times a second.
static bool g_wristSavePending = false;
void SaveWristSoon(Ui&)
{
    g_wristSavePending = true;
}
void FlushWristSave(Ui& ui)
{
    if (g_wristSavePending && !ImGui::IsAnyItemActive() && ui.addons) {
        g_wristSavePending = false;
        SaveWrist(ui.addons->Folder(), ui.wrist);
    }
}

// A labeled slider in the settings pages' style: label left, value right, track below.
bool WristSlider(const char* label, float* v, float mn, float mx, float def, const char* fmt, float width)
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
    const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
    const SolidFade fade; // grayed out: faded but solid (see-through, the bar showed through the knob)
    dl->AddRectFilled(ImVec2(x0 - th, cy - th), ImVec2(x1 + th, cy + th), U32(fade(ImVec4(0.16f, 0.18f, 0.23f, 1))), th);
    GradientBar(dl, ImVec2(x0 - th, cy - th), ImVec2(kx + th, cy + th), fade(col::Accent), fade(end));
    const float dx = x0 + (x1 - x0) * (def - mn) / (mx - mn); // tick at the default
    dl->AddRectFilled(ImVec2(dx - 1 * S(), cy + th + 5 * S()), ImVec2(dx + 1 * S(), cy + th + 10 * S()), U32(fade(ImVec4(col::Dim.x, col::Dim.y, col::Dim.z, 0.6f))));
    if (hot)
        dl->AddCircleFilled(ImVec2(kx, cy), knob + 8 * S(), U32(end, 0.25f), 32);
    dl->AddCircleFilled(ImVec2(kx, cy), knob, U32(fade(col::Text)), 32);
    dl->AddCircleFilled(ImVec2(kx, cy), knob - 4.5f * S(), U32(fade(end)), 32);
    ImGui::PopID();
    ImGui::EndGroup();
    return changed;
}

// One on/off row: title and help on the left, the switch on the row's right edge (the same
// edge as the settings pages' switches), centered on the text. A hairline above all but the first.
void ToggleRow(const char* id, const char* title, const char* detail, bool* value, bool enabled, bool first)
{
    const float inner = ImGui::GetContentRegionAvail().x, left = ImGui::GetCursorPosX(), right = left + inner;
    if (!first) {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x, p.y - 8 * S()), ImVec2(p.x + inner, p.y - 8 * S()), U32(col::Line), 1.0f);
        ImGui::Dummy(ImVec2(0, 4 * S()));
    }
    ImGui::BeginDisabled(!enabled);
    const float y = ImGui::GetCursorPosY();
    ImGui::PushTextWrapPos(left + inner - 90 * S());
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 3 * S())); // title and help close together
    Text(g_fonts.semibold, g_fonts.base * 1.05f, enabled ? col::Text : col::Dim, title);
    if (detail && *detail)
        Text(g_fonts.regular, g_fonts.base * 0.88f, col::Dim, detail);
    ImGui::PopStyleVar();
    ImGui::PopTextWrapPos();
    const float after = ImGui::GetCursorPosY();
    const float textH = after - y - 3 * S(); // title + detail, without the gap below
    ImGui::SetCursorPos(ImVec2(right - 54 * S(), CenteredY(y, textH, 28 * S())));
    Switch(id, value);
    ImGui::SetCursorPos(ImVec2(left, std::max(after, ImGui::GetCursorPosY()) + 10 * S()));
    ImGui::Dummy(ImVec2(0, 0)); // (ImGui wants an item after moving the cursor)
    ImGui::EndDisabled();
}

// A row like ToggleRow with a slider on the right instead of a switch.
bool SliderToggleRow(const char* id, const char* title, const char* detail, float* v, float lo, float hi, float def, const char* fmt, bool enabled)
{
    const float inner = ImGui::GetContentRegionAvail().x, left = ImGui::GetCursorPosX(), right = left + inner;
    const float ctrlW = std::min(inner * 0.36f, 300 * S());
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x, p.y - 8 * S()), ImVec2(p.x + inner, p.y - 8 * S()), U32(col::Line), 1.0f);
        ImGui::Dummy(ImVec2(0, 4 * S()));
    }
    ImGui::BeginDisabled(!enabled);
    const float y = ImGui::GetCursorPosY();
    ImGui::PushTextWrapPos(left + inner - ctrlW - 40 * S());
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 3 * S()));
    Text(g_fonts.semibold, g_fonts.base * 1.05f, enabled ? col::Text : col::Dim, title);
    if (detail && *detail)
        Text(g_fonts.regular, g_fonts.base * 0.88f, col::Dim, detail);
    ImGui::PopStyleVar();
    ImGui::PopTextWrapPos();
    const float after = ImGui::GetCursorPosY();
    const float textH = after - y - 3 * S();
    const float sliderH = g_fonts.base * 0.9f * 1.3f + ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y;
    ImGui::SetCursorPos(ImVec2(right - ctrlW - 4 * S(), CenteredY(y, textH, sliderH)));
    ImGui::PushID(id);
    const bool changed = WristSlider("", v, lo, hi, def, fmt, ctrlW);
    ImGui::PopID();
    ImGui::SetCursorPos(ImVec2(left, std::max(after, ImGui::GetCursorPosY()) + 10 * S()));
    ImGui::Dummy(ImVec2(0, 0));
    ImGui::EndDisabled();
    return changed;
}

// The Files card on the photos, as a grid of pictures (newest first). Pressing one opens it on the
// photo card, with the folder's other pictures a press away (copy and delete are there).
files::Request PhotoFilesRequest(Ui& ui)
{
    files::Request r;
    const std::filesystem::path folder = photo::Folder();
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    r.title = "Your photos";
    r.types = { L".png", L".jpg", L".jpeg", L".gif" };
    r.places.push_back({ "Photos", folder, files::Icon::Image, "" });
    r.start = folder;
    r.gallery = true;
    r.action = [](const std::filesystem::path&) -> std::string { return "Open"; };
    r.pick = [&ui](const std::filesystem::path& p) {
        Ui::PhotoView& v = ui.photoView;
        v.list.clear();
        v.index = 0;
        for (const files::Item& it : ui.files.Items())
            if (!it.folder) {
                if (it.path == p)
                    v.index = static_cast<int>(v.list.size());
                v.list.push_back(it.path);
            }
        if (v.list.empty())
            v.list.push_back(p);
        v.deleteArmedUntil = 0;
        v.message.clear();
        v.captioning = v.cropping = false;
        ui.photoViewWanted = true;
    };
    return r;
}

static void WristCard(Ui& ui, float width)
{
    WristSettings& w = ui.wrist;
    const WristSettings before = w;
    BeginCard("wrist", width);
    const float inner = ImGui::GetContentRegionAvail().x, left = ImGui::GetCursorPosX();
    CardLabel("PLACEMENT");
    {
        // Hand: label left, Left / Right on the right edge, both centered on the row.
        const float y = ImGui::GetCursorPosY();
        const float segH = LineHeightOf(g_fonts.semibold, g_fonts.base * 0.9f) + 16 * S();
        ImGui::SetCursorPosY(CenteredY(y, segH, LineHeightOf(g_fonts.semibold, g_fonts.base * 1.05f)));
        Text(g_fonts.semibold, g_fonts.base * 1.05f, col::Text, "Hand");
        ImGui::SetCursorPosY(y + 6 * S()); // Segmented lifts itself by 6
        if (Segmented({ "Left", "Right" }, &w.hand, left + inner) && w.custom)
            MirrorPose(w.pose); // keep your placement, on the other wrist
        ImGui::SetCursorPos(ImVec2(left, y + segH + 18 * S()));
        ImGui::Dummy(ImVec2(0, 0));
    }
    ToggleRow("preview", "Preview", "With the watch off: shows a sample while you line it up.", &w.preview, true, false);
    ImGui::Dummy(ImVec2(0, 6 * S()));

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
        // Only the position resets. (It used to start from a blank WristSettings and copy a few fields back, so it also
        // wiped the favorite buttons, the viewfinder and the windows' settings; 2026-12-20.)
        const WristSettings d0;
        w.along = d0.along, w.up = d0.up, w.side = d0.side, w.tilt = d0.tilt;
        w.custom = false;
        std::memcpy(w.pose, d0.pose, sizeof(w.pose));
    }
    ImGui::EndGroup();
    EndCard();
    const bool placed = before.hand != w.hand || before.size != w.size || before.custom != w.custom ||
                        std::memcmp(before.pose, w.pose, sizeof(w.pose)) != 0;
    if (placed || before.preview != w.preview)
        ++ui.wristVersion;
    if (placed)
        SaveWristSoon(ui);
}

// The sky behind the clock: two little pictures of it, at sunset.
static void SkyRow(WristSettings& w, bool enabled)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float full = ImGui::GetContentRegionAvail().x, s = S();
    const float picW = std::min(300 * s, full * 0.28f), picH = picW * 0.32f, gap = 20 * s, rowH = 14 * s + picH + 12 * s + g_fonts.base * 1.5f + 8 * s;
    const float picsX = p.x + full - 2 * picW - gap;
    dl->AddLine(p, ImVec2(p.x + full, p.y), U32(col::Line), 1.0f);
    ImGui::BeginDisabled(!enabled);
    const float alpha = enabled ? 1.0f : 0.45f;
    dl->AddText(g_fonts.semibold, g_fonts.base, ImVec2(p.x, p.y + 14 * s), U32(col::Text, alpha), "Sky");
    dl->AddText(g_fonts.regular, g_fonts.base * 0.85f, ImVec2(p.x, p.y + 14 * s + g_fonts.base * 1.5f), U32(col::Dim, alpha),
        "What's behind the clock. It follows the real time of day, with sunrise, sunset and night.", nullptr, picsX - p.x - 40 * s);
    for (int i = 0; i < 2; ++i) {
        const bool on = w.hills == (i == 1);
        const ImVec2 a(picsX + i * (picW + gap), p.y + 14 * s), b(a.x + picW, a.y + picH);
        ImGui::SetCursorScreenPos(a);
        if (ImGui::InvisibleButton(i ? "##sky_hills" : "##sky_city", ImVec2(picW, picH + 12 * s + g_fonts.base * 1.4f)))
            w.hills = i == 1;
        const bool hover = ImGui::IsItemHovered();
        if (on)
            dl->AddRectFilled(ImVec2(a.x + 4 * s, a.y + 4 * s), ImVec2(b.x + 4 * s, b.y + 4 * s), U32(col::Accent, alpha), 8 * s);
        const float bandW = picH * 600.0f / 98.0f, middle = (a.x + b.x) * 0.5f; // the middle of the whole picture
        dl->PushClipRect(a, b, true);
        DrawSky(dl, ImVec2(middle - bandW * 0.48f, a.y), ImVec2(middle + bandW * 0.52f, b.y), 0, 18.6f, i == 1, middle);
        dl->PopClipRect();
        if (!enabled)
            dl->AddRectFilled(a, b, U32(col::Bg, 0.55f));
        dl->AddRect(a, b, U32(on ? col::Good : hover ? col::Text : col::Line, alpha), 6 * s, 0, (on ? 3.5f : 2.5f) * s);
        const float ty = b.y + 12 * s + g_fonts.base * 0.6f, r = 9 * s;
        const ImVec2 dot(a.x + r, ty);
        dl->AddCircle(dot, r - 1.5f * s, U32(on ? col::Good : col::Dim, alpha), 24, (on ? 5.0f : 2.0f) * s);
        const float tx = a.x + 2 * r + 10 * s;
        dl->AddText(g_fonts.semibold, g_fonts.base, ImVec2(tx, CapsY(g_fonts.semibold, g_fonts.base, ty)), U32(on ? col::Text : col::Dim, alpha), i ? "Hills" : "City");
        if (!i)
            dl->AddText(g_fonts.regular, g_fonts.base * 0.85f,
                ImVec2(tx + g_fonts.semibold->CalcTextSizeA(g_fonts.base, FLT_MAX, 0, "City").x + 10 * s, CapsY(g_fonts.regular, g_fonts.base * 0.85f, ty)), U32(col::Dim, alpha), "Default");
    }
    ImGui::EndDisabled();
    ImGui::SetCursorScreenPos(p);
    ImGui::Dummy(ImVec2(full, rowH));
}

void DrawWatchPage(Ui& ui, float width)
{
    WristSettings& w = ui.wrist;
    const WristSettings def;
    const bool atDefaults = w.watch == def.watch && w.media == def.media && w.batteries == def.batteries && w.lyrics == def.lyrics && w.hills == def.hills && w.watchSize == def.watchSize && w.lookToShow == def.lookToShow &&
                            w.hand == def.hand && w.size == def.size && w.preview == def.preview && !w.custom && w.along == def.along &&
                            w.up == def.up && w.side == def.side && w.tilt == def.tilt;
    if (PageTitleRow("Watch", "on your wrist", width, { { "Reset page", !atDefaults } }) == 0) {
        // Everything on this page, and nothing else: favorites, viewfinder, windows and cards stay as they are. (It used to
        // reset all of WristSettings but the cards; 2026-12-20.)
        const WristSettings d0;
        w.hand = d0.hand, w.size = d0.size, w.preview = d0.preview;
        w.watch = d0.watch, w.media = d0.media, w.batteries = d0.batteries, w.lyrics = d0.lyrics;
        w.lookToShow = d0.lookToShow, w.hills = d0.hills, w.watchSize = d0.watchSize;
        w.along = d0.along, w.up = d0.up, w.side = d0.side, w.tilt = d0.tilt;
        w.custom = false;
        std::memcpy(w.pose, d0.pose, sizeof(w.pose));
        ++ui.wristVersion;
        if (ui.addons)
            SaveWrist(ui.addons->Folder(), w);
    }
    const WristSettings before = w;
    BeginCard("watch", width);
    CardLabel("SHOW");
    ToggleRow("watch", "Watch", "Time and date on your wrist. Add-ons show under it.", &w.watch, true, true);
    SkyRow(w, w.watch);
    ToggleRow("media", "Media",
        "What's playing on the PC (Spotify, browsers, anything in Windows' media controls), with previous, play/pause and "
        "next, the cover and how far along the song is. Point your other controller at a button and pull the trigger; on the "
        "progress bar, that jumps to that spot.",
        &w.media, w.watch, false);
    ToggleRow("lyrics", "Lyrics",
        "Timed lyrics in the song box, line by line: pull the watch's bottom right corner to its largest size. They come from lrclib.net, an open lyrics site: when this is on, it is sent "
        "each song's title, artist, album and length.",
        &w.lyrics, w.watch && w.media, false);
    ToggleRow("batteries", "Batteries", "Headset, controllers and trackers that report their battery to SteamVR.", &w.batteries, w.watch, false);
    ToggleRow("look", "Only when you look at it",
        "Fades in as you turn your wrist toward you. Always shown while the SteamVR menu is open, so you can move it.", &w.lookToShow, true,
        false);
    EndCard();
    if (before.watch != w.watch || before.media != w.media || before.batteries != w.batteries || before.lyrics != w.lyrics || before.hills != w.hills || before.lookToShow != w.lookToShow) {
        ++ui.wristVersion;
        if (ui.addons)
            SaveWrist(ui.addons->Folder(), w);
    }
    ImGui::Dummy(ImVec2(0, 4 * S()));
    WristCard(ui, width);
    FlushWristSave(ui);
}

} // namespace panel
