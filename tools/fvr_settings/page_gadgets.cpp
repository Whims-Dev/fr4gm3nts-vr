// Gadgets page: extra tools you use with your hands, one section at a time (pills under the title):
// the Viewfinder (frame gesture: photos and GIFs, photo.cpp) and the Voice changer (voices made of
// layers and effects, run by the driver on the mic: protocol/voice_fx.h).

#include "panel.h"
#include "files.h"
#include "photo.h"
#include "voice_file.h"

#include <mmsystem.h>

#include <fstream>

namespace panel {

namespace {

// A row like ToggleRow with a choice of options (Segmented) on the right. `index` is the option picked.
void SegmentRow(const char* title, const char* detail, const std::vector<std::string>& options, int* index, bool enabled)
{
    const float inner = ImGui::GetContentRegionAvail().x, left = ImGui::GetCursorPosX(), right = left + inner;
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x, p.y - 8 * S()), ImVec2(p.x + inner, p.y - 8 * S()), U32(col::Line), 1.0f);
        ImGui::Dummy(ImVec2(0, 4 * S()));
    }
    ImGui::BeginDisabled(!enabled);
    const float y = ImGui::GetCursorPosY();
    ImGui::PushTextWrapPos(left + inner - 380 * S());
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 3 * S()));
    Text(g_fonts.semibold, g_fonts.base * 1.05f, enabled ? col::Text : col::Dim, title);
    Text(g_fonts.regular, g_fonts.base * 0.88f, col::Dim, detail);
    ImGui::PopStyleVar();
    ImGui::PopTextWrapPos();
    const float after = ImGui::GetCursorPosY();
    const float segH = LineHeightOf(g_fonts.semibold, g_fonts.base * 0.9f) + 16 * S();
    ImGui::SetCursorPos(ImVec2(left, CenteredY(y, after - y - 3 * S(), segH) + 6 * S()));
    ImGui::Dummy(ImVec2(0, 0));
    float v = static_cast<float>(*index);
    ImGui::PushID(title);
    if (Segmented(options, &v, right))
        *index = static_cast<int>(v + 0.5f);
    ImGui::PopID();
    ImGui::SetCursorPos(ImVec2(left, std::max(after, ImGui::GetCursorPosY()) + 10 * S()));
    ImGui::Dummy(ImVec2(0, 0));
    ImGui::EndDisabled();
}

// The section pills under the title: an icon (0 camera, 1 microphone), the name, and a lime dot when
// that gadget is on. Returns true when pressed.
bool SectionPill(const char* label, int icon, bool selected, bool lit)
{
    const float h = 52 * S(), iconS = 26 * S(), padL = 18 * S(), padR = 24 * S();
    const float fs = g_fonts.base * 1.0f;
    const ImVec2 ts = g_fonts.semibold->CalcTextSizeA(fs, FLT_MAX, 0, label);
    const float w = padL + iconS + 12 * S() + ts.x + (lit ? 20 * S() : 0) + padR;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushID(label);
    const bool pressed = ImGui::InvisibleButton("pill", ImVec2(w, h));
    const bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (selected)
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), U32(col::Pale), h * 0.5f);
    else
        dl->AddRect(p, ImVec2(p.x + w, p.y + h), U32(hovered ? col::Dim : col::Line), h * 0.5f, 0, 2 * S());
    const ImU32 ink = selected ? U32(col::Ink) : U32(hovered ? col::Text : col::Dim);
    const ImVec2 c(p.x + padL + iconS * 0.5f, p.y + h * 0.5f);
    const float u = iconS / 24.0f, th = 2.2f * u;
    auto P = [&](float x, float y) { return ImVec2(c.x + (x - 12) * u, c.y + (y - 12) * u); };
    if (icon == 0) { // camera
        const ImU32 paper = selected ? U32(col::Pale) : U32(col::Bg);
        dl->AddRectFilled(P(8, 4), P(16, 8), ink, 1.5f * u);
        dl->AddRectFilled(P(2.5f, 6.5f), P(21.5f, 20), ink, 3 * u);
        dl->AddCircleFilled(P(12, 13.2f), 4.6f * u, paper, 24);
        dl->AddCircleFilled(P(12, 13.2f), 2.4f * u, ink, 24);
    } else { // microphone
        dl->AddRectFilled(P(8.5f, 2.5f), P(15.5f, 14.5f), ink, 3.5f * u);
        dl->PathArcTo(P(12, 11), 7 * u, 0, 3.14159f, 16);
        dl->PathStroke(ink, ImDrawFlags_None, th);
        dl->AddLine(P(12, 18), P(12, 21.5f), ink, th);
    }
    dl->AddText(g_fonts.semibold, fs, ImVec2(p.x + padL + iconS + 12 * S(), CapsY(g_fonts.semibold, fs, p.y + h * 0.5f)), ink, label);
    if (lit)
        dl->AddCircleFilled(ImVec2(p.x + w - padR - 5 * S(), p.y + h * 0.5f), 5 * S(), U32(selected ? ImVec4(0.42f, 0.62f, 0.0f, 1) : col::Good), 12);
    return pressed;
}

// ---------------------------------------------------------------- the voice changer's controls

