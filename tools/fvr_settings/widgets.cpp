// Drawing helpers and widgets shared by the pages: switches, segments, buttons, cards, meters.

#include "panel.h"

#include <map>

#include <cstring>

namespace panel {

// The driver leaves eye/face settings out when the headset has no such tracking (Quest 2, 3).
// No settings yet (driver not reachable) or the demo: show everything.
bool HasFaceEyes(const DriverLink& link)
{
    if (link.settings.empty())
        return true;
    for (const SettingRow& r : link.settings)
        if (r.key == "vrchatFaceOsc")
            return true;
    return false;
}

ImVec4 Mix(const ImVec4& a, const ImVec4& b, float t)
{
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}

// Horizontal pill-shaped bar fading from c0 to c1.
void GradientBar(ImDrawList* dl, ImVec2 a, ImVec2 b, const ImVec4& c0, const ImVec4& c1)
{
    const float r = (b.y - a.y) * 0.5f;
    dl->AddCircleFilled(ImVec2(a.x + r, a.y + r), r, U32(c0), 16);
    if (b.x - a.x <= r * 2)
        return;
    dl->AddCircleFilled(ImVec2(b.x - r, a.y + r), r, U32(c1), 16);
    dl->AddRectFilledMultiColor(ImVec2(a.x + r, a.y), ImVec2(b.x - r, b.y), U32(c0), U32(c1), U32(c1), U32(c0));
}

void Text(ImFont* font, float size, const ImVec4& color, const char* text)
{
    ImGui::PushFont(font, size);
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

// Text with the logo's RGB-split fringe: periwinkle (Accent2) left, pink (Accent) right, white on top.
static void GlitchAt(ImDrawList* dl, ImVec2 p, float size, const char* text, float alpha = 1.0f)
{
    const float o = std::max(1.0f, size * 0.05f);
    dl->AddText(ImVec2(p.x - o, p.y), U32(col::Accent2, 0.8f * alpha), text);
    dl->AddText(ImVec2(p.x + o, p.y), U32(col::Accent, 0.8f * alpha), text);
    dl->AddText(p, U32(col::Text, alpha), text);
}
void GlitchText(ImFont* font, float size, const char* text)
{
    ImGui::PushFont(font, size);
    GlitchAt(ImGui::GetWindowDrawList(), ImGui::GetCursorScreenPos(), size, text);
    ImGui::Dummy(ImGui::CalcTextSize(text));
    ImGui::PopFont();
}

// Switch: gradient track when on. Returns true when toggled.
bool Switch(const char* id, bool* on)
{
    const float h = 28 * S(), w = 50 * S();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h));
    if (clicked)
        *on = !*on;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool hovered = ImGui::IsItemHovered();
    const float line = std::max(1.5f, 1.5f * S());
    if (*on) { // acid track, dark outline, pink offset "sticker" shadow
        dl->AddRectFilled(ImVec2(p.x + 2.5f * S(), p.y + 2.5f * S()), ImVec2(p.x + w + 2.5f * S(), p.y + h + 2.5f * S()), U32(col::Accent), h * 0.5f);
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), U32(col::Good), h * 0.5f);
        dl->AddRect(p, ImVec2(p.x + w, p.y + h), U32(col::Ink), h * 0.5f, 0, line);
    } else {
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), U32(hovered ? ImVec4(0.12f, 0.10f, 0.17f, 1) : ImVec4(0.106f, 0.090f, 0.153f, 1)), h * 0.5f);
        dl->AddRect(p, ImVec2(p.x + w, p.y + h), U32(ImVec4(0.227f, 0.204f, 0.322f, 1)), h * 0.5f, 0, line);
    }
    const float r = h * 0.5f - 4 * S();
    const float cx = *on ? p.x + w - h * 0.5f : p.x + h * 0.5f;
    dl->AddCircleFilled(ImVec2(cx, p.y + h * 0.5f), r, U32(*on ? col::Ink : col::Dim));
    return clicked;
}

// Height of one line of text in this font and size.
float LineHeightOf(ImFont* font, float size)
{
    ImGui::PushFont(font, size);
    const float h = ImGui::GetTextLineHeight();
    ImGui::PopFont();
    return h;
}

float CapsY(ImFont* font, float size, float centerY)
{
    const ImFontGlyph* g = font->GetFontBaked(size)->FindGlyph('H');
    return g ? std::round(centerY - (g->Y0 + g->Y1) * 0.5f) : centerY - size * 0.6f;
}

bool PillButton(const char* label)
{
    const ImU32 color = ImGui::GetColorU32(ImGuiCol_Text);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0, 0, 0, 0)); // (ours is drawn over it)
    const bool clicked = ImGui::Button(label);
    ImGui::PopStyleColor();
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax(), ts = ImGui::CalcTextSize(label, nullptr, true);
    const char* end = std::strstr(label, "##"); // (what's after it is only its ID)
    ImGui::GetWindowDrawList()->AddText(ImVec2((a.x + b.x - ts.x) * 0.5f, CapsY(ImGui::GetFont(), ImGui::GetFontSize(), (a.y + b.y) * 0.5f)), color, label, end);
    return clicked;
}

// Cursor Y that centers something `h` tall on a row `rowH` tall starting at `rowTop`.
float CenteredY(float rowTop, float rowH, float h)
{
    return rowTop + (rowH - h) * 0.5f;
}

