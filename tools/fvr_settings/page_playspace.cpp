// Play space page: space drag, turning, gravity, floor, saved spots, button bindings.

#include "panel.h"

namespace panel {

namespace psui {

static const char* BtnName(int b)
{
    static const char* n[] = { "stick click", "grip", "trigger", "A / X", "B / Y" };
    return n[std::clamp(b, 0, 4)];
}
static std::string Summary(const playspace::Binding& b)
{
    if (!b.set)
        return "Not set";
    static const char* hands[] = { "left", "right", "either" };
    std::string s;
    char t[32];
    if (b.mod == playspace::kModGrip)
        s += "Hold grip, then ";
    else if (b.mod == playspace::kModTrigger)
        s += "Hold trigger, then ";
    const char* how = b.how == playspace::kHold ? "Hold" : b.how == playspace::kDoubleTap ? "Double-tap" : "Press";
    s += how;
    s += std::string(" ") + hands[std::clamp(b.hand, 0, 2)] + " " + BtnName(b.btn);
    if (b.how == playspace::kHold) {
        snprintf(t, sizeof(t), " for %.1f s", b.time);
        s += t;
    }
    return s;
}

// A flat row like the settings rows: title + help on the left, `control` (drawn with the cursor
// at the row's right edge, vertically centered) on the right.
template <class F>
static void Row(const char* id, float width, const char* title, const char* help, float ctrlW, F control)
{
    ImGui::PushID(id);
    BeginCard("row", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    const float left = ImGui::GetCursorPosX(), right = left + inner;
    const float rowTop = ImGui::GetCursorPosY();
    const float textW = inner - ctrlW - 36 * S();
    Text(g_fonts.semibold, g_fonts.base * 1.05f, col::Text, title);
    if (help && *help) {
        ImGui::PushTextWrapPos(left + textW);
        Text(g_fonts.regular, g_fonts.base * 0.88f, col::Dim, help);
        ImGui::PopTextWrapPos();
    }
    const float rowH = std::max(ImGui::GetCursorPosY() - rowTop - ImGui::GetStyle().ItemSpacing.y, 52 * S());
    control(rowTop, rowH, left, right);
    ImGui::SetCursorPos(ImVec2(left, rowTop + rowH));
    ImGui::Dummy(ImVec2(0, 0));
    EndCard();
    ImGui::PopID();
}

static bool SwitchRow(const char* id, float width, const char* title, const char* help, bool* on)
{
    bool changed = false;
    Row(id, width, title, help, 60 * S(), [&](float top, float h, float, float right) {
        ImGui::SetCursorPos(ImVec2(right - 54 * S(), CenteredY(top, h, 28 * S())));
        changed = Switch("##sw", on);
    });
    return changed;
}

static bool SegRow(const char* id, float width, const char* title, const char* help, const std::vector<std::string>& opts, int* idx)
{
    bool changed = false;
    Row(id, width, title, help, 420 * S(), [&](float top, float h, float left, float right) {
        const float segH = LineHeightOf(g_fonts.semibold, g_fonts.base * 0.9f) + 16 * S();
        ImGui::SetCursorPos(ImVec2(left, top + (h - segH) * 0.5f + 6 * S()));
        float v = static_cast<float>(*idx);
        if (Segmented(opts, &v, right)) {
            *idx = static_cast<int>(v + 0.5f);
            changed = true;
        }
    });
    return changed;
}

// Filled slider with the value above it (same look as the settings sliders). Returns true while changing.
static bool Slider(const char* id, float* v, float lo, float hi, float w, const char* fmt, float defTick = -1)
{
    char shown[48];
    snprintf(shown, sizeof(shown), fmt, *v);
    const float sx = ImGui::GetCursorPosX();
    Text(g_fonts.bold, g_fonts.base, col::Good, shown);
    ImGui::SetCursorPosX(sx);
    const float h = 38 * S();
    ImGui::SetNextItemWidth(w);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_SliderGrab, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12 * S(), (h - ImGui::GetFontSize()) * 0.5f));
    const bool changed = ImGui::SliderFloat(id, v, lo, hi, "");
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(5);
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    const float knob = 13 * S(), cy = (a.y + b.y) * 0.5f, x0 = a.x + knob, x1 = b.x - knob, th = 4 * S();
    const float t = std::clamp((*v - lo) / (hi - lo), 0.0f, 1.0f), kx = x0 + (x1 - x0) * t;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(x0 - th, cy - th), ImVec2(x1 + th, cy + th), U32(col::Track), th);
    dl->AddRectFilled(ImVec2(x0 - th, cy - th), ImVec2(kx + th, cy + th), U32(col::Accent), th);
    if (defTick > lo && defTick < hi) {
        const float dx = x0 + (x1 - x0) * (defTick - lo) / (hi - lo);
        dl->AddRectFilled(ImVec2(dx - 1.5f * S(), cy - 9 * S()), ImVec2(dx + 1.5f * S(), cy + 9 * S()), U32(col::Dim, 0.8f), 2 * S());
    }
    const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
    dl->AddCircleFilled(ImVec2(kx, cy), knob + (hot ? 5.0f : 3.0f) * S(), U32(col::Accent), 32);
    dl->AddCircleFilled(ImVec2(kx, cy), knob, U32(col::Ink), 32);
    dl->AddCircleFilled(ImVec2(kx, cy), knob - 2.5f * S(), U32(col::Pale), 32);
    return changed;
}