// A slider track without a label (the settings pages' look): `fillFrom` is where the colored part starts
// (0 for most, the middle for pitch), `snap` rounds while dragging (0: none). Returns true while it changes.
bool TrackSlider(const char* id, float* v, float mn, float mx, float fillFrom, float def, float width, float snap, float alpha = 1.0f)
{
    const float h = 34 * S(), knob = 11 * S(), th = 3 * S();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushID(id);
    ImGui::InvisibleButton("track", ImVec2(width, h));
    const bool active = ImGui::IsItemActive(), hovered = ImGui::IsItemHovered();
    ImGui::PopID();
    const float x0 = p.x + knob, x1 = p.x + width - knob, cy = p.y + h * 0.5f;
    bool changed = false;
    if (active) {
        const float t = std::clamp((ImGui::GetIO().MousePos.x - x0) / (x1 - x0), 0.0f, 1.0f);
        float nv = mn + t * (mx - mn);
        if (snap > 0)
            nv = std::round(nv / snap) * snap;
        nv = std::clamp(nv, mn, mx);
        if (nv != *v) {
            *v = nv;
            changed = true;
        }
    }
    auto X = [&](float val) { return x0 + (x1 - x0) * std::clamp((val - mn) / (mx - mn), 0.0f, 1.0f); };
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float kx = X(*v), fx = X(fillFrom);
    const float t = std::clamp((*v - mn) / (mx - mn), 0.0f, 1.0f);
    const ImVec4 end = Mix(col::Accent, col::Accent2, t);
    const SolidFade fade(alpha); // dimmed: faded but solid, so the bar doesn't show through the knob
    auto dim = [](const ImVec4& c, float a) { return ImVec4(c.x, c.y, c.z, a); };
    dl->AddRectFilled(ImVec2(x0 - th, cy - th), ImVec2(x1 + th, cy + th), U32(fade(ImVec4(0.16f, 0.18f, 0.23f, 1))), th);
    if (std::fabs(kx - fx) > 0.5f)
        GradientBar(dl, ImVec2(std::min(kx, fx) - th, cy - th), ImVec2(std::max(kx, fx) + th, cy + th), fade(col::Accent), fade(end));
    if (fillFrom > mn) // the middle mark (pitch: no change)
        dl->AddRectFilled(ImVec2(fx - 1 * S(), cy - 9 * S()), ImVec2(fx + 1 * S(), cy + 9 * S()), U32(fade(dim(col::Dim, 0.7f))));
    else { // tick at the default
        const float dx = X(def);
        dl->AddRectFilled(ImVec2(dx - 1 * S(), cy + th + 5 * S()), ImVec2(dx + 1 * S(), cy + th + 10 * S()), U32(fade(dim(col::Dim, 0.6f))));
    }
    if (hovered || active)
        dl->AddCircleFilled(ImVec2(kx, cy), knob + 8 * S(), U32(end, 0.25f * fade.amount), 32);
    dl->AddCircleFilled(ImVec2(kx, cy), knob, U32(fade(col::Text)), 32);
    dl->AddCircleFilled(ImVec2(kx, cy), knob - 4.5f * S(), U32(fade(end)), 32);
    return changed;
}

// Label and value above a TrackSlider.
bool LabeledSlider(const char* label, const char* value, float* v, float mn, float mx, float fillFrom, float def, float width, float snap, bool on)
{
    const float alpha = on ? 1.0f : 0.4f;
    const float px = g_fonts.base * 0.9f;
    const ImVec2 top = ImGui::GetCursorScreenPos();
    const float vw = g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, value).x;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddText(g_fonts.semibold, px, top, U32(col::Text, alpha), label);
    dl->AddText(g_fonts.semibold, px, ImVec2(top.x + width - vw, top.y), U32(col::Accent, alpha), value);
    ImGui::Dummy(ImVec2(width, px * 1.25f));
    ImGui::SetCursorScreenPos(ImVec2(top.x, top.y + px * 1.25f + ImGui::GetStyle().ItemSpacing.y)); // (not back at the card's left edge)
    return TrackSlider(label, v, mn, mx, fillFrom, def, width, snap, alpha);
}

// A small round button with a symbol drawn in it ('-', '+', 'x').
bool RoundButton(const char* id, char symbol, float size, bool enabled = true)
{
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::BeginDisabled(!enabled);
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(size, size));
    const bool hovered = ImGui::IsItemHovered();
    ImGui::EndDisabled();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 c(p.x + size * 0.5f, p.y + size * 0.5f);
    const float a = enabled ? 1.0f : 0.35f, r = size * 0.5f - 1 * S(), arm = size * 0.2f, th = 2.2f * S();
    dl->AddCircle(c, r, U32(hovered ? col::Text : col::Track, a), 24, 2 * S());
    const ImU32 ink = U32(hovered ? col::Text : col::Dim, a);
    if (symbol == 'x') {
        dl->AddLine(ImVec2(c.x - arm * 0.8f, c.y - arm * 0.8f), ImVec2(c.x + arm * 0.8f, c.y + arm * 0.8f), ink, th);
        dl->AddLine(ImVec2(c.x - arm * 0.8f, c.y + arm * 0.8f), ImVec2(c.x + arm * 0.8f, c.y - arm * 0.8f), ink, th);
    } else {
        dl->AddLine(ImVec2(c.x - arm, c.y), ImVec2(c.x + arm, c.y), ink, th);
        if (symbol == '+')
            dl->AddLine(ImVec2(c.x, c.y - arm), ImVec2(c.x, c.y + arm), ink, th);
    }
    return pressed && enabled;
}

std::string Fmt(const char* f, float v)
{
    char b[48];
    snprintf(b, sizeof(b), f, v);
    return b;
}
std::string Semitones(float st)
{
    if (std::fabs(st) < 0.05f)
        return "0 st";
    return Fmt(std::fabs(st - std::round(st)) < 0.05f ? "%+.0f st" : "%+.1f st", st);
}

// ---------------------------------------------------------------- voices.ini

std::filesystem::path VoicesFile(Ui& ui)
{
    return ui.addons ? ui.addons->Folder() / "voices.ini" : std::filesystem::path();
}