// A switch with its label to the right. Both are centered on a row `rowH` tall that starts at
// the cursor (pass the height of whatever else is on the line, e.g. a button next to it).
bool LabeledSwitch(const char* id, bool* on, const char* label, float rowH)
{
    const float top = ImGui::GetCursorPosY();
    const float size = g_fonts.base * 0.9f;
    ImGui::SetCursorPosY(CenteredY(top, rowH, 28 * S()));
    const bool toggled = Switch(id, on);
    // The label is drawn by hand: ImGui::Text would add the neighbouring button's text offset.
    const ImVec2 box = ImGui::GetItemRectMin();
    ImGui::PushFont(g_fonts.regular, size);
    const ImVec2 textSize = ImGui::CalcTextSize(label);
    ImGui::PopFont();
    const float x = box.x + 50 * S() + 10 * S();
    ImGui::GetWindowDrawList()->AddText(g_fonts.regular, size, ImVec2(x, box.y + (28 * S() - textSize.y) * 0.5f),
        U32(col::Text), label);
    ImGui::SameLine(0, 10 * S());
    ImGui::Dummy(ImVec2(textSize.x, 28 * S())); // so hovering the label works like the other labels
    return toggled;
}

// Row of options like iOS's segmented control, right-aligned at local x `right`.
// `value` holds the selected index. Returns true when the user picked a new one.
bool Segmented(const std::vector<std::string>& options, float* value, float right)
{
    ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.9f);
    const float padX = 16 * S(), h = ImGui::GetTextLineHeight() + 12 * S();
    float total = 0;
    std::vector<float> widths;
    for (const std::string& o : options) {
        widths.push_back(ImGui::CalcTextSize(o.c_str()).x + padX * 2);
        total += widths.back();
    }
    ImGui::SameLine(right - total - 4 * S());
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 6 * S());
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + total + 4 * S(), p.y + h + 4 * S()), U32(ImVec4(0.086f, 0.071f, 0.122f, 1)), (h + 4 * S()) * 0.5f);
    dl->AddRect(p, ImVec2(p.x + total + 4 * S(), p.y + h + 4 * S()), U32(col::Track), (h + 4 * S()) * 0.5f, 0, std::max(1.5f, 1.5f * S()));
    bool changed = false;
    float x = p.x + 2 * S();
    const int selected = static_cast<int>(*value + 0.5f);
    for (size_t i = 0; i < options.size(); ++i) {
        ImGui::SetCursorScreenPos(ImVec2(x, p.y + 2 * S()));
        ImGui::PushID(static_cast<int>(i));
        if (ImGui::InvisibleButton("seg", ImVec2(widths[i], h)) && static_cast<int>(i) != selected) {
            *value = static_cast<float>(i);
            changed = true;
        }
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        const bool on = static_cast<int>(i) == (changed ? static_cast<int>(*value) : selected);
        if (on)
            dl->AddRectFilled(ImVec2(x, p.y + 2 * S()), ImVec2(x + widths[i], p.y + 2 * S() + h), U32(col::Pale), h * 0.5f);
        else if (hovered)
            dl->AddRectFilled(ImVec2(x, p.y + 2 * S()), ImVec2(x + widths[i], p.y + 2 * S() + h), U32(ImVec4(1, 1, 1, 0.06f)), h * 0.5f);
        dl->AddText(ImVec2(x + padX, CapsY(g_fonts.semibold, g_fonts.base * 0.9f, p.y + 2 * S() + h * 0.5f)), on ? U32(col::Ink) : U32(hovered ? col::Text : col::Dim), options[i].c_str());
        x += widths[i];
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h + 4 * S() - 8 * S()));
    ImGui::Dummy(ImVec2(total, 0));
    ImGui::PopFont();
    return changed;
}

// Small outlined tag, e.g. "RESTART STEAMVR".
void Tag(const char* text, const ImVec4& color)
{
    ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.68f);
    const ImVec2 ts = ImGui::CalcTextSize(text);
    const ImVec2 pad(8 * S(), 3 * S());
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + ts.x + pad.x * 2, p.y + ts.y + pad.y * 2), U32(color, 0.12f), 6 * S());
    dl->AddText(ImVec2(p.x + pad.x, CapsY(g_fonts.semibold, g_fonts.base * 0.68f, p.y + pad.y + ts.y * 0.5f)), U32(color), text);
    ImGui::Dummy(ImVec2(ts.x + pad.x * 2, ts.y + pad.y * 2));
    ImGui::PopFont();
}

// Transparent outlined button with a faint white fill on hover.
bool GhostButton(const char* label, ImVec2 padding)
{
    // The watch's square style (2026-12-20): a dark box, a pale outline, and a solid shadow down-right that turns
    // periwinkle and steps out while pointed at.
    const ImVec2 size(ImGui::CalcTextSize(label, nullptr, true).x + padding.x * S() * 2, ImGui::GetTextLineHeight() + padding.y * S() * 2);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool hot = ImGui::IsMouseHoveringRect(p, ImVec2(p.x + size.x, p.y + size.y)) && !(ImGui::GetItemFlags() & ImGuiItemFlags_Disabled);
    const float off = (hot ? 5.0f : 3.5f) * S();
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x + off, p.y + off), ImVec2(p.x + size.x + off, p.y + size.y + off),
        ImGui::GetColorU32(hot ? col::Accent2 : kSquareShadow), kSquareR * S());
    ImGui::PushStyleColor(ImGuiCol_Button, kSquareFill);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kSquareHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.29f, 0.26f, 0.42f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, col::Pale);
    ImGui::PushStyleColor(ImGuiCol_Text, col::Text);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, std::max(2.0f, 2.0f * S()));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(padding.x * S(), padding.y * S()));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, kSquareR * S());
    const bool clicked = PillButton(label);
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(5);
    return clicked;
}

