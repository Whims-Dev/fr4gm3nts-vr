// Watch page: the watch's switches and the wrist display's placement.

#include "panel.h"
#include "files.h"
#include "photo.h"

namespace panel {

// Saving wrist.ini: while a slider is held its value changes every frame, so the file is written
// once when it's let go (FlushWristSave, every frame the page draws) instead of 60-90 times a second.
static bool g_wristSavePending = false;
static void SaveWristSoon(Ui&)
{
    g_wristSavePending = true;
}
static void FlushWristSave(Ui& ui)
{
    if (g_wristSavePending && !ImGui::IsAnyItemActive() && ui.addons) {
        g_wristSavePending = false;
        SaveWrist(ui.addons->Folder(), ui.wrist);
    }
}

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

// One on/off row: title and help on the left, the switch on the row's right edge (the same
// edge as the settings pages' switches), centered on the text. A hairline above all but the first.
static void ToggleRow(const char* id, const char* title, const char* detail, bool* value, bool enabled, bool first)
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
static bool SliderToggleRow(const char* id, const char* title, const char* detail, float* v, float lo, float hi, float def, const char* fmt, bool enabled)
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

// The frame gesture's settings, and where its photos go (opened in the Files card, in VR).
static void ViewfinderCard(Ui& ui, float width)
{
    WristSettings& w = ui.wrist;
    const WristSettings before = w;
    BeginCard("viewfinder", width);
    CardLabel("VIEWFINDER");
    ToggleRow("photo", "Frame gesture",
        "Hold both hands up like a camera frame: grips squeezed, fingers off the triggers, thumbs off the buttons. An outline "
        "shows the shot; hold still to start recording. Left trigger: stop and save a GIF (10 seconds at most). Right trigger: take "
        "a photo instead. Letting go of the grips drops the recording.",
        &w.photo, true, true);
    SliderToggleRow("hold", "Hold still for", "How long the ring takes to fill before it records. Longer means fewer accidental ones.", &w.photoHold, 0.3f,
        1.5f, 0.6f, "%.1f s", w.photo);
    w.photoHold = std::round(w.photoHold * 10.0f) / 10.0f; // (tenths)
    ToggleRow("photosound", "Shutter sound", "A camera click, and two notes when recording starts. Only in your ears (not sent to the mic).", &w.photoSound, w.photo, false);
    ToggleRow("photoclip", "Copy to clipboard", "Each photo or GIF is ready to paste into Discord or anywhere else.", &w.photoClipboard, w.photo, false);
    ToggleRow("photoshow", "Show the photo", "The photo or GIF pops out in front of you for a few seconds.", &w.photoShow, w.photo, false);
    // Saved to: the folder, and a button that opens it in the Files card
    {
        const float inner = ImGui::GetContentRegionAvail().x, left = ImGui::GetCursorPosX(), right = left + inner;
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x, p.y - 8 * S()), ImVec2(p.x + inner, p.y - 8 * S()), U32(col::Line), 1.0f);
        ImGui::Dummy(ImVec2(0, 4 * S()));
        const float y = ImGui::GetCursorPosY();
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 3 * S()));
        Text(g_fonts.semibold, g_fonts.base * 1.05f, col::Text, "Saved to");
        static const std::string where = [] {
            std::string f = Utf8String(photo::Folder().c_str());
            const size_t cut = f.rfind("\\Pictures\\");
            return cut == std::string::npos ? f : f.substr(cut + 1); // "Pictures\FragmentsVR"
        }();
        Text(g_fonts.regular, g_fonts.base * 0.88f, col::Dim, where.c_str());
        ImGui::PopStyleVar();
        const float after = ImGui::GetCursorPosY();
        ImGui::PushFont(g_fonts.semibold, g_fonts.base);
        const float bw = ImGui::CalcTextSize("Open folder").x + 36 * S() + 34 * S();
        const float bh = LineHeightOf(g_fonts.semibold, g_fonts.base) + 20 * S(); // (GhostButton: the line plus its padding)
        ImGui::PopFont();
        ImGui::SetCursorPos(ImVec2(right - bw - 4 * S(), CenteredY(y, after - y - 3 * S(), bh)));
        if (GhostButton("        Open folder", ImVec2(18, 10)))
            ui.photoFilesWanted = true;
        {
            const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            const ImU32 c = U32(ImGui::IsItemHovered() ? col::Good : col::Text);
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const float u = 24 * S() / 24.0f, cx = a.x + 34 * S(), cy = (a.y + b.y) * 0.5f;
            auto P = [&](float x, float yy) { return ImVec2(cx + (x - 12) * u, cy + (yy - 12) * u); };
            dl->AddRectFilled(P(2.5f, 4.5f), P(11, 9), c, 1.8f * u);
            dl->AddRectFilled(P(2.5f, 7), P(21.5f, 19.5f), c, 2.4f * u);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Opens your photos in the Files card, in front of you");
        }
        ImGui::SetCursorPos(ImVec2(left, std::max(after, ImGui::GetCursorPosY()) + 10 * S()));
        ImGui::Dummy(ImVec2(0, 0));
    }
    EndCard();
    if (before.photo != w.photo || before.photoHold != w.photoHold || before.photoSound != w.photoSound ||
        before.photoClipboard != w.photoClipboard || before.photoShow != w.photoShow)
        SaveWristSoon(ui);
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
        WristSettings fresh; // only the position resets
        fresh.hand = w.hand;
        fresh.size = w.size;
        fresh.preview = w.preview;
        fresh.watch = w.watch;
        fresh.media = w.media;
        fresh.batteries = w.batteries;
        fresh.lyrics = w.lyrics;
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
    if (placed)
        SaveWristSoon(ui);
}