void LoadVoices(Ui& ui)
{
    Ui::VoiceLib& lib = ui.voiceFx;
    lib.loaded = true;
    lib.voices.clear();
    for (const auto& [name, params] : voicefx::Builtins())
        lib.voices.push_back({ name, params, true });
    std::string selected = "EXE";
    const std::filesystem::path file = VoicesFile(ui);
    voicefile::File f;
    voicefile::Read(file, &f);
    lib.fileStamp = voicefile::Stamp(file);
    if (const std::string v = f.Get("on"); !v.empty())
        lib.on = v == "1";
    if (const std::string v = f.Get("selected"); !v.empty())
        selected = v;
    if (const std::string v = f.Get("hear_volume"); !v.empty())
        lib.hearVolume = std::clamp(std::strtof(v.c_str(), nullptr), 0.05f, 1.0f);
    for (const auto& [name, text] : f.voices)
        lib.voices.push_back({ name, voicefx::Params::FromText(text), false });
    if (const char* shot = std::getenv("FVR_SHOT_VOICE")) // (screenshots: this voice selected)
        selected = shot;
    lib.selected = 0;
    for (size_t i = 0; i < lib.voices.size(); ++i)
        if (lib.voices[i].name == selected)
            lib.selected = static_cast<int>(i);
}

void SaveVoices(Ui& ui)
{
    const std::filesystem::path file = VoicesFile(ui);
    if (file.empty())
        return;
    Ui::VoiceLib& lib = ui.voiceFx;
    voicefile::File f;
    f.other = { "# FragmentsVR voice changer (Gadgets page; Voice Lab shares it). The built-in voices aren't saved here.",
        std::string("on=") + (lib.on ? "1" : "0"), "selected=" + lib.voices[lib.selected].name, "hear_volume=" + std::to_string(lib.hearVolume) };
    for (const Ui::VoiceEntry& e : lib.voices)
        if (!e.builtin)
            f.voices.emplace_back(e.name, e.p.ToText());
    voicefile::Write(file, f);
    lib.fileStamp = voicefile::Stamp(file);
}

// Voice Lab (or anything else) saved the voices file: take its voices, keep ours otherwise (on, Hear yourself) and the
// selected voice by name. Only between edits (nothing held, nothing unsaved), so it never undoes what you're doing.
void ReloadVoicesIfChanged(Ui& ui)
{
    Ui::VoiceLib& lib = ui.voiceFx;
    const double now = GetTickCount64() / 1000.0; // (also called while the panel isn't drawn: ImGui's clock stands still then)
    if (now - lib.fileCheckedAt < 1.0 || lib.dirty || ImGui::IsAnyItemActive())
        return;
    lib.fileCheckedAt = now;
    const std::filesystem::path file = VoicesFile(ui);
    const int64_t stamp = voicefile::Stamp(file);
    if (stamp == lib.fileStamp || stamp == 0)
        return;
    voicefile::File f;
    if (!voicefile::Read(file, &f))
        return;
    lib.fileStamp = stamp;
    const std::string selected = lib.voices[lib.selected].name;
    std::vector<Ui::VoiceEntry> voices;
    for (const Ui::VoiceEntry& e : lib.voices)
        if (e.builtin)
            voices.push_back(e);
    for (const auto& [name, text] : f.voices)
        voices.push_back({ name, voicefx::Params::FromText(text), false });
    lib.voices = std::move(voices);
    lib.selected = 0;
    for (size_t i = 0; i < lib.voices.size(); ++i)
        if (lib.voices[i].name == selected)
            lib.selected = static_cast<int>(i);
    Log("voice changer: voices file changed outside the panel (Voice Lab?): %zu of your own now", f.voices.size());
}

std::string FreeName(const Ui::VoiceLib& lib, const std::string& base, bool numbered)
{
    auto taken = [&](const std::string& n) {
        for (const Ui::VoiceEntry& e : lib.voices)
            if (e.name == n)
                return true;
        return false;
    };
    if (!numbered && !taken(base))
        return base;
    for (int i = numbered ? 1 : 2;; ++i) {
        const std::string n = base + " " + std::to_string(i);
        if (!taken(n))
            return n;
    }
}

// The voice's square: letters on a dark tile (EXE glitched in coral, Studio periwinkle, yours acid).
void VoiceIcon(ImDrawList* dl, ImVec2 p, float s, const Ui::VoiceEntry* e)
{
    if (!e) { // "New voice"
        dl->AddRect(p, ImVec2(p.x + s, p.y + s), U32(col::Track), 14 * S(), 0, 2 * S());
        const ImVec2 c(p.x + s * 0.5f, p.y + s * 0.5f);
        dl->AddLine(ImVec2(c.x - 9 * S(), c.y), ImVec2(c.x + 9 * S(), c.y), U32(col::Dim), 2.5f * S());
        dl->AddLine(ImVec2(c.x, c.y - 9 * S()), ImVec2(c.x, c.y + 9 * S()), U32(col::Dim), 2.5f * S());
        return;
    }
    std::string letters;
    ImVec4 ink = col::Good, bg(0.08f, 0.11f, 0.02f, 1);
    if (e->builtin && e->name == "EXE") {
        letters = "EXE", ink = col::Warn, bg = ImVec4(0.10f, 0.04f, 0.07f, 1);
    } else if (e->builtin && e->name == "Insane Salesman") {
        letters = "$$", ink = ImVec4(1.0f, 0.86f, 0.25f, 1), bg = ImVec4(0.12f, 0.10f, 0.02f, 1);
    } else if (e->builtin) {
        letters = e->name.substr(0, 2), ink = col::Accent2, bg = ImVec4(0.07f, 0.08f, 0.17f, 1);
        letters[1] = static_cast<char>(std::toupper(static_cast<unsigned char>(letters[1])));
    } else {
        for (char ch : e->name)
            if (std::isalnum(static_cast<unsigned char>(ch)) && letters.size() < 2)
                letters += static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    }
    dl->AddRectFilled(p, ImVec2(p.x + s, p.y + s), U32(bg), 14 * S());
    const float fs = g_fonts.base * (letters.size() > 2 ? 1.0f : 1.15f);
    const ImVec2 ts = g_fonts.bold->CalcTextSizeA(fs, FLT_MAX, 0, letters.c_str());
    const ImVec2 at(p.x + (s - ts.x) * 0.5f, p.y + (s - ts.y) * 0.5f);
    if (e->builtin && e->name == "EXE") { // the glitch offset
        dl->AddText(g_fonts.bold, fs, ImVec2(at.x - 2 * S(), at.y), U32(col::Accent2), letters.c_str());
        dl->AddText(g_fonts.bold, fs, ImVec2(at.x + 2 * S(), at.y), U32(col::Accent), letters.c_str());
    }
    dl->AddText(g_fonts.bold, fs, at, U32(ink), letters.c_str());
}