// A page's title row: the name, big; a dim note beside it ("2 changed", "on your wrist"); and
// pill buttons at the right edge, in order. Returns the index of the button clicked, or -1.
PillRow g_pillRow;

int PageTitleRow(const char* title, const char* sub, float width, std::initializer_list<std::pair<const char*, bool>> buttons)
{
    if (g_pillRow.y >= 0) { // the tab's pills say the page's name: its note and buttons go on their row instead
        const PillRow row = g_pillRow;
        g_pillRow.y = -1;
        const ImVec2 after = ImGui::GetCursorPos();
        const float subSize = g_fonts.base * 0.9f;
        const float gap = 14 * S();
        ImGui::PushFont(g_fonts.semibold, g_fonts.base);
        float total = 0;
        for (const auto& b : buttons)
            total += ImGui::CalcTextSize(b.first).x + 2 * 18 * S() + (total > 0 ? gap : 0);
        const float bh = ImGui::GetTextLineHeight() + 16 * S();
        ImGui::PopFont();
        if (sub && *sub) { // (cut short with "..." where it would reach the buttons)
            const float room = width - total - gap - (row.endX + 10 * S());
            std::string s = sub;
            auto wide = [&](const std::string& t) { return g_fonts.regular->CalcTextSizeA(subSize, FLT_MAX, 0, t.c_str()).x; };
            if (wide(s) > room) {
                while (!s.empty() && wide(s + "...") > room)
                    s.pop_back();
                while (!s.empty() && (s.back() == ' ' || (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80 || static_cast<unsigned char>(s.back()) >= 0xC0))
                    s.pop_back(); // (not half a character, nor a trailing space)
                s += "...";
            }
            if (room > 40 * S()) {
                ImGui::SetCursorPos(ImVec2(row.endX + 10 * S(), row.y + (row.h - LineHeightOf(g_fonts.regular, subSize)) * 0.5f));
                Text(g_fonts.regular, subSize, col::Dim, s.c_str());
            }
        }
        int clicked = -1, i = 0;
        float x = width - total;
        for (const auto& b : buttons) {
            ImGui::PushFont(g_fonts.semibold, g_fonts.base);
            const float bw = ImGui::CalcTextSize(b.first).x + 2 * 18 * S();
            ImGui::PopFont();
            ImGui::SetCursorPos(ImVec2(x, row.y + (row.h - bh) * 0.5f));
            ImGui::BeginDisabled(!b.second);
            if (GhostButton(b.first, ImVec2(18, 8)))
                clicked = i;
            ImGui::EndDisabled();
            x += bw + gap;
            ++i;
        }
        ImGui::SetCursorPos(after);
        ImGui::Dummy(ImVec2(0, 0));
        return clicked;
    }
    const float y = ImGui::GetCursorPosY();
    const float titleSize = g_fonts.base * 1.6f, subSize = g_fonts.base * 0.9f;
    Text(g_fonts.bold, titleSize, col::Text, title);
    if (sub && *sub) {
        ImGui::SameLine(0, 16 * S());
        ImGui::SetCursorPosY(y + (LineHeightOf(g_fonts.bold, titleSize) - LineHeightOf(g_fonts.regular, subSize)) * 0.5f);
        Text(g_fonts.regular, subSize, col::Dim, sub);
    }
    const float gap = 14 * S();
    float total = 0;
    ImGui::PushFont(g_fonts.semibold, g_fonts.base);
    for (const auto& b : buttons)
        total += ImGui::CalcTextSize(b.first).x + 2 * 18 * S() + (total > 0 ? gap : 0);
    ImGui::PopFont();
    int clicked = -1, i = 0;
    float x = width - total;
    for (const auto& b : buttons) {
        ImGui::PushFont(g_fonts.semibold, g_fonts.base);
        const float bw = ImGui::CalcTextSize(b.first).x + 2 * 18 * S();
        ImGui::PopFont();
        ImGui::SameLine(x);
        ImGui::SetCursorPosY(y);
        ImGui::BeginDisabled(!b.second);
        if (GhostButton(b.first, ImVec2(18, 8)))
            clicked = i;
        ImGui::EndDisabled();
        x += bw + gap;
        ++i;
    }
    ImGui::Dummy(ImVec2(0, 4 * S()));
    return clicked;
}

// The one main action on a page: pink pill, dark text, periwinkle offset shadow.
bool PrimaryButton(const char* label, ImVec2 padding)
{
    const float off = 3.5f * S();
    ImGui::PushFont(g_fonts.semibold, ImGui::GetFontSize());
    const ImVec2 size(ImGui::CalcTextSize(label).x + padding.x * S() * 2, ImGui::GetTextLineHeight() + padding.y * S() * 2);
    ImGui::PopFont();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x + off, p.y + off), ImVec2(p.x + size.x + off, p.y + size.y + off), ImGui::GetColorU32(col::Accent2), kSquareR * S());
    ImGui::PushStyleColor(ImGuiCol_Button, col::Accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.0f, 0.36f, 0.58f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(1.0f, 0.45f, 0.65f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, col::Ink);
    ImGui::PushStyleColor(ImGuiCol_Text, col::Ink);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, std::max(1.5f, 1.5f * S()));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(padding.x * S(), padding.y * S()));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, kSquareR * S());
    ImGui::PushFont(g_fonts.semibold, ImGui::GetFontSize());
    const bool clicked = PillButton(label);
    ImGui::PopFont();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(5);
    return clicked;
}

// Begins a rounded, faintly outlined card; content goes inside, then EndCard().
static std::vector<bool> g_cardBoxed; // per open card: a box (BeginBox) or a flat row (BeginCard)

