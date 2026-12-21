// First-run setup (asked 2026-12-20): four short screens the first time the panel opens - welcome, picture, mic and
// which wrist the watch goes on - so most people never need the settings pages. Skip is always there; Home's
// "Something wrong?" card can run it again. Done is remembered in wrist.ini (setup_done).

#include "panel.h"

namespace panel {

namespace {

constexpr int kSteps = 4;

// Step dots across the top: done ones pink, the current one wide.
void Dots(int step, float inner)
{
    const float d = 12 * S(), wide = 36 * S(), gap = 10 * S();
    const float total = wide + (kSteps - 1) * (d + gap);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    float x = p.x + (inner - total) * 0.5f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (int i = 0; i < kSteps; ++i) {
        const float w = i == step ? wide : d;
        dl->AddRectFilled(ImVec2(x, p.y), ImVec2(x + w, p.y + d), U32(i <= step ? col::Accent : col::Track), d * 0.5f);
        x += w + gap;
    }
    ImGui::Dummy(ImVec2(inner, d + 18 * S()));
}

void Heading(const char* title, const char* line, float inner)
{
    Text(g_fonts.bold, g_fonts.base * 1.7f, col::Text, title);
    ImGui::Dummy(ImVec2(0, 2 * S()));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
    Text(g_fonts.regular, g_fonts.base * 1.0f, col::Dim, line);
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, 16 * S()));
}

// A big choice tile (the watch's hand): outlined, the picked one pale on a periwinkle shadow.
bool HandTile(const char* label, const char* sub, bool picked, float w, float h, bool right)
{
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushID(label);
    const bool pressed = ImGui::InvisibleButton("hand", ImVec2(w + 6 * S(), h + 6 * S()));
    const bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = 16 * S();
    if (picked)
        dl->AddRectFilled(ImVec2(p.x + 6 * S(), p.y + 6 * S()), ImVec2(p.x + w + 6 * S(), p.y + h + 6 * S()), U32(col::Accent2), r);
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), U32(picked ? col::Pale : hovered ? kSquareHover : kSquareFill), r);
    dl->AddRect(p, ImVec2(p.x + w, p.y + h), U32(picked ? col::Pale : hovered ? col::Dim : col::Line), r, 0, 2.5f * S());
    const ImU32 ink = U32(picked ? col::Ink : col::Text);
    // A wrist with a watch: an arm band and a face, mirrored for the right hand.
    const float cx = p.x + w * 0.5f, cy = p.y + h * 0.36f, u = h / 180.0f;
    const float dir = right ? 1.0f : -1.0f;
    dl->AddRectFilled(ImVec2(cx - 70 * u, cy - 14 * u), ImVec2(cx + 70 * u, cy + 14 * u), U32(picked ? col::Ink : col::Track, picked ? 0.25f : 1.0f), 14 * u);
    dl->AddRectFilled(ImVec2(cx + dir * 70 * u - 22 * u, cy - 20 * u), ImVec2(cx + dir * 70 * u + 22 * u, cy + 20 * u), U32(picked ? col::Ink : col::Track, picked ? 0.25f : 1.0f), 18 * u);
    dl->AddRectFilled(ImVec2(cx - 22 * u, cy - 26 * u), ImVec2(cx + 22 * u, cy + 26 * u), U32(col::Accent), 8 * u);
    dl->AddRect(ImVec2(cx - 22 * u, cy - 26 * u), ImVec2(cx + 22 * u, cy + 26 * u), ink, 8 * u, 0, 3 * u);
    const float fs = g_fonts.base * 1.3f;
    const ImVec2 ts = g_fonts.bold->CalcTextSizeA(fs, FLT_MAX, 0, label);
    dl->AddText(g_fonts.bold, fs, ImVec2(cx - ts.x * 0.5f, p.y + h * 0.64f), ink, label);
    const float ss = g_fonts.base * 0.9f;
    const ImVec2 st = g_fonts.regular->CalcTextSizeA(ss, FLT_MAX, 0, sub);
    dl->AddText(g_fonts.regular, ss, ImVec2(cx - st.x * 0.5f, p.y + h * 0.64f + ts.y + 6 * S()), U32(picked ? col::Ink : col::Dim, picked ? 0.75f : 1.0f), sub);
    return pressed;
}