void DrawWatchPage(Ui& ui, float width)
{
    WristSettings& w = ui.wrist;
    const WristSettings def;
    const bool atDefaults = w.watch == def.watch && w.media == def.media && w.batteries == def.batteries && w.lyrics == def.lyrics && w.lookToShow == def.lookToShow &&
                            w.hand == def.hand && w.size == def.size && w.preview == def.preview && !w.custom && w.along == def.along &&
                            w.up == def.up && w.side == def.side && w.tilt == def.tilt;
    if (PageTitleRow("Watch", "on your wrist", width, { { "Reset page", !atDefaults } }) == 0) {
        WristSettings fresh; // everything on this page; open / floating cards stay as they are
        std::copy(std::begin(w.cards), std::end(w.cards), std::begin(fresh.cards));
        w = fresh;
        ++ui.wristVersion;
        if (ui.addons)
            SaveWrist(ui.addons->Folder(), w);
    }
    const WristSettings before = w;
    BeginCard("watch", width);
    CardLabel("SHOW");
    ToggleRow("watch", "Watch", "Time and date on your wrist. Add-ons show under it.", &w.watch, true, true);
    ToggleRow("media", "Media",
        "What's playing on the PC (Spotify, browsers, anything in Windows' media controls), with previous, play/pause and "
        "next, the cover and how far along the song is. Point your other controller at a button and pull the trigger; on the "
        "progress bar, that jumps to that spot.",
        &w.media, w.watch, false);
    ToggleRow("lyrics", "Lyrics",
        "Timed lyrics under the song, line by line. They come from lrclib.net, an open lyrics site: when this is on, it is sent "
        "each song's title, artist, album and length.",
        &w.lyrics, w.watch && w.media, false);
    ToggleRow("batteries", "Batteries", "Headset, controllers and trackers that report their battery to SteamVR.", &w.batteries, w.watch, false);
    ToggleRow("look", "Only when you look at it",
        "Fades in as you turn your wrist toward you. Always shown while the SteamVR menu is open, so you can move it.", &w.lookToShow, true,
        false);
    EndCard();
    if (before.watch != w.watch || before.media != w.media || before.batteries != w.batteries || before.lyrics != w.lyrics || before.lookToShow != w.lookToShow) {
        ++ui.wristVersion;
        if (ui.addons)
            SaveWrist(ui.addons->Folder(), w);
    }
    ImGui::Dummy(ImVec2(0, 4 * S()));
    ViewfinderCard(ui, width);
    ImGui::Dummy(ImVec2(0, 4 * S()));
    WristCard(ui, width);
    FlushWristSave(ui);
}

} // namespace panel