void BeginCard(const char* id, float width, float height)
{
    // Flat rows, not boxes: a hairline above, no fill, no outline.
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine(p, ImVec2(p.x + width, p.y), U32(col::Line), 1.0f);
    }
    g_cardBoxed.push_back(false);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, col::Card);
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8 * S(), 16 * S()));
    ImGui::BeginChild(id, ImVec2(width, height),
        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding | (height <= 0 ? ImGuiChildFlags_AutoResizeY : 0),
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse); // the wheel scrolls the page, not a card that overflows by a pixel
}
// A section's card in the watch's square style: a dark box, a soft outline and a solid shadow down-right (presets,
// checks, the Home page's cards). The setting rows stay flat (BeginCard), so a page isn't a stack of boxes.
void BeginBox(const char* id, float width, float height)
{
    g_cardBoxed.push_back(true);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0)); // (the box is drawn under it in EndCard)
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24 * S(), 20 * S()));
    ImGui::BeginChild(id, ImVec2(width - 7 * S(), height),
        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding | (height <= 0 ? ImGuiChildFlags_AutoResizeY : 0),
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
}

void EndCard()
{
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    const bool boxed = !g_cardBoxed.empty() && g_cardBoxed.back();
    if (!g_cardBoxed.empty())
        g_cardBoxed.pop_back();
    if (boxed) { // under the card's own window, which draws after this one
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        const float r = 16 * S(), off = 6 * S();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(ImVec2(a.x + off, a.y + off), ImVec2(b.x + off, b.y + off), U32(kSquareShadow), r);
        dl->AddRectFilled(a, b, U32(ImVec4(0.067f, 0.055f, 0.118f, 1.0f)), r);
        dl->AddRect(a, b, U32(ImVec4(0.42f, 0.4f, 0.58f, 1.0f)), r, 0, 2.5f * S());
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y + 12 * S()); // (room for the shadow)
        ImGui::Dummy(ImVec2(0, 0)); // (ImGui wants an item after moving the cursor)
    }
}

// The small caps label at the top of a card. The first content always starts the same distance below it,
// whatever that content is (ImGui's item spacing otherwise makes the gap depend on what follows).
constexpr float kCardLabelBlock = 31.0f;
void CardLabel(const char* text, const ImVec4& color)
{
    const float y = ImGui::GetCursorPosY();
    Text(g_fonts.semibold, g_fonts.base * 0.72f, color, text);
    ImGui::SetCursorPosY(y + kCardLabelBlock * S());
}

constexpr float kStatH = 150;

void BeginTile(const char* id, float width, float height, ImVec2 padding)
{
    ImGui::PushStyleColor(ImGuiCol_ChildBg, col::Tile);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 20 * S());
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padding.x * S(), padding.y * S()));
    ImGui::BeginChild(id, ImVec2(width, height), ImGuiChildFlags_AlwaysUseWindowPadding | (height <= 0 ? ImGuiChildFlags_AutoResizeY : 0),
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
}
void EndTile()
{
    ImGui::EndChild();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor();
}

void TagPill(ImDrawList* dl, ImVec2 topRight, const char* text, const ImVec4& color)
{
    ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.72f);
    const ImVec2 ts = ImGui::CalcTextSize(text);
    const ImVec2 pad(12 * S(), 4 * S());
    const ImVec2 a(topRight.x - ts.x - pad.x * 2, topRight.y), b(topRight.x, topRight.y + ts.y + pad.y * 2);
    dl->AddRectFilled(a, b, U32(color, 0.14f), (b.y - a.y) * 0.5f);
    dl->AddText(ImVec2(a.x + pad.x, CapsY(g_fonts.semibold, g_fonts.base * 0.72f, (a.y + b.y) * 0.5f)), U32(color), text);
    ImGui::PopFont();
}

// Recent values as chunky bars (newest at the right), one stats update each (about half a
// second), so the newest bar follows the number; ten quads, cheaper than a line.
static void BarHistory(ImDrawList* dl, const std::vector<float>& v, ImVec2 a, ImVec2 b, const ImVec4& color)
{
    constexpr int kBars = 10;
    constexpr size_t per = 1;
    float bars[kBars];
    int n = 0; // bars filled, from the right
    for (; n < kBars; ++n) {
        const size_t used = static_cast<size_t>(n) * per;
        if (used >= v.size())
            break;
        const size_t end = v.size() - used, begin = end > per ? end - per : 0;
        float sum = 0;
        for (size_t i = begin; i < end; ++i)
            sum += v[i];
        bars[kBars - 1 - n] = sum / static_cast<float>(end - begin);
    }
    if (n == 0)
        return;
    float lo = FLT_MAX, hi = 0;
    for (int i = kBars - n; i < kBars; ++i)
        lo = std::min(lo, bars[i]), hi = std::max(hi, bars[i]);
    const float span = std::max({ hi - lo, hi * 0.2f, 0.5f });
    lo = std::max(0.0f, (hi + lo) * 0.5f - span * 0.65f);
    hi = lo + span * 1.3f;
    const float gap = 5 * S(), w = std::min(11 * S(), ((b.x - a.x) - gap * (kBars - 1)) / kBars);
    for (int i = kBars - n; i < kBars; ++i) {
        const float x1 = b.x - (kBars - 1 - i) * (w + gap), x0 = x1 - w;
        const float frac = 0.25f + 0.75f * std::clamp((bars[i] - lo) / (hi - lo), 0.0f, 1.0f);
        dl->AddRectFilled(ImVec2(x0, b.y - (b.y - a.y) * frac), ImVec2(x1, b.y), U32(color), 4 * S(), ImDrawFlags_RoundCornersTop);
    }
}