std::string VoiceSub(const Ui::VoiceEntry& e)
{
    int layers = 0;
    for (const voicefx::Layer& l : e.p.layers)
        layers += l.on ? 1 : 0;
    std::string s = e.builtin ? "Built in" : "Yours";
    s += " \xC2\xB7 " + std::to_string(layers) + (layers == 1 ? " layer" : " layers");
    int effects = 0;
    const char* only = "";
    for (const voicefx::EffectInfo& fx : voicefx::Effects())
        if (e.p.*fx.on)
            ++effects, only = fx.shortName;
    if (effects == 1)
        s += std::string(", ") + only;
    else if (effects > 1)
        s += ", " + std::to_string(effects) + " effects";
    return s;
}

void SectionCardTop(const char* label, const char* hint)
{
    const float y = ImGui::GetCursorPosY();
    const ImVec2 sp = ImGui::GetCursorScreenPos();
    Text(g_fonts.semibold, g_fonts.base * 0.72f, col::Accent, label);
    if (hint && *hint) {
        const float lw = g_fonts.semibold->CalcTextSizeA(g_fonts.base * 0.72f, FLT_MAX, 0, label).x;
        ImGui::GetWindowDrawList()->AddText(g_fonts.regular, g_fonts.base * 0.8f, ImVec2(sp.x + lw + 14 * S(), sp.y - 1 * S()), U32(col::Dim), hint);
    }
    ImGui::SetCursorPosY(y + 31 * S());
}

// ---------------------------------------------------------------- sections

// The frame gesture's settings, its GIFs, and where its photos go (opened in the Files card, in VR).
void ViewfinderCard(Ui& ui, float width)
{
    WristSettings& w = ui.wrist;
    const WristSettings before = w;
    BeginCard("viewfinder", width);
    CardLabel("VIEWFINDER");
    ToggleRow("photo", "Frame gesture",
        "Hold both hands up like a camera frame: grips squeezed, fingers off the triggers, thumbs off the buttons. An outline "
        "shows the shot; hold still to start recording. Left trigger: stop and save a GIF. Right trigger: take "
        "a photo instead. Letting go of the grips drops the recording.",
        &w.photo, true, true);
    SliderToggleRow("hold", "Hold still for", "How long the ring takes to fill before it records. Longer means fewer accidental ones.", &w.photoHold, 0.3f,
        1.5f, 0.6f, "%.1f s", w.photo);
    w.photoHold = std::round(w.photoHold * 10.0f) / 10.0f; // (tenths)
    ToggleRow("photosound", "Shutter sound", "A camera click, and two notes when recording starts. Only in your ears (not sent to the mic).", &w.photoSound, w.photo, false);
    ToggleRow("photoclip", "Copy to clipboard", "Each photo or GIF is ready to paste into Discord or anywhere else.", &w.photoClipboard, w.photo, false);
    ToggleRow("photoshow", "Show the photo", "The photo or GIF pops out in front of you for a few seconds.", &w.photoShow, w.photo, false);
    {
        // GIFS: what used to be fixed in photo.cpp / gifrec.cpp
        const float inner = ImGui::GetContentRegionAvail().x;
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x, p.y - 8 * S()), ImVec2(p.x + inner, p.y - 8 * S()), U32(col::Line), 1.0f);
        ImGui::Dummy(ImVec2(0, 14 * S()));
        CardLabel("GIFS");
    }
    ToggleRow("gifs", "Record GIFs", "Holding still starts a GIF; the left trigger saves it. Off: holding still takes a photo.", &w.gifs, w.photo, true);
    SliderToggleRow("gifsec", "Longest GIF", "Recording stops by itself here. Big, smooth GIFs stop a little sooner (they take a lot of memory).",
        &w.gifSeconds, 3.0f, 20.0f, 10.0f, "%.0f s", w.photo && w.gifs);
    w.gifSeconds = std::round(w.gifSeconds);
    SegmentRow("Smoothness", "Pictures per second. Smoother looks better in motion but makes the file bigger.", { "10 / s", "17 / s", "25 / s" },
        &w.gifFps, w.photo && w.gifs);
    SegmentRow("Size", "The GIF's longer side. Bigger is sharper but heavier.", { "480 px", "720 px", "960 px" }, &w.gifSize, w.photo && w.gifs);
    ToggleRow("gifsmall", "Keep it under 10 MB", "A GIF that comes out bigger is made again with fewer colors, so it still uploads to Discord without Nitro.",
        &w.gifSmall, w.photo && w.gifs, false);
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
        before.photoClipboard != w.photoClipboard || before.photoShow != w.photoShow || before.gifs != w.gifs ||
        before.gifSeconds != w.gifSeconds || before.gifFps != w.gifFps || before.gifSize != w.gifSize || before.gifSmall != w.gifSmall)
        SaveWristSoon(ui);
}