static bool SliderRow(const char* id, float width, const char* title, const char* help, float* v, float lo, float hi, const char* fmt,
    float defTick = -1)
{
    bool changed = false;
    const float ctrlW = std::min(width * 0.38f, 320.0f * S());
    Row(id, width, title, help, ctrlW, [&](float top, float h, float, float right) {
        const float ch = LineHeightOf(g_fonts.bold, g_fonts.base) + 38 * S() + ImGui::GetStyle().ItemSpacing.y;
        ImGui::SetCursorPos(ImVec2(right - ctrlW - 4 * S(), top + (h - ch) * 0.5f));
        changed = Slider("##s", v, lo, hi, ctrlW, fmt, defTick);
    });
    return changed;
}

} // namespace psui

void DrawPlaySpacePage(Ui& ui, float width)
{
    using namespace playspace;
    Engine* e = ui.play;
    const float k = S();
    {
        const float y = ImGui::GetCursorPosY();
        const float titleSize = g_fonts.base * 1.6f;
        Text(g_fonts.bold, titleSize, col::Text, "Play space");
        if (!ui.playNotice.empty() && ImGui::GetTime() - ui.playNoticeAt < 5.0) {
            ImGui::SameLine(0, 16 * k);
            ImGui::SetCursorPosY(y + (LineHeightOf(g_fonts.bold, titleSize) - LineHeightOf(g_fonts.semibold, g_fonts.base * 0.9f)) * 0.5f);
            Text(g_fonts.semibold, g_fonts.base * 0.9f, col::Good, ui.playNotice.c_str());
        }
        ImGui::PushFont(g_fonts.semibold, g_fonts.base);
        const float bw = ImGui::CalcTextSize("Reset play space").x + 36 * k;
        ImGui::PopFont();
        ImGui::SameLine(width - bw);
        ImGui::SetCursorPosY(y);
        ImGui::BeginDisabled(!e || e->Current().Zero());
        if (GhostButton("Reset play space", ImVec2(18, 8)) && e) {
            e->ResetOffset();
            e->Save();
            ui.playNotice = "Play space reset";
            ui.playNoticeAt = ImGui::GetTime();
        }
        ImGui::EndDisabled();
        ImGui::Dummy(ImVec2(0, 4 * k));
    }
    if (!e) {
        Text(g_fonts.regular, g_fonts.base, col::Dim, "The play space tools need SteamVR.");
        return;
    }
    Settings& s = e->s;
    bool dirty = false;

    // ---- Set floor: its steps replace the section while it runs
    if (e->FloorState() != Engine::Floor::Idle) {
        BeginCard("floor", width);
        CardLabel("SET FLOOR");
        const bool done = e->FloorState() == Engine::Floor::Done;
        const char* head = done ? "Floor set" : e->FloorState() == Engine::Floor::Holding ? "Hold still..." : "Rest a controller on the floor";
        Text(g_fonts.bold, g_fonts.base * 1.2f, col::Text, head);
        char msg[160];
        if (done)
            snprintf(msg, sizeof(msg), "Your floor moved %.1f cm.", e->FloorMovedCm());
        else
            snprintf(msg, sizeof(msg), "1. Put one controller flat on the floor and leave it there.   2. Pull the trigger on the other controller.");
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim, msg);
        ImGui::PopTextWrapPos();
        ImGui::Dummy(ImVec2(0, 6 * k));
        if (!done) {
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const float w = std::min(width - 40 * k, 520 * k), hh = 10 * k;
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(p, ImVec2(p.x + w, p.y + hh), U32(col::Track), hh * 0.5f);
            dl->AddRectFilled(p, ImVec2(p.x + w * std::clamp(e->FloorProgress(), 0.0f, 1.0f), p.y + hh), U32(col::Good), hh * 0.5f);
            ImGui::Dummy(ImVec2(w, hh + 8 * k));
            if (GhostButton("Cancel", ImVec2(18, 8)))
                e->FloorCancel();
        } else if (PrimaryButton("Done", ImVec2(24, 8))) {
            e->FloorCancel();
        }
        EndCard();
        ImGui::Dummy(ImVec2(0, 6 * k));
    } else {
        psui::Row("floorrow", width, "Floor height",
            "If the virtual floor sits above or below your real one, rest a controller on the floor and set it.",
            200 * k, [&](float top, float h, float, float right) {
                ImGui::PushFont(g_fonts.semibold, g_fonts.base);
                const float bw = ImGui::CalcTextSize("Set floor").x + 48 * k;
                ImGui::PopFont();
                ImGui::SetCursorPos(ImVec2(right - bw - 4 * k, CenteredY(top, h, 46 * k)));
                if (PrimaryButton("Set floor", ImVec2(24, 10)))
                    e->FloorBegin();
            });
    }

    // ---- Bindings editor (replaces the list while open)
    Ui::BindEditor& be = ui.bindEdit;
    static const char* kBindTitles[] = { "Space drag", "Space rotate", "Gravity on / off", "Reset play space" };
    static const char* kBindHelp[] = { "Grab the room with this button and move your hand to move it.",
        "Hold this and twist or tilt the controller to rotate.", "Toggle gravity from anywhere.",
        "Put the room back where SteamVR had it." };
    if (be.key >= 0) {
        BeginCard("bind", width);
        CardLabel("CHANGE CONTROLS");
        Text(g_fonts.bold, g_fonts.base * 1.2f, col::Text, kBindTitles[be.key]);
        ImGui::Dummy(ImVec2(0, 4 * k));
        Binding& d = be.draft;
        const float inner = ImGui::GetContentRegionAvail().x, left = ImGui::GetCursorPosX(), right = left + inner;
        auto line = [&](const char* label, const std::vector<std::string>& opts, int* v) {
            const float y = ImGui::GetCursorPosY();
            ImGui::SetCursorPosY(y + 6 * k);
            Text(g_fonts.semibold, g_fonts.base * 0.95f, col::Text, label);
            ImGui::SetCursorPos(ImVec2(left, y));
            float f = static_cast<float>(*v);
            if (Segmented(opts, &f, right))
                *v = static_cast<int>(f + 0.5f);
            ImGui::SetCursorPosY(y + 52 * k);
            ImGui::Dummy(ImVec2(0, 0));
        };
        line("Button", { "Stick click", "Grip", "Trigger", "A / X", "B / Y" }, &d.btn);
        line("Hand", { "Left", "Right", "Either" }, &d.hand);
        line("How", { "Press", "Hold", "Double-tap" }, &d.how);
        line("While holding", { "Nothing", "Grip", "Trigger" }, &d.mod);
        if (d.how == kHold) {
            Text(g_fonts.semibold, g_fonts.base * 0.95f, col::Text, "Hold for");
            ImGui::SameLine(0, 18 * k);
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 8 * k);
            psui::Slider("##hold", &d.time, 0.1f, 1.5f, 320 * k, "%.1f s", 0.3f);
        }
        d.set = true;
        // Conflicts: another binding on the very same press.
        for (int i = 0; i < kBindCount; ++i) {
            const Binding& o = s.bind[i];
            if (i != be.key && o.set && o.btn == d.btn && o.hand == d.hand && o.how == d.how && o.mod == d.mod) {
                Text(g_fonts.semibold, g_fonts.base * 0.9f, col::Warn, (std::string("Same as \"") + kBindTitles[i] + "\". Both would run.").c_str());
                break;
            }
        }
        // Listen for a press.
        if (e->Listening()) {
            Binding got;
            if (e->ListenResult(&got)) {
                d.btn = got.btn;
                d.hand = got.hand == kEither ? d.hand : got.hand;
                static const char* hn[] = { "left", "right", "either" };
                be.found = std::string("Detected: ") + psui::BtnName(d.btn) + " on the " + hn[d.hand] + " controller";
            }
            Text(g_fonts.semibold, g_fonts.base * 0.9f, col::Accent2, "Press any button on a controller...");
            if (GhostButton("Stop listening", ImVec2(16, 6)))
                e->ListenCancel();
        } else {
            if (GhostButton("Listen for a press", ImVec2(16, 6)))
                e->ListenBegin();
            if (!be.found.empty()) {
                ImGui::SameLine(0, 14 * k);
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 6 * k);
                Text(g_fonts.regular, g_fonts.base * 0.9f, col::Good, be.found.c_str());
            }
        }
        ImGui::Dummy(ImVec2(0, 8 * k));
        if (PrimaryButton("Save", ImVec2(26, 9))) {
            s.bind[be.key] = d;
            e->ListenCancel();
            e->Save();
            be = Ui::BindEditor{};
        } else {
            ImGui::SameLine(0, 18 * k);
            if (GhostButton("Cancel", ImVec2(18, 9))) {
                e->ListenCancel();
                be = Ui::BindEditor{};
            } else {
                ImGui::SameLine(0, 10 * k);
                if (GhostButton("Clear", ImVec2(18, 9))) {
                    s.bind[be.key].set = false;
                    e->ListenCancel();
                    e->Save();
                    be = Ui::BindEditor{};
                }
            }
        }
        EndCard();
        ImGui::Dummy(ImVec2(0, 6 * k));
    } else {
        BeginCard("ctl", width);
        CardLabel("CONTROLS");
        ImGui::Dummy(ImVec2(0, 0));
        EndCard();
        // Gravity and reset do nothing while the room can't move (Space drag and Space rotate both off).
        const bool moveTools = s.drag || s.rot;
        for (int i = 0; i < kBindCount; ++i) {
            const bool off = !moveTools && (i == kBindGravity || i == kBindReset);
            ImGui::BeginDisabled(off);
            psui::Row(kBindTitles[i], width, kBindTitles[i], kBindHelp[i], 360 * k, [&](float top, float h, float, float right) {
                ImGui::PushFont(g_fonts.regular, g_fonts.base * 0.88f);
                const std::string sum = psui::Summary(s.bind[i]);
                const float tw = ImGui::CalcTextSize(sum.c_str()).x;
                ImGui::PopFont();
                const char* label = s.bind[i].set ? "Change" : "Set";
                ImGui::PushFont(g_fonts.semibold, g_fonts.base);
                const float bw = ImGui::CalcTextSize(label).x + 36 * k;
                ImGui::PopFont();
                ImGui::SetCursorPos(ImVec2(right - bw - 4 * k, CenteredY(top, h, 44 * k)));
                if (GhostButton(label, ImVec2(18, 8))) {
                    be.key = i;
                    be.draft = s.bind[i];
                    be.found.clear();
                }
                ImGui::SetCursorPos(ImVec2(right - bw - 20 * k - tw, CenteredY(top, h, 20 * k)));
                Text(g_fonts.regular, g_fonts.base * 0.88f, s.bind[i].set ? col::Pale : col::Warn, sum.c_str());
            });
            ImGui::EndDisabled();
        }
        if (!moveTools) {
            ImGui::Indent(8 * k);
            Text(g_fonts.regular, g_fonts.base * 0.88f, col::Dim, "Gravity and Reset play space work once Space drag or Space rotate is on.");
            ImGui::Unindent(8 * k);
        }
    }

    // ---- Space drag
    {
        BeginCard("dragsec", width);
        CardLabel("SPACE DRAG");
        ImGui::Dummy(ImVec2(0, 0));
        EndCard();
        dirty |= psui::SwitchRow("drag", width, "Space drag", "Grab the room and move it around you. Great for walking farther than your room.", &s.drag);
        if (s.drag) {
            dirty |= psui::SliderRow("speed", width, "Drag speed", "How far the room moves for each bit your hand moves.", &s.speed, 0.5f, 3.0f, "%.1fx", 1.0f);
            dirty |= psui::SwitchRow("level", width, "Keep floor level", "Dragging never changes your height.", &s.levelFloor);
            dirty |= psui::SwitchRow("buzz", width, "Buzz when you grab", "A short buzz in the hand that grabs the room.", &s.buzz);
            dirty |= psui::SwitchRow("nodash", width, "Only with the menu closed", "Ignore the buttons while the SteamVR dashboard is open.", &s.noDash);
        }
        if (ImGui::GetCursorPosY() >= 0) { // Advanced
            const float y = ImGui::GetCursorPosY();
            ImGui::SetCursorPosY(y + 6 * k);
            ImGui::PushID("adv");
            if (GhostButton(ui.playAdvanced ? "Hide advanced" : "Advanced", ImVec2(16, 6)))
                ui.playAdvanced = !ui.playAdvanced;
            ImGui::PopID();
            if (ui.playAdvanced)
                dirty |= psui::SwitchRow("keep", width, "Keep position after SteamVR restarts",
                    "Off puts the room back where SteamVR had it whenever SteamVR starts.", &s.keep);
        }
    }

    // ---- Space rotate (its own button; dragging never rotates)
    {
        ImGui::Dummy(ImVec2(0, 8 * k));
        BeginCard("turnsec", width);
        CardLabel("SPACE ROTATE");
        ImGui::Dummy(ImVec2(0, 0));
        EndCard();
        dirty |= psui::SwitchRow("rot", width, "Space rotate",
            "Hold the Space rotate button (left stick by default) and twist or tilt that controller: you rotate with it, in place.", &s.rot);
        if (s.rot)
            dirty |= psui::SwitchRow("anydir", width, "Rotate in every direction",
            "Rotate the room on any axis, even upside down. Off keeps it upright and only rotates left and right.", &s.anyDirection);
        if (s.rot && !s.anyDirection) {
            int snap = s.snap;
            if (psui::SegRow("snap", width, "Rotate in steps", "Snap to a fixed angle instead of rotating smoothly.", { "Smooth", "15 deg", "45 deg", "90 deg" }, &snap)) {
                s.snap = snap;
                dirty = true;
            }
        }
    }

    // ---- Gravity
    {
        ImGui::Dummy(ImVec2(0, 8 * k));
        BeginCard("gravsec", width);
        CardLabel("GRAVITY");
        ImGui::Dummy(ImVec2(0, 0));
        EndCard();
        const bool gravOff = !s.drag && !s.rot;
        if (gravOff) {
            ImGui::Indent(8 * k);
            Text(g_fonts.regular, g_fonts.base * 0.88f, col::Dim, "Turn on Space drag or Space rotate to use gravity.");
            ImGui::Unindent(8 * k);
        }
        ImGui::BeginDisabled(gravOff);
        dirty |= psui::SwitchRow("grav", width, "Gravity", "Let go of the room in the air and it falls back to the floor.", &s.gravity);
        if (s.gravity) {
            int g = s.gravityPreset;
            if (psui::SegRow("gp", width, "Strength", "", { "Moon", "Mars", "Earth", "Jupiter", "Custom" }, &g)) {
                s.gravityPreset = g;
                dirty = true;
            }
            if (s.gravityPreset == 4)
                dirty |= psui::SliderRow("gc", width, "Custom strength", "Metres per second, every second. Earth is 9.8.", &s.gravityCustom, 0.5f, 50.0f, "%.1f", 9.81f);
            dirty |= psui::SwitchRow("mom", width, "Momentum", "Let go mid-drag and you fly the way you threw yourself, until you land.", &s.momentum);
            if (s.momentum) {
                dirty |= psui::SliderRow("fling", width, "Throw strength", "How hard a throw sends you, from your hand's speed.", &s.fling, 0.5f, 3.0f, "%.1fx", 1.0f);
                float pct = s.airFriction * 100.0f;
                if (psui::SliderRow("airf", width, "Air friction", "How much of a throw's speed is lost each second in the air.", &pct, 0.0f, 95.0f, "%.0f%%", 0.0f)) {
                    s.airFriction = pct / 100.0f;
                    dirty = true;
                }
            }
            if (s.levelFloor)
                Text(g_fonts.regular, g_fonts.base * 0.88f, col::Warn, "Keep floor level is on, so gravity has nothing to pull on.");
        }
        ImGui::EndDisabled();
    }

    // ---- Position nudges
    {
        ImGui::Dummy(ImVec2(0, 8 * k));
        BeginCard("possec", width);
        CardLabel("POSITION");
        ImGui::Dummy(ImVec2(0, 0));
        EndCard();
        Offset o = e->Current();
        struct N
        {
            const char* name;
            const char* help;
            float Offset::*f;
            float step;
            const char* unit;
        };
        const N rows[] = {
            { "Forward / back", "Move the room 10 cm at a time.", &Offset::z, 0.1f, " m" },
            { "Left / right", "", &Offset::x, 0.1f, " m" },
            { "Up / down", "", &Offset::y, 0.1f, " m" },
            { "Turn", "5 degrees at a time.", &Offset::yaw, 5.0f, " deg" },
            { "Tilt forward / back", "", &Offset::pitch, 5.0f, " deg" },
            { "Tilt left / right", "", &Offset::roll, 5.0f, " deg" },
        };
        bool nudged = false;
        for (const N& n : rows) {
            psui::Row(n.name, width, n.name, n.help, 300 * k, [&](float top, float h, float, float right) {
                const float d = 38 * k;
                ImGui::SetCursorPos(ImVec2(right - d * 2 - 12 * k, CenteredY(top, h, d)));
                ImGui::PushID(n.name);
                const float sign = n.f == &Offset::z ? -1.0f : 1.0f; // forward is a negative z, but "+" reads as forward
                if (StepButton("##m", false)) {
                    o.*n.f -= n.step * sign;
                    nudged = true;
                }
                ImGui::SameLine(0, 12 * k);
                if (StepButton("##p", true)) {
                    o.*n.f += n.step * sign;
                    nudged = true;
                }
                ImGui::PopID();
                char v[32];
                float shown = o.*n.f * sign;
                snprintf(v, sizeof(v), n.step < 1 ? "%+.1f%s" : "%+.0f%s", shown, n.unit);
                ImGui::PushFont(g_fonts.bold, g_fonts.base);
                const float tw = ImGui::CalcTextSize(v).x;
                ImGui::PopFont();
                ImGui::SetCursorPos(ImVec2(right - d * 2 - 28 * k - tw, CenteredY(top, h, 24 * k)));
                Text(g_fonts.bold, g_fonts.base, shown == 0 ? col::Dim : col::Good, v);
            });
        }
        if (nudged) {
            o.pitch = std::clamp(o.pitch, -180.0f, 180.0f);
            o.roll = std::clamp(o.roll, -180.0f, 180.0f);
            e->SetOffset(o);
            dirty = true;
        }
    }

    // ---- Saved spots
    {
        ImGui::Dummy(ImVec2(0, 8 * k));
        BeginCard("spots", width);
        CardLabel("SAVED SPOTS");
        Text(g_fonts.regular, g_fonts.base * 0.88f, col::Dim, "Remember where the room is and jump back to it later.");
        ImGui::Dummy(ImVec2(0, 6 * k));
        int del = -1, go = -1;
        const float rowW = ImGui::GetContentRegionAvail().x;
        float x = 0;
        for (size_t i = 0; i < e->spots.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            ImGui::PushFont(g_fonts.semibold, g_fonts.base);
            const float w = ImGui::CalcTextSize(e->spots[i].name.c_str()).x + 36 * k + 44 * k;
            ImGui::PopFont();
            if (x > 0 && x + w > rowW)
                x = 0;
            else if (x > 0)
                ImGui::SameLine(0, 10 * k);
            if (GhostButton(e->spots[i].name.c_str(), ImVec2(18, 8)))
                go = static_cast<int>(i);
            ImGui::SameLine(0, 4 * k);
            if (GhostButton("x", ImVec2(10, 8)))
                del = static_cast<int>(i);
            x += w + 10 * k;
            ImGui::PopID();
        }
        ImGui::Dummy(ImVec2(0, 6 * k));
        if (PrimaryButton("Save this spot", ImVec2(24, 9))) {
            Spot sp;
            sp.name = "Spot " + std::to_string(e->spots.size() + 1);
            sp.o = e->Current();
            e->spots.push_back(sp);
            dirty = true;
        }
        if (go >= 0) {
            e->SetOffset(e->spots[go].o);
            ui.playNotice = "Moved to " + e->spots[go].name;
            ui.playNoticeAt = ImGui::GetTime();
            dirty = true;
        }
        if (del >= 0) {
            e->spots.erase(e->spots.begin() + del);
            dirty = true;
        }
        EndCard();
    }
    if (dirty)
        e->Save();
    ImGui::Dummy(ImVec2(0, 10 * k));
}

} // namespace panel