// One live number on a filled tile: label (and an optional status tag) on top, the big
// number in the card's color, bar history at the bottom right.
void StatCard(const char* id, const char* label, const char* value, const char* unit, const ImVec4& accent, float width,
    const std::vector<float>* history, const char* tag, const ImVec4* tagColor)
{
    const float h = kStatH * S();
    BeginTile(id, width, h);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    const bool idle = accent.x == col::Line.x && accent.y == col::Line.y && accent.z == col::Line.z; // nothing to show yet
    Text(g_fonts.semibold, g_fonts.base * 0.72f, col::Dim, label);
    if (tag && *tag)
        TagPill(dl, ImVec2(wp.x + width - 22 * S(), wp.y + 16 * S()), tag, tagColor ? *tagColor : accent);
    ImGui::Dummy(ImVec2(0, 2 * S()));
    const float bigSize = g_fonts.base * 2.9f, unitSize = g_fonts.base * 1.0f;
    ImGui::PushFont(g_fonts.bold, bigSize);
    ImGui::PushStyleColor(ImGuiCol_Text, idle ? col::Dim : accent);
    ImGui::TextUnformatted(value);
    ImGui::PopStyleColor();
    ImGui::PopFont();
    float textRight = ImGui::GetItemRectMax().x;
    if (unit && *unit) {
        // On the big number's baseline.
        const float bigH = LineHeightOf(g_fonts.bold, bigSize), unitH = LineHeightOf(g_fonts.semibold, unitSize);
        ImGui::SameLine(0, 8 * S());
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (bigH - unitH) * 0.8f);
        Text(g_fonts.semibold, unitSize, col::Dim, unit);
        textRight = ImGui::GetItemRectMax().x;
    }
    const float barsLeft = std::max(textRight + 24 * S(), wp.x + width * 0.5f), barsRight = wp.x + width - 24 * S();
    const float barsBottom = wp.y + h - 20 * S(), barsTop = barsBottom - h * 0.47f;
    if (history && barsRight - barsLeft > 40 * S())
        BarHistory(dl, *history, ImVec2(barsLeft, barsTop), ImVec2(barsRight, barsBottom), idle ? col::Track : accent);
    EndTile();
}

// Two status lights on one tile, e.g. Game sound / Mic: a row each with a dot, the name and a
// plain-word state on the right.
void DualCard(const char* id, const char* label, const char* a, bool aOn, const char* b, bool bOn, const char* onWord,
    const char* offWord, float width)
{
    const float h = kStatH * S();
    BeginTile(id, width, h);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    Text(g_fonts.semibold, g_fonts.base * 0.72f, col::Dim, label);

    const float left = ImGui::GetCursorScreenPos().x;
    const float right = wp.x + width - 26 * S();
    const float top = ImGui::GetItemRectMax().y + 6 * S();
    const float bottom = wp.y + h - 14 * S();
    const float rowH = (bottom - top) / 2;
    for (int i = 0; i < 2; ++i) {
        const bool on = i == 0 ? aOn : bOn;
        const float cy = top + rowH * (i + 0.5f);
        const ImVec4 c = on ? col::Good : col::Dim;
        const float dot = 5 * S();
        if (on)
            dl->AddCircleFilled(ImVec2(left + dot, cy), dot * 2.2f, U32(c, 0.18f), 20);
        dl->AddCircleFilled(ImVec2(left + dot, cy), dot, U32(c), 16);
        ImGui::PushFont(g_fonts.semibold, g_fonts.base);
        const float th = ImGui::GetTextLineHeight();
        dl->AddText(ImVec2(left + dot * 2 + 12 * S(), cy - th * 0.5f), U32(on ? col::Text : col::Dim), i == 0 ? a : b);
        ImGui::PopFont();
        ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.9f);
        const char* word = on ? onWord : offWord;
        const ImVec2 ws = ImGui::CalcTextSize(word);
        dl->AddText(ImVec2(right - ws.x, cy - ws.y * 0.5f), U32(c), word);
        ImGui::PopFont();
        if (i == 0) // hairline between the rows
            dl->AddLine(ImVec2(left, top + rowH), ImVec2(right, top + rowH), U32(ImVec4(1, 1, 1, 0.06f)), 1.0f);
    }
    EndTile();
}

// Hover hint with proper padding (the panel's global window padding is zero for layout,
// and ImGui tooltips would inherit that and hug their text).
void Hint(const char* text)
{
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14 * S(), 9 * S()));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 8 * S());
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.10f, 0.11f, 0.15f, 0.98f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1, 1, 1, 0.12f));
    ImGui::SetTooltip("%s", text);
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
}
// Small circular-arrow button. Returns true when clicked.
bool ResetButton(const char* id)
{
    const float size = 26 * S();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(size, size));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 c(p.x + size * 0.5f, p.y + size * 0.5f);
    if (hovered)
        dl->AddCircleFilled(c, size * 0.5f, U32(col::Accent, 0.14f), 24);
    const ImU32 color = hovered ? U32(col::Accent) : U32(col::Dim);
    const float r = size * 0.27f, a0 = -0.6f, a1 = 4.4f;
    dl->PathArcTo(c, r, a0, a1, 18);
    dl->PathStroke(color, 0, 1.8f * S());
    // Arrowhead at the arc's start, pointing along the direction of travel.
    const ImVec2 tip(c.x + std::cos(a0) * r, c.y + std::sin(a0) * r);
    const ImVec2 dir(std::sin(a0), -std::cos(a0)); // tangent, against the arc's sweep
    const ImVec2 nrm(std::cos(a0), std::sin(a0));
    const float h = 4.5f * S();
    dl->AddTriangleFilled(ImVec2(tip.x + dir.x * h, tip.y + dir.y * h), ImVec2(tip.x + nrm.x * h, tip.y + nrm.y * h),
        ImVec2(tip.x - nrm.x * h, tip.y - nrm.y * h), color);
    if (hovered)
        Hint("Reset to default");
    return clicked;
}