void VoiceSection(DriverLink& link, Ui& ui, float width)
{
    Ui::VoiceLib& lib = ui.voiceFx;
    if (!lib.loaded)
        LoadVoices(ui);
    const double now = ImGui::GetTime();
    Ui::VoiceEntry& cur = lib.voices[lib.selected];
    voicefx::Params p = cur.p; // edited below; applied at the end (a built-in one is copied first)
    bool changedOn = false;

    BeginCard("voiceon", width);
    CardLabel("VOICE CHANGER");
    {
        const bool was = lib.on;
        ToggleRow("voiceon", "Change my voice",
            "Everyone hears the voice you pick below, in VRChat, Discord and anything else using the Steam mic. Soundboard sounds "
            "stay as they are. Adds about 30 ms of delay.",
            &lib.on, true, true);
        changedOn = was != lib.on;
        if (link.connected && link.Stat("voice") != "1")
            Text(g_fonts.regular, g_fonts.base * 0.85f, col::Warn,
                "The running driver is older and doesn't have the voice changer: restart SteamVR after updating.");
    }
    EndCard();
    ImGui::Dummy(ImVec2(0, 4 * S()));

    // ---- hear yourself: live, or 5 seconds recorded by the driver and played back (only in your ears)
    BeginCard("tryit", width);
    SectionCardTop("HEAR YOURSELF", nullptr);
    {
        const bool driverHears = link.connected && link.Stat("hearSelf") == "1";
        ToggleRow("hearlive", "Hear yourself live",
            "Plays what others hear into your headset as you talk, about a tenth of a second late. Turns itself off when the "
            "panel restarts. If it echoes or squeals, lower the volume.",
            &lib.hear, driverHears, true);
        float vol = lib.hearVolume * 100.0f;
        if (SliderToggleRow("hearvol", "Volume", "How loud you hear yourself.", &vol, 5, 100, 70, "%.0f%%", driverHears && lib.hear)) {
            lib.hearVolume = std::round(vol) / 100.0f;
            lib.dirty = true;
        }
        const ImVec2 lp = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(lp.x, lp.y - 8 * S()), ImVec2(lp.x + ImGui::GetContentRegionAvail().x, lp.y - 8 * S()), U32(col::Line), 1.0f);
        ImGui::Dummy(ImVec2(0, 4 * S()));
    }
    {
        const float inner = ImGui::GetContentRegionAvail().x, left = ImGui::GetCursorPosX();
        const float y = ImGui::GetCursorPosY();
        ImGui::PushTextWrapPos(left + inner - 300 * S());
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 3 * S()));
        Text(g_fonts.semibold, g_fonts.base * 1.05f, col::Text, "Record and play back");
        Text(g_fonts.regular, g_fonts.base * 0.88f, col::Dim,
            "Records 5 seconds of you talking, then plays it back with this voice, only in your ears. Nobody else hears it.");
        ImGui::PopStyleVar();
        ImGui::PopTextWrapPos();
        const float after = ImGui::GetCursorPosY();
        const bool driverHas = link.connected && link.Stat("voice") == "1";
        const bool recording = lib.testCount >= 0;
        const bool playing = now < lib.playingUntil;
        std::string label = "Record 5 s";
        if (recording) {
            const float progress = std::strtof(link.Stat("voiceTestProgress").c_str(), nullptr);
            label = link.Stat("voiceTest") == "1" ? Fmt("Recording... %.0f s", std::max(1.0f, 5.0f - progress * 5.0f + 0.49f)) : "Getting it ready...";
        } else if (playing) {
            label = "Playing...";
        }
        ImGui::PushFont(g_fonts.semibold, g_fonts.base);
        const float bw = ImGui::CalcTextSize(label.c_str()).x + 2 * 22 * S(), bh = ImGui::GetTextLineHeight() + 24 * S();
        ImGui::PopFont();
        ImGui::SetCursorPos(ImVec2(left + inner - bw - 8 * S(), CenteredY(y, after - y, bh)));
        ImGui::BeginDisabled(!driverHas || recording || playing);
        ImGui::PushFont(g_fonts.semibold, g_fonts.base);
        if (PrimaryButton(label.c_str())) {
            lib.testCount = std::atoi(link.Stat("voiceTestCount").c_str());
            lib.testAt = now;
            link.Command("voicetest");
        }
        ImGui::PopFont();
        ImGui::EndDisabled();
        ImGui::SetCursorPos(ImVec2(left, std::max(after, ImGui::GetCursorPosY()) + 10 * S()));
        ImGui::Dummy(ImVec2(0, 0));
    }
    EndCard();
    ImGui::Dummy(ImVec2(0, 4 * S()));

    // ---- voices: a card each, then "New voice"
    BeginCard("voices", width);
    {
        static double deleteArmed = -10;
        const float y0 = ImGui::GetCursorPosY();
        SectionCardTop("VOICES", nullptr);
        if (!cur.builtin) { // Delete (press twice)
            const bool armed = now - deleteArmed < 3.0;
            const char* label = armed ? "Press again to delete" : "Delete voice";
            ImGui::PushFont(g_fonts.semibold, g_fonts.base);
            const float bw = ImGui::CalcTextSize(label).x + 2 * 16 * S();
            ImGui::PopFont();
            const ImVec2 back = ImGui::GetCursorPos();
            ImGui::SetCursorPos(ImVec2(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX() - bw - 4 * S(), y0 - 8 * S()));
            if (GhostButton(label, ImVec2(16, 6))) {
                if (armed) {
                    lib.voices.erase(lib.voices.begin() + lib.selected);
                    lib.selected = 0;
                    lib.dirty = true;
                    deleteArmed = -10;
                    EndCard();
                    return; // (drawn again next frame)
                }
                deleteArmed = now;
            }
            ImGui::SetCursorPos(back);
        }
        const float inner = ImGui::GetContentRegionAvail().x, gap = 18 * S();
        const int perRow = 4;
        const float cw = (inner - gap * (perRow - 1) - 6 * S()) / perRow, ch = 150 * S();
        const float left = ImGui::GetCursorPosX();
        float y = ImGui::GetCursorPosY();
        const int count = static_cast<int>(lib.voices.size()) + 1;
        for (int i = 0; i < count; ++i) {
            const int col_ = i % perRow;
            if (i > 0 && col_ == 0)
                y += ch + gap;
            ImGui::SetCursorPos(ImVec2(left + col_ * (cw + gap), y));
            const ImVec2 sp = ImGui::GetCursorScreenPos();
            ImGui::PushID(i);
            const bool pressed = ImGui::InvisibleButton("voice", ImVec2(cw, ch));
            const bool hovered = ImGui::IsItemHovered();
            ImGui::PopID();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const bool isNew = i == count - 1;
            const bool selected = !isNew && i == lib.selected;
            const float r = 18 * S();
            if (selected) {
                dl->AddRectFilled(ImVec2(sp.x + 4 * S(), sp.y + 4 * S()), ImVec2(sp.x + cw + 4 * S(), sp.y + ch + 4 * S()), U32(col::Accent2), r);
                dl->AddRectFilled(sp, ImVec2(sp.x + cw, sp.y + ch), U32(col::Bg), r);
                dl->AddRect(sp, ImVec2(sp.x + cw, sp.y + ch), U32(col::Accent), r, 0, 2.5f * S());
            } else {
                dl->AddRect(sp, ImVec2(sp.x + cw, sp.y + ch), U32(hovered ? col::Dim : col::Line, isNew ? 0.8f : 1.0f), r, 0, 2 * S());
            }
            const Ui::VoiceEntry* e = isNew ? nullptr : &lib.voices[i];
            VoiceIcon(dl, ImVec2(sp.x + 18 * S(), sp.y + 18 * S()), 58 * S(), e);
            const float a = isNew ? 0.7f : 1.0f;
            const std::string name = isNew ? "New voice" : e->name;
            const std::string sub = isNew ? "Starts from this one" : VoiceSub(*e);
            dl->PushClipRect(sp, ImVec2(sp.x + cw - 10 * S(), sp.y + ch), true);
            dl->AddText(g_fonts.semibold, g_fonts.base * 1.05f, ImVec2(sp.x + 18 * S(), sp.y + 88 * S()), U32(col::Text, a), name.c_str());
            dl->AddText(g_fonts.regular, g_fonts.base * 0.78f, ImVec2(sp.x + 18 * S(), sp.y + 116 * S()), U32(col::Dim, a), sub.c_str());
            dl->PopClipRect();
            if (pressed) {
                if (isNew) {
                    Ui::VoiceEntry n{ FreeName(lib, "My voice", true), p, false };
                    lib.voices.push_back(n);
                    lib.selected = static_cast<int>(lib.voices.size()) - 1;
                } else {
                    lib.selected = i;
                }
                lib.dirty = true;
                EndCard();
                return; // (the new one draws next frame)
            }
        }
        ImGui::SetCursorPos(ImVec2(left, y + ch + 16 * S()));
        ImGui::Dummy(ImVec2(0, 0));
    }
    EndCard();
    ImGui::Dummy(ImVec2(0, 4 * S()));

    // ---- layers
    BeginCard("layers", width);
    SectionCardTop("LAYERS", "Copies of your voice, each at its own pitch, volume and delay. They all play at once.");
    {
        const float inner = ImGui::GetContentRegionAvail().x, left = ImGui::GetCursorPosX();
        // Columns: switch | - pitch + value | volume value | delay value | x (each value just right of its slider)
        const float swW = 50 * S(), btn = 36 * S(), valW = 84 * S(), g = 12 * S(), groupGap = 30 * S();
        const float fixed = swW + groupGap + (btn + g + g + btn + g + valW) + groupGap + (g + valW) + groupGap + (g + valW) + groupGap + btn + 4 * S();
        const float rest = std::max(300 * S(), inner - fixed);
        const float pitchW = rest * 0.36f, volW = rest * 0.32f, delW = rest * 0.32f;
        const float xPitchMinus = left + swW + groupGap, xPitch = xPitchMinus + btn + g, xPitchPlus = xPitch + pitchW + g, xPitchVal = xPitchPlus + btn + g,
                    xVol = xPitchVal + valW + groupGap, xVolVal = xVol + volW + g, xDel = xVolVal + valW + groupGap, xDelVal = xDel + delW + g,
                    xDel_ = left + inner - btn - 4 * S();
        const float headY = ImGui::GetCursorPosY();
        const float hs = g_fonts.base * 0.8f;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 o = ImGui::GetCursorScreenPos();
        auto head = [&](float x, const char* t) { dl->AddText(g_fonts.semibold, hs, ImVec2(o.x + (x - left), o.y), U32(col::Dim), t); };
        head(xPitch, "Pitch");
        head(xVol, "Volume");
        head(xDel, "Delay");
        float y = headY + hs * 1.6f;
        int remove = -1;
        for (size_t i = 0; i < p.layers.size(); ++i) {
            voicefx::Layer& l = p.layers[i];
            const float rowH = 56 * S();
            {
                const ImVec2 lp = ImGui::GetCursorScreenPos();
                (void)lp;
                const ImVec2 wp = ImGui::GetWindowPos();
                const float sy = wp.y + y - ImGui::GetScrollY();
                dl->AddLine(ImVec2(o.x, sy), ImVec2(o.x + inner, sy), U32(col::Line), 1.0f);
            }
            ImGui::PushID(static_cast<int>(i));
            const float cy = y + rowH * 0.5f;
            const float a = l.on ? 1.0f : 0.4f;
            ImGui::SetCursorPos(ImVec2(left, cy - 14 * S()));
            Switch("on", &l.on);
            ImGui::SetCursorPos(ImVec2(xPitchMinus, cy - btn * 0.5f));
            if (RoundButton("minus", '-', btn))
                l.semitones = std::max(-12.0f, std::round((l.semitones - 0.1f) * 10) / 10);
            ImGui::SetCursorPos(ImVec2(xPitch, cy - 17 * S()));
            TrackSlider("pitch", &l.semitones, -12, 12, 0, 0, pitchW, 1.0f, a);
            ImGui::SetCursorPos(ImVec2(xPitchPlus, cy - btn * 0.5f));
            if (RoundButton("plus", '+', btn))
                l.semitones = std::min(12.0f, std::round((l.semitones + 0.1f) * 10) / 10);
            ImGui::SetCursorPos(ImVec2(xVol, cy - 17 * S()));
            TrackSlider("vol", &l.db, -24, 6, -24, 0, volW, 1.0f, a);
            ImGui::SetCursorPos(ImVec2(xDel, cy - 17 * S()));
            TrackSlider("delay", &l.delayMs, 0, 50, 0, 0, delW, 1.0f, a);
            ImGui::SetCursorPos(ImVec2(xDel_, cy - btn * 0.5f));
            if (RoundButton("remove", 'x', btn, p.layers.size() > 1))
                remove = static_cast<int>(i);
            ImGui::PopID();
            const float vs = g_fonts.base * 0.95f;
            auto value = [&](float x, const std::string& t) {
                const ImVec2 wp = ImGui::GetWindowPos();
                dl->AddText(g_fonts.semibold, vs, ImVec2(wp.x + x, wp.y + cy - vs * 0.65f - ImGui::GetScrollY()), U32(col::Accent, a), t.c_str());
            };
            value(xPitchVal, Semitones(l.semitones));
            value(xVolVal, Fmt(std::fabs(l.db) < 0.5f ? "0 dB" : "%+.0f dB", l.db));
            value(xDelVal, Fmt("%.0f ms", l.delayMs));
            y += rowH;
        }
        if (remove >= 0)
            p.layers.erase(p.layers.begin() + remove);
        {
            const ImVec2 wp = ImGui::GetWindowPos();
            const float sy = wp.y + y - ImGui::GetScrollY();
            dl->AddLine(ImVec2(o.x, sy), ImVec2(o.x + inner, sy), U32(col::Line), 1.0f);
        }
        ImGui::SetCursorPos(ImVec2(left, y + 16 * S()));
        ImGui::BeginDisabled(p.layers.size() >= voicefx::kMaxLayers);
        if (GhostButton("+  Add layer", ImVec2(18, 8)))
            p.layers.push_back({ 0, -6, 0, true });
        ImGui::EndDisabled();
        ImGui::SameLine(0, 22 * S());
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 9 * S());
        Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim, "Up to 6. A layer at 0 st and 0 ms is your real voice. The - and + buttons move pitch by 0.1.");
        ImGui::Dummy(ImVec2(0, 6 * S()));
    }
    EndCard();
    ImGui::Dummy(ImVec2(0, 4 * S()));

    // ---- effects: a switch each, its sliders under it
    BeginCard("effects", width);
    SectionCardTop("EFFECTS", "Robot tune works on every layer; the rest on their mix, in this order. Saved with the voice.");
    {
        auto effect = [&](const char* id, const char* title, const char* detail, bool* on, bool first, auto&& sliders) {
            ToggleRow(id, title, detail, on, true, first);
            const float inner = ImGui::GetContentRegionAvail().x, left = ImGui::GetCursorPosX(), gap = 44 * S();
            const float w = (inner - 110 * S() - gap * 2) / 3;
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 4 * S());
            const float y = ImGui::GetCursorPosY();
            float bottom = y;
            int column = 0;
            auto place = [&](auto&& draw) {
                ImGui::SetCursorPos(ImVec2(left + column * (w + gap), y));
                ImGui::PushID(column);
                draw(w);
                ImGui::PopID();
                bottom = std::max(bottom, ImGui::GetCursorPosY());
                ++column;
            };
            ImGui::PushID(id); // sliders share names across effects ("Amount" in Even out, Drive, Reverb)
            sliders(place, *on);
            ImGui::PopID();
            ImGui::SetCursorPos(ImVec2(left, bottom + 18 * S()));
            ImGui::Dummy(ImVec2(0, 0));
        };
        // Every effect from the shared list (voice_fx.h Effects(): Voice Lab draws the same one).
        bool first = true;
        for (const voicefx::EffectInfo& fx : voicefx::Effects()) {
            effect(fx.id, fx.title, fx.detail, &(p.*fx.on), first, [&](auto&& place, bool on) {
                for (int k = 0; k < fx.sliderCount; ++k) {
                    const voicefx::SliderInfo& sl = fx.sliders[k];
                    float* v = &(p.*sl.value);
                    place([&](float w) { LabeledSlider(sl.label, voicefx::Show(sl, *v).c_str(), v, sl.min, sl.max, sl.fillFrom, sl.def, w, sl.snap, on); });
                }
            });
            first = false;
        }
    }
    EndCard();
    ImGui::Dummy(ImVec2(0, 4 * S()));

    // ---- level (saved with each voice)
    BeginCard("level", width);
    SectionCardTop("LEVEL", nullptr);
    {
        // (first row: no hairline above; SliderToggleRow always draws one, so the card's top line stands in)
        SliderToggleRow("loud", "Loudness",
            "The changed voice is kept as loud as your normal voice, and never clips. Move this to make it a little louder or quieter than that.",
            &p.loudnessDb, -12, 12, 0, std::fabs(p.loudnessDb) < 0.5f ? "0 dB" : "%+.0f dB", true);
        p.loudnessDb = std::round(p.loudnessDb);
        SliderToggleRow("gate", "Quiet between words",
            "Shuts the mic off below this level, so breathing and room noise don't turn into hiss or echo. All the way left: off.",
            &p.gateDb, -80, -20, -50, p.gateDb <= -79.5f ? "Off" : "%.0f dB", true);
        p.gateDb = std::round(p.gateDb);
    }
    EndCard();
    ImGui::Dummy(ImVec2(0, 4 * S()));

    // Apply the edits: a built-in voice isn't changed, its "(edited)" copy is (made the first time).
    if (p.ToText() != cur.p.ToText()) {
        if (cur.builtin) {
            const std::string name = cur.name + " (edited)";
            int found = -1;
            for (size_t i = 0; i < lib.voices.size(); ++i)
                if (lib.voices[i].name == name)
                    found = static_cast<int>(i);
            if (found < 0) {
                lib.voices.push_back({ name, p, false });
                found = static_cast<int>(lib.voices.size()) - 1;
            } else {
                lib.voices[found].p = p;
            }
            lib.selected = found;
        } else {
            cur.p = p;
        }
        lib.dirty = true;
    }
    if (changedOn)
        lib.dirty = true;
}