void Finish(Ui& ui)
{
    ui.setupStep = -1;
    ui.wrist.setupDone = true;
    if (ui.addons)
        SaveWrist(ui.addons->Folder(), ui.wrist);
}

} // namespace

void DrawSetup(DriverLink& link, Ui& ui, float width)
{
    const int step = std::clamp(ui.setupStep, 0, kSteps - 1);
    BeginBox("setup", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    Dots(step, inner);
    const bool streaming = link.connected && link.StatB("streaming");
    switch (step) {
    case 0:
        Heading("Welcome to FragmentsVR", "Three quick choices and you're set: how the picture streams, how you sound, and which wrist the watch goes on. You can change any of it later.", inner);
        Text(g_fonts.regular, g_fonts.base * 0.95f, col::Text, "Everything here is also on the tabs at the top: Home, Picture, Sound, Body, Watch and Gadgets.");
        break;
    case 1:
        Heading("How should the picture stream?", "Pick the one that sounds like your Wi-Fi. Not sure? \"Find the best for my setup\" tests it for you.", inner);
        if (!link.connected)
            Text(g_fonts.regular, g_fonts.base * 0.95f, col::Warn, "Start SteamVR with your headset to pick this; you can do it later on the Picture tab.");
        else
            PictureChoice(link, ui, inner);
        break;
    case 2:
        Heading("How do you sound?", "Talk for five seconds and FragmentsVR sets your mic so friends hear you clearly in VRChat and Discord.", inner);
        if (!streaming)
            Text(g_fonts.regular, g_fonts.base * 0.95f, col::Warn, "Connect your headset to check your mic; you can do it later on the Sound tab.");
        else
            MicCheckBody(link, ui, inner);
        break;
    default: {
        Heading("Which wrist should the watch go on?", "It shows the time, what's playing and your batteries, and its buttons open the soundboard, your PC's windows and more.", inner);
        const float gap = 24 * S(), w = std::min((inner - gap - 12 * S()) * 0.5f, 380 * S()), h = 220 * S();
        const float x0 = ImGui::GetCursorPosX() + (inner - (w * 2 + gap)) * 0.5f, y = ImGui::GetCursorPosY();
        ImGui::SetCursorPos(ImVec2(x0, y));
        if (HandTile("Left wrist", "Point with your right hand", ui.wrist.hand < 0.5f, w, h, false) && ui.wrist.hand > 0.5f) {
            ui.wrist.hand = 0;
            ++ui.wristVersion;
        }
        ImGui::SetCursorPos(ImVec2(x0 + w + gap, y));
        if (HandTile("Right wrist", "Point with your left hand", ui.wrist.hand > 0.5f, w, h, true) && ui.wrist.hand < 0.5f) {
            ui.wrist.hand = 1;
            ++ui.wristVersion;
        }
        ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX(), y + h + 12 * S()));
        ImGui::Dummy(ImVec2(0, 0));
        break;
    }
    }
    // Back / Skip on the left, Next (or Done) on the right.
    ImGui::Dummy(ImVec2(0, 20 * S()));
    const float rowY = ImGui::GetCursorPosY(), left = ImGui::GetCursorPosX();
    if (step > 0 && GhostButton("Back"))
        --ui.setupStep;
    if (step > 0)
        ImGui::SameLine(0, 12 * S());
    ImGui::SetCursorPosY(rowY);
    if (step < kSteps - 1 && GhostButton("Skip setup"))
        Finish(ui);
    const char* next = step == 0 ? "Let's go" : step == kSteps - 1 ? "Done" : "Next";
    ImGui::PushFont(g_fonts.semibold, g_fonts.base);
    const float nw = ImGui::CalcTextSize(next).x + 2 * 28 * S();
    ImGui::PopFont();
    ImGui::SetCursorPos(ImVec2(left + inner - nw - 6 * S(), rowY));
    if (PrimaryButton(next, ImVec2(28, 12))) {
        if (step == kSteps - 1)
            Finish(ui);
        else
            ++ui.setupStep;
    }
    EndCard();
}

} // namespace panel