// One horizontal level meter from -60 to 0 dBFS: zones, a gradient fill to the RMS level,
// a bright line at the peak and a magenta tick that holds the recent highest peak.
static void LevelMeter(const char* label, float rmsDb, float peakDb, float holdDb, float width)
{
    constexpr float kFloor = -60.0f;
    auto x01 = [](float db) { return std::clamp((db - kFloor) / -kFloor, 0.0f, 1.0f); };
    Text(g_fonts.semibold, g_fonts.base * 0.9f, col::Text, label);
    char v[32];
    if (peakDb <= kFloor)
        snprintf(v, sizeof(v), "silent");
    else
        snprintf(v, sizeof(v), "%.0f dB", peakDb);
    ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.9f);
    const float vw = ImGui::CalcTextSize(v).x;
    ImGui::PopFont();
    ImGui::SameLine(ImGui::GetCursorPosX() + width - vw);
    Text(g_fonts.semibold, g_fonts.base * 0.9f, peakDb > -1.0f ? col::Bad : peakDb <= kFloor ? col::Dim : col::Good, v);

    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = 14 * S();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // Track, tinted where it gets loud.
    dl->AddRectFilled(p, ImVec2(p.x + width, p.y + h), U32(ImVec4(0.14f, 0.16f, 0.20f, 1)), h * 0.5f);
    const float yellow = p.x + width * x01(-18.0f), red = p.x + width * x01(-6.0f);
    dl->AddRectFilled(ImVec2(yellow, p.y), ImVec2(red, p.y + h), U32(col::Warn, 0.08f));
    dl->AddRectFilled(ImVec2(red, p.y), ImVec2(p.x + width - h * 0.5f, p.y + h), U32(col::Bad, 0.10f));
    // Fill: Good (green) up to -30 dB, then through Warn to Bad as it gets louder.
    const float fill = width * x01(rmsDb);
    if (fill > 1.0f) {
        const ImVec4 stops[4] = { col::Good, col::Good, col::Warn, col::Bad };
        const float at[4] = { 0.0f, x01(-30.0f), x01(-12.0f), 1.0f };
        float x = p.x;
        for (int i = 0; i < 3 && x < p.x + fill; ++i) {
            const float segEnd = std::min(p.x + width * at[i + 1], p.x + fill);
            const float t0 = (x - p.x) / width, t1 = (segEnd - p.x) / width;
            auto mixAt = [&](float t) { return Mix(stops[i], stops[i + 1], (t - at[i]) / std::max(at[i + 1] - at[i], 1e-3f)); };
            if (i == 0)
                dl->AddCircleFilled(ImVec2(p.x + h * 0.5f, p.y + h * 0.5f), h * 0.5f, U32(stops[0]), 16);
            const float left = i == 0 ? p.x + std::min(h * 0.5f, fill) : x;
            if (segEnd > left)
                dl->AddRectFilledMultiColor(ImVec2(left, p.y), ImVec2(segEnd, p.y + h), U32(mixAt(t0)), U32(mixAt(t1)),
                    U32(mixAt(t1)), U32(mixAt(t0)));
            x = segEnd;
        }
    }
    // dB ticks every 12 dB.
    for (float db = -48.0f; db < 0.0f; db += 12.0f) {
        const float tx = p.x + width * x01(db);
        dl->AddLine(ImVec2(tx, p.y + h + 3 * S()), ImVec2(tx, p.y + h + 7 * S()), U32(col::Dim, 0.6f), 1.0f);
    }
    if (peakDb > kFloor) {
        const float px = p.x + width * x01(peakDb);
        dl->AddRectFilled(ImVec2(px - 1.5f * S(), p.y - 2 * S()), ImVec2(px + 1.5f * S(), p.y + h + 2 * S()), U32(col::Text, 0.9f));
    }
    if (holdDb > kFloor) {
        const float hx = p.x + width * x01(holdDb);
        dl->AddRectFilled(ImVec2(hx - 1.5f * S(), p.y - 4 * S()), ImVec2(hx + 1.5f * S(), p.y + h + 4 * S()), U32(col::Accent2));
    }
    ImGui::Dummy(ImVec2(width, h + 12 * S()));
}