void ResetVoiceSection(Ui& ui)
{
    ui.voiceFx.on = false;
    ui.voiceFx.selected = 0;
    ui.voiceFx.dirty = true;
}

void ResetViewfinder(Ui& ui)
{
    const WristSettings d;
    WristSettings& w = ui.wrist;
    w.photo = d.photo, w.photoHold = d.photoHold, w.photoSound = d.photoSound, w.photoClipboard = d.photoClipboard, w.photoShow = d.photoShow;
    w.gifs = d.gifs, w.gifSeconds = d.gifSeconds, w.gifFps = d.gifFps, w.gifSize = d.gifSize, w.gifSmall = d.gifSmall;
    SaveWristSoon(ui);
}

bool ViewfinderChanged(const Ui& ui)
{
    const WristSettings d;
    const WristSettings& w = ui.wrist;
    return w.photo != d.photo || w.photoHold != d.photoHold || w.photoSound != d.photoSound || w.photoClipboard != d.photoClipboard ||
        w.photoShow != d.photoShow || w.gifs != d.gifs || w.gifSeconds != d.gifSeconds || w.gifFps != d.gifFps || w.gifSize != d.gifSize ||
        w.gifSmall != d.gifSmall;
}

} // namespace

// Every frame the panel draws, and every 2 s while it isn't (overlay.cpp): the voice to the driver when it changed (or
// the driver came back, or Voice Lab saved the voice in use), the voice file saved once nothing is held, and the
// test's playback once the driver has written it.
void VoiceSync(DriverLink& link, Ui& ui)
{
    Ui::VoiceLib& lib = ui.voiceFx;
    if (!lib.loaded) {
        if (!ui.addons)
            return;
        LoadVoices(ui);
    }
    ReloadVoicesIfChanged(ui);
    const double now = ImGui::GetTime();
    if (link.connected && !lib.wasConnected)
        lib.sent.clear(), lib.hearSent.clear();
    lib.wasConnected = link.connected;
    if (link.connected) {
        voicefx::Params p = lib.voices[lib.selected].p;
        p.on = lib.on;
        const std::string text = p.ToText();
        if (text != lib.sent && (now - lib.sentAt > 0.05 || !ImGui::IsAnyItemActive())) {
            link.Command("voice " + text);
            lib.sent = text;
            lib.sentAt = now;
        }
    }
    if (link.connected) {
        char hear[48];
        snprintf(hear, sizeof(hear), "hearself %d %.2f", lib.hear ? 1 : 0, lib.hearVolume);
        if (hear != lib.hearSent && (now - lib.sentAt > 0.05 || !ImGui::IsAnyItemActive())) {
            link.Command(hear);
            lib.hearSent = hear;
            lib.sentAt = now;
        }
    }
    if (lib.dirty && !ImGui::IsAnyItemActive()) {
        lib.dirty = false;
        SaveVoices(ui);
    }
    if (lib.testCount >= 0) {
        const std::string count = link.Stat("voiceTestCount");
        if (!count.empty() && std::atoi(count.c_str()) > lib.testCount) {
            const std::string file = link.Stat("voiceTestFile");
            lib.testCount = -1;
            if (!file.empty()) {
                const std::wstring w(file.begin(), file.end()); // (the temp folder's path, as the driver wrote it)
                PlaySoundW(w.c_str(), nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT);
                lib.playingUntil = now + 5.3;
            }
        } else if (now - lib.testAt > 12) {
            lib.testCount = -1; // nothing came (no headset mic?)
        }
    }
}