// The Audio page's live meters: what others hear from you, and what the game sends.
void LevelsCard(DriverLink& link, Ui& ui, float width)
{
    const float dt = std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.25f);
    const char* keys[2][2] = { { "micRms", "micPeak" }, { "gameRms", "gamePeak" } };
    for (int i = 0; i < 2; ++i) {
        const float rms = link.Level(keys[i][0]), peak = link.Level(keys[i][1]);
        // Fast rise, falls ~24 dB a second, like a hardware meter.
        ui.meterRms[i] = std::max(rms, ui.meterRms[i] - 24.0f * dt);
        ui.meterPeak[i] = std::max(peak, ui.meterPeak[i] - 30.0f * dt);
        ui.holdAge[i] += dt;
        if (peak >= ui.peakHold[i] || ui.holdAge[i] > 1.5f) {
            ui.peakHold[i] = peak;
            ui.holdAge[i] = 0.0f;
        }
    }
    ui.talkPeak = std::max(link.Level("micPeak"), ui.talkPeak - 2.0f * dt); // remembers your last few sentences

    BeginBox("levels", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    CardLabel("LIVE LEVELS");
    LevelMeter("Your mic (what others hear)", ui.meterRms[0], ui.meterPeak[0], ui.peakHold[0], inner);
    // A plain-words verdict on the mic, from your recent loudest moments.
    const char* hint;
    ImVec4 hc;
    if (ui.talkPeak <= -60.0f) {
        hint = "No sound from your mic yet. Say something!";
        hc = col::Dim;
    } else if (ui.talkPeak > -1.0f) {
        hint = "Clipping: you're distorting. Lower the gain below.";
        hc = col::Bad;
    } else if (ui.talkPeak < -24.0f) {
        hint = "Quiet: if people struggle to hear you, raise the gain below.";
        hc = col::Warn;
    } else {
        hint = "Good level while talking.";
        hc = col::Good;
    }
    Text(g_fonts.regular, g_fonts.base * 0.85f, hc, hint);
    ImGui::Dummy(ImVec2(0, 10 * S()));
    LevelMeter("Game sound (to the headset)", ui.meterRms[1], ui.meterPeak[1], ui.peakHold[1], inner);
    EndCard();
}

// A small clickable usage chip: label, value, and a thin fill bar along the bottom.
bool ResourceChip(const char* label, const char* value, float fill, ImVec2 size)
{
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushID(label);
    const bool clicked = ImGui::InvisibleButton("chip", size);
    const bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = 10 * S();
    dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), hovered ? U32(col::CardHover) : U32(col::Card), r);
    dl->AddRect(p, ImVec2(p.x + size.x, p.y + size.y), U32(hovered ? col::Accent : ImVec4(1, 1, 1, 0.08f), hovered ? 0.6f : 1.0f), r, 0, 1.0f);
    const ImVec4 c = fill > 0.9f ? col::Bad : fill > 0.75f ? col::Warn : col::Accent;
    const float barY = p.y + size.y - 5 * S();
    dl->AddRectFilled(ImVec2(p.x + 12 * S(), barY), ImVec2(p.x + size.x - 12 * S(), barY + 2 * S()), U32(ImVec4(1, 1, 1, 0.08f)));
    dl->AddRectFilled(ImVec2(p.x + 12 * S(), barY), ImVec2(p.x + 12 * S() + (size.x - 24 * S()) * fill, barY + 2 * S()), U32(c));
    ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.68f);
    const ImVec2 ls = ImGui::CalcTextSize(label);
    dl->AddText(ImVec2(p.x + 12 * S(), p.y + (size.y - ls.y) * 0.5f - 2 * S()), U32(col::Dim), label);
    ImGui::PopFont();
    ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.85f);
    const ImVec2 vs = ImGui::CalcTextSize(value);
    dl->AddText(ImVec2(p.x + 12 * S() + ls.x + 12 * S(), p.y + (size.y - vs.y) * 0.5f - 2 * S()), U32(col::Text), value);
    ImGui::PopFont();
    if (hovered)
        Hint("Show what's using it");
    return clicked;
}

// The section pills under the title: an icon (0 camera, 1 microphone), the name, and a lime dot when
// that gadget is on. Returns true when pressed.
bool SectionPill(const char* label, int icon, bool selected, bool lit, const char* pageIcon)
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
    const float r = kSquareR * S();
    if (selected) { // filled pale on a periwinkle shadow (the watch's filled boxes)
        dl->AddRectFilled(ImVec2(p.x + 4 * S(), p.y + 4 * S()), ImVec2(p.x + w + 4 * S(), p.y + h + 4 * S()), U32(col::Accent2), r);
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), U32(col::Pale), r);
    } else {
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), U32(hovered ? kSquareHover : kSquareFill), r);
        dl->AddRect(p, ImVec2(p.x + w, p.y + h), U32(hovered ? col::Dim : col::Line), r, 0, 2 * S());
    }
    const ImU32 ink = selected ? U32(col::Ink) : U32(hovered ? col::Text : col::Dim);
    const ImVec2 c(p.x + padL + iconS * 0.5f, p.y + h * 0.5f);
    const float u = iconS / 24.0f, th = 2.2f * u;
    auto P = [&](float x, float y) { return ImVec2(c.x + (x - 12) * u, c.y + (y - 12) * u); };
    if (pageIcon) { // a page's own icon (the settings tabs' sub-pages)
        DrawPageIcon(dl, pageIcon, c, iconS, ink);
    } else if (icon == 0) { // camera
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

// Sub-tabs under a page title: pills, the open one pale with dark text. Left-aligned at the cursor.
void SubTabs(std::initializer_list<const char*> labels, int* selected)
{
    ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.95f);
    const float padX = 20 * S(), h = ImGui::GetTextLineHeight() + 14 * S();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 start = ImGui::GetCursorScreenPos();
    float total = 4 * S();
    for (const char* l : labels)
        total += ImGui::CalcTextSize(l).x + padX * 2;
    dl->AddRectFilled(start, ImVec2(start.x + total, start.y + h + 4 * S()), U32(ImVec4(0.086f, 0.071f, 0.122f, 1)), (h + 4 * S()) * 0.5f);
    dl->AddRect(start, ImVec2(start.x + total, start.y + h + 4 * S()), U32(col::Track), (h + 4 * S()) * 0.5f, 0, std::max(1.5f, 1.5f * S()));
    float x = start.x + 2 * S();
    int i = 0;
    for (const char* l : labels) {
        const float w = ImGui::CalcTextSize(l).x + padX * 2;
        ImGui::SetCursorScreenPos(ImVec2(x, start.y + 2 * S()));
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("subtab", ImVec2(w, h)))
            *selected = i;
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        const bool on = *selected == i;
        if (on)
            dl->AddRectFilled(ImVec2(x, start.y + 2 * S()), ImVec2(x + w, start.y + 2 * S() + h), U32(col::Pale), h * 0.5f);
        else if (hovered)
            dl->AddRectFilled(ImVec2(x, start.y + 2 * S()), ImVec2(x + w, start.y + 2 * S() + h), U32(ImVec4(1, 1, 1, 0.06f)), h * 0.5f);
        dl->AddText(ImVec2(x + padX, CapsY(g_fonts.semibold, g_fonts.base * 0.95f, start.y + 2 * S() + h * 0.5f)), on ? U32(col::Ink) : U32(hovered ? col::Text : col::Dim), l);
        x += w;
        ++i;
    }
    ImGui::SetCursorScreenPos(ImVec2(start.x, start.y + h + 4 * S()));
    ImGui::Dummy(ImVec2(total, 0));
    ImGui::PopFont();
}

// A setting's help, brief: its first sentence, the rest behind "More" (asked 2026-12-20: explain each setting under it
// without a wall of text). Wraps at local x `wrapX`; `id` keeps each row's More open on its own.
void BriefHelp(const char* id, const char* text, float wrapX, float size)
{
    static std::map<std::string, bool> open;
    if (!text || !*text)
        return;
    if (size <= 0)
        size = g_fonts.base * 0.88f;
    const std::string all = text;
    const size_t stop = all.find(". ");
    const bool longer = stop != std::string::npos;
    bool& isOpen = open[id];
    const std::string shown = longer && !isOpen ? all.substr(0, stop + 1) : all;
    const float textW = wrapX - ImGui::GetCursorPosX();
    ImGui::PushTextWrapPos(wrapX);
    Text(g_fonts.regular, size, col::Dim, shown.c_str());
    ImGui::PopTextWrapPos();
    if (!longer)
        return;
    const ImVec2 ts = g_fonts.regular->CalcTextSizeA(size, FLT_MAX, textW, shown.c_str());
    const bool wrapped = ts.y > LineHeightOf(g_fonts.regular, size) * 1.5f;
    if (!wrapped && ts.x + 60 * S() < textW)
        ImGui::SameLine(0, 10 * S()); // on the same line, after the text
    const char* label = isOpen ? "Less" : "More";
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const ImVec2 ls = g_fonts.semibold->CalcTextSizeA(size, FLT_MAX, 0, label);
    ImGui::PushID(id);
    if (ImGui::InvisibleButton("##more", ImVec2(ls.x + 8 * S(), ls.y)))
        isOpen = !isOpen;
    ImGui::PopID();
    ImGui::GetWindowDrawList()->AddText(g_fonts.semibold, size, at, U32(ImGui::IsItemHovered() ? col::Text : col::Accent2), label);
}

// A slider value in words, shown beside the number ("1.30" means little; "brighter shadows" does). Empty: none.
const char* ValueWords(const std::string& key, float v)
{
    auto pick = [&](std::initializer_list<std::pair<float, const char*>> steps, const char* last) {
        for (const auto& [below, words] : steps)
            if (v < below)
                return words;
        return last;
    };
    if (key == "bitrateMbps") return pick({ { 60.0f, "light on Wi-Fi" }, { 110.0f, "balanced" }, { 170.0f, "sharp" } }, "sharpest");
    if (key == "sharpening") return pick({ { 0.01f, "off" }, { 0.15f, "subtle" }, { 0.36f, "crisp" }, { 0.6f, "strong" } }, "very strong, grainy");
    if (key == "foveationDensity") return pick({ { 1.15f, "even" }, { 1.36f, "normal" }, { 1.6f, "sharp center" } }, "very sharp center");
    if (key == "foveationCenterSize") return pick({ { 0.42f, "small" }, { 0.58f, "medium" } }, "large");
    if (key == "gamma") return pick({ { 0.9f, "darker shadows" }, { 1.05f, "as made" }, { 1.4f, "brighter shadows" } }, "much brighter shadows");
    if (key == "brightness") return pick({ { -0.03f, "darker" }, { 0.031f, "normal" } }, "brighter");
    if (key == "contrast") return pick({ { 0.95f, "flatter" }, { 1.051f, "normal" } }, "punchier");
    if (key == "saturation") return pick({ { 0.05f, "black and white" }, { 0.9f, "muted" }, { 1.11f, "natural" }, { 1.4f, "vivid" } }, "very vivid");
    if (key == "micGainDb") return pick({ { -3.0f, "quieter" }, { 3.01f, "as recorded" }, { 12.0f, "louder" } }, "much louder");
    if (key == "gameVolume") return pick({ { 60.0f, "quiet" }, { 111.0f, "normal" } }, "boosted");
    if (key == "hapticStrength") return pick({ { 0.05f, "off" }, { 1.2f, "light" }, { 2.0f, "normal" } }, "strong");
    if (key == "hapticMinMs") return pick({ { 1.0f, "as games send" }, { 20.0f, "short" } }, "long");
    if (key == "followDistanceDeg") return pick({ { 5.0f, "follows quickly" }, { 11.0f, "normal" } }, "follows lazily");
    if (key == "encoderPreset") return pick({ { 1.5f, "fastest" }, { 4.5f, "balanced" } }, "best looking, slower");
    if (key.rfind("controller", 0) == 0) return std::fabs(v) < 0.05f ? "as is" : "";
    return "";
}

} // namespace panel