void DrawGadgetsPage(DriverLink& link, Ui& ui, float width)
{
    if (!ui.voiceFx.loaded && ui.addons)
        LoadVoices(ui);
    const bool vfChanged = ViewfinderChanged(ui);
    const bool voiceChanged = ui.voiceFx.on || ui.voiceFx.selected != 0;
    if (PageTitleRow("Gadgets", "Extra tools you use with your hands", width, { { "Reset section", ui.gadget == 0 ? vfChanged : voiceChanged } }) == 0) {
        if (ui.gadget == 0)
            ResetViewfinder(ui);
        else
            ResetVoiceSection(ui);
    }
    // The section pills
    {
        const float y = ImGui::GetCursorPosY() + 2 * S();
        ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + 8 * S(), y));
        if (SectionPill("Viewfinder", 0, ui.gadget == 0, ui.wrist.photo))
            ui.gadget = 0;
        ImGui::SameLine(0, 12 * S());
        ImGui::SetCursorPosY(y);
        if (SectionPill("Voice changer", 1, ui.gadget == 1, ui.voiceFx.loaded && ui.voiceFx.on))
            ui.gadget = 1;
        ImGui::Dummy(ImVec2(0, 10 * S()));
    }
    if (ui.gadget == 0)
        ViewfinderCard(ui, width);
    else if (ui.voiceFx.loaded)
        VoiceSection(link, ui, width);
    FlushWristSave(ui);
}

} // namespace panel
