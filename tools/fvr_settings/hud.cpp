// The wrist display and the watch's cards: add-on lines, the watch face, the performance card.

#include "panel.h"

namespace panel {

static ImVec4 HudColor(uint32_t rgb)
{
    if (!rgb)
        return col::Text;
    return ImVec4(((rgb >> 16) & 255) / 255.0f, ((rgb >> 8) & 255) / 255.0f, (rgb & 255) / 255.0f, 1.0f);
}

// Where add-on buttons being drawn right now are recorded (pressing them needs to know where
// they are): the surface (0 the wrist display, 1 the add-on panel card) and its origin in
// ImGui's display. ui null: only drawn (the Add-ons page preview).
struct ButtonSink
{
    Ui* ui = nullptr;
    int surface = 0;
    ImVec2 origin{};
    addons::Addon* addon = nullptr;
} g_buttonSink;

// What the wrist display shows: each enabled add-on's lines, or a sample while previewing.
static HudGroups WristContent(const Ui& ui)
{
    HudGroups groups;
    if (ui.addons)
        for (const auto& a : ui.addons->List())
            if (a->enabled && !a->hud.empty())
                groups.push_back({ a.get(), &a->hud });
    static const std::vector<addons::HudLine> sample = { { "WRIST DISPLAY", 0.75f, 0, "label" }, { "12:34", 2.6f, 0 },
        { "Adjust it on the Add-ons page", 0.8f, 0x9AA3B5 } };
    static const std::vector<addons::HudLine> grabHint = { { "WRIST DISPLAY", 0.75f, 0, "label" }, { "12:34", 2.6f, 0 },
        { "Grip it with your other hand to move it", 0.8f, 0x9AA3B5 } };
    if (groups.empty() && ui.wrist.preview && !ui.wrist.watch) // the sample: with the grab hint while it can be grabbed
        groups.push_back({ nullptr, ui.wristAdjusting ? &grabHint : &sample });
    return groups;
}

// Text with extra space between the letters (the small all-caps labels).
static float SpacedTextWidth(ImFont* font, float px, const std::string& text, float spacing)
{
    float w = 0;
    for (const char* c = text.c_str(); *c;) {
        const char* next = c + 1;
        while (*next && (static_cast<unsigned char>(*next) & 0xC0) == 0x80)
            ++next; // whole UTF-8 characters
        w += font->CalcTextSizeA(px, FLT_MAX, 0.0f, c, next).x + spacing;
        c = next;
    }
    return text.empty() ? 0 : w - spacing;
}

static void AddSpacedText(ImDrawList* dl, ImFont* font, float px, ImVec2 p, ImU32 color, const std::string& text, float spacing)
{
    for (const char* c = text.c_str(); *c;) {
        const char* next = c + 1;
        while (*next && (static_cast<unsigned char>(*next) & 0xC0) == 0x80)
            ++next;
        dl->AddText(font, px, p, color, c, next);
        p.x += font->CalcTextSizeA(px, FLT_MAX, 0.0f, c, next).x + spacing;
        c = next;
    }
}

static std::string Ellipsize(ImFont* font, float px, const std::string& text, float width);

// One wrist line, centered in `width` at `y`. Returns its height; with `dl` null it only
// measures. The styles are documented in addons/README.md.
static bool g_prevWasButton = false; // set by DrawHudContent: buttons stacked under each other sit closer than under text

static float DrawHudLine(const addons::HudLine& line, ImDrawList* dl, float x, float y, float width, float s)
{
    const float px = 30.0f * line.size * s;
    const ImVec4 color = HudColor(line.color);
    if (line.style == "button") {
        // A pill button; pressing it (pointer + trigger) calls the add-on's on_button(id).
        const ImVec2 ts = g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, line.text.c_str());
        const float padX = 22 * s, padY = 7 * s, w = ts.x + 2 * padX, h = ts.y + 2 * padY;
        const float above = (g_prevWasButton ? 4 : 12) * s; // room from the text above it (less under another button)
        const ImVec2 a(x + (width - w) * 0.5f, y + above), b(a.x + w, a.y + h);
        if (dl) {
            int index = -1;
            if (Ui* ui = g_buttonSink.ui; ui && g_buttonSink.addon) {
                index = static_cast<int>(ui->addonButtons.size());
                ui->addonButtons.push_back({ g_buttonSink.surface,
                    ImVec4(a.x - g_buttonSink.origin.x, a.y - g_buttonSink.origin.y, b.x - g_buttonSink.origin.x, b.y - g_buttonSink.origin.y),
                    g_buttonSink.addon, line.id });
            }
            const bool hover = index >= 0 && g_buttonSink.ui->AddonButtonLit(index);
            const bool pressed = index >= 0 && g_buttonSink.ui->addonPress == index;
            const ImVec4 c = line.color ? color : col::Accent;
            dl->AddRectFilled(a, b, U32(c, pressed ? 0.4f : hover ? 0.26f : 0.14f), h * 0.5f);
            dl->AddRect(a, b, U32(c, hover || pressed ? 0.95f : 0.5f), h * 0.5f, 0, hover || pressed ? 2.5f : 1.5f);
            dl->AddText(g_fonts.semibold, px, ImVec2(a.x + padX, a.y + padY), U32(c), line.text.c_str());
        }
        return above + h + 4 * s;
    }
    if (line.style == "item") {
        // A list row: an icon dot ("+" green, "-" red, else the symbol), the text, and
        // `right` (e.g. "2m") at the right end.
        const float rowH = px * 1.4f, dotR = px * 0.45f;
        if (dl) {
            const ImVec4 c = line.icon == "+" ? col::Good : line.icon == "-" ? col::Bad : col::Accent;
            float tx = x;
            if (!line.icon.empty()) {
                const ImVec2 dot(x + dotR, y + rowH * 0.5f);
                dl->AddCircleFilled(dot, dotR, U32(c, 0.18f), 20);
                const float arm = dotR * 0.45f;
                if (line.icon == "+" || line.icon == "-") {
                    dl->AddLine(ImVec2(dot.x - arm, dot.y), ImVec2(dot.x + arm, dot.y), U32(c), 2.5f * s);
                    if (line.icon == "+")
                        dl->AddLine(ImVec2(dot.x, dot.y - arm), ImVec2(dot.x, dot.y + arm), U32(c), 2.5f * s);
                } else {
                    const ImVec2 is = g_fonts.semibold->CalcTextSizeA(px * 0.7f, FLT_MAX, 0.0f, line.icon.c_str());
                    dl->AddText(g_fonts.semibold, px * 0.7f, ImVec2(dot.x - is.x * 0.5f, dot.y - is.y * 0.5f), U32(c), line.icon.c_str());
                }
                tx = x + dotR * 2 + 12 * s;
            }
            const float rw = line.right.empty() ? 0 : g_fonts.semibold->CalcTextSizeA(px * 0.85f, FLT_MAX, 0.0f, line.right.c_str()).x;
            const std::string text = Ellipsize(g_fonts.semibold, px, line.text, x + width - tx - rw - 14 * s);
            const ImVec2 ts = g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, "A");
            dl->AddText(g_fonts.semibold, px, ImVec2(tx, y + (rowH - ts.y) * 0.5f), U32(line.color ? color : col::Text), text.c_str());
            if (!line.right.empty())
                dl->AddText(g_fonts.semibold, px * 0.85f, ImVec2(x + width - rw, y + (rowH - ts.y * 0.85f) * 0.5f), U32(col::Dim),
                    line.right.c_str());
        }
        return rowH;
    }
    if (line.style == "label") {
        // SMALL CAPS, spaced out, between two short fading rules.
        std::string upper = line.text;
        for (char& c : upper)
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        const float spacing = px * 0.16f;
        const float tw = SpacedTextWidth(g_fonts.semibold, px, upper, spacing);
        const float th = g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, "A").y;
        if (dl) {
            const ImVec4 c = line.color ? color : col::Dim;
            const float tx = x + (width - tw) * 0.5f, mid = y + th * 0.55f, rule = 34 * s, gap = 14 * s;
            AddSpacedText(dl, g_fonts.semibold, px, ImVec2(tx, y), U32(c), upper, spacing);
            dl->AddRectFilledMultiColor(ImVec2(tx - gap - rule, mid - s), ImVec2(tx - gap, mid + s), U32(c, 0), U32(c, 0.6f), U32(c, 0.6f), U32(c, 0));
            dl->AddRectFilledMultiColor(ImVec2(tx + tw + gap, mid - s), ImVec2(tx + tw + gap + rule, mid + s), U32(c, 0.6f), U32(c, 0), U32(c, 0),
                U32(c, 0.6f));
        }
        return th + 8 * s;
    }
    if (line.style == "badge") {
        // A tinted pill with a dot: for events (helicopter called, you died...).
        const ImVec2 ts = g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, line.text.c_str());
        const float padX = 16 * s, padY = 4 * s, dot = 5 * s * line.size;
        const float w = ts.x + 2 * padX + dot * 2 + 10 * s, h = ts.y + 2 * padY;
        if (dl) {
            const ImVec4 c = line.color ? color : col::Accent;
            const ImVec2 a(x + (width - w) * 0.5f, y + 3 * s), b(a.x + w, a.y + h);
            dl->AddRectFilled(a, b, U32(c, 0.14f), h * 0.5f);
            dl->AddRect(a, b, U32(c, 0.5f), h * 0.5f, 0, 1.5f * s);
            dl->AddCircleFilled(ImVec2(a.x + padX + dot, a.y + h * 0.5f), dot, U32(c));
            dl->AddCircle(ImVec2(a.x + padX + dot, a.y + h * 0.5f), dot + 3 * s, U32(c, 0.3f), 0, 2 * s);
            dl->AddText(g_fonts.semibold, px, ImVec2(a.x + padX + dot * 2 + 10 * s, a.y + padY), U32(c), line.text.c_str());
        }
        return h + 6 * s;
    }
    if (line.style == "chips") {
        // Outlined pills that wrap onto as many rows as needed, each row centered.
        const float padX = 12 * s, padY = 3 * s, gap = 8 * s;
        const std::vector<std::string>& chips = line.chips.empty() ? std::vector<std::string>{ line.text } : line.chips;
        std::vector<std::vector<std::pair<const std::string*, float>>> rows(1);
        float rowW = 0, chipH = 0;
        for (const std::string& chip : chips) {
            const ImVec2 ts = g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, chip.c_str());
            const float w = ts.x + 2 * padX;
            chipH = ts.y + 2 * padY;
            if (!rows.back().empty() && rowW + gap + w > width) {
                rows.emplace_back();
                rowW = 0;
            }
            rowW += (rows.back().empty() ? 0 : gap) + w;
            rows.back().push_back({ &chip, w });
        }
        float cy = y + 4 * s;
        for (const auto& row : rows) {
            float total = 0;
            for (const auto& [chip, w] : row)
                total += w;
            total += gap * (row.size() - 1);
            float cx = x + (width - total) * 0.5f;
            if (dl) {
                const ImVec4 c = line.color ? color : col::Text;
                for (const auto& [chip, w] : row) {
                    dl->AddRectFilled(ImVec2(cx, cy), ImVec2(cx + w, cy + chipH), U32(c, 0.10f), chipH * 0.5f);
                    dl->AddRect(ImVec2(cx, cy), ImVec2(cx + w, cy + chipH), U32(c, 0.45f), chipH * 0.5f, 0, 1.2f * s);
                    dl->AddText(g_fonts.semibold, px, ImVec2(cx + padX, cy + padY), U32(c), chip->c_str());
                    cx += w + gap;
                }
            }
            cy += chipH + gap;
        }
        return cy - gap - y + 4 * s;
    }
    if (line.style == "meter") {
        // "Health 11" then a row of segments: just-gained ones glow, just-lost ones show as ghosts.
        const ImVec2 ts = g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, line.text.c_str());
        const int segments = std::clamp(static_cast<int>(std::lround(std::max(line.max, line.value))), 1, 30);
        const float rowW = std::min(width, 470 * s), gap = 4 * s, barH = 12 * s * line.size;
        const float barX = x + (width - rowW) * 0.5f + ts.x + 16 * s, barW = x + (width + rowW) * 0.5f - barX;
        const float segW = (barW - gap * (segments - 1)) / segments;
        const float h = std::max(ts.y, barH);
        if (dl) {
            const ImVec4 c = line.color ? color : col::Good;
            dl->AddText(g_fonts.semibold, px, ImVec2(x + (width - rowW) * 0.5f, y + (h - ts.y) * 0.5f), U32(c), line.text.c_str());
            const int filled = static_cast<int>(std::lround(line.value));
            const int changed = static_cast<int>(std::lround(std::fabs(line.change)));
            for (int i = 0; i < segments; ++i) {
                const ImVec2 a(barX + i * (segW + gap), y + (h - barH) * 0.5f), b(a.x + segW, a.y + barH);
                const bool on = i < filled;
                const bool gained = line.change > 0 && on && i >= filled - changed;
                const bool lost = line.change < 0 && !on && i < filled + changed;
                if (gained) {
                    dl->AddRectFilled(ImVec2(a.x - 2 * s, a.y - 2 * s), ImVec2(b.x + 2 * s, b.y + 2 * s), U32(col::Good, 0.25f), 4 * s);
                    dl->AddRectFilled(a, b, U32(col::Good), 3 * s);
                } else if (lost) {
                    dl->AddRectFilled(a, b, U32(col::Bad, 0.35f), 3 * s);
                    dl->AddRect(a, b, U32(col::Bad, 0.9f), 3 * s, 0, 1.5f * s);
                } else if (on) {
                    dl->AddRectFilled(a, b, U32(c), 3 * s);
                } else {
                    dl->AddRectFilled(a, b, U32(col::Line), 3 * s);
                }
            }
        }
        return h + 6 * s;
    }
    // Plain text; big lines (the timer) in bold with a soft glow behind.
    const bool big = line.size >= 1.5f;
    ImFont* font = big ? g_fonts.bold : g_fonts.regular;
    const ImVec2 ts = font->CalcTextSizeA(px, FLT_MAX, 0.0f, line.text.c_str());
    if (dl) {
        const ImVec2 at(x + (width - ts.x) * 0.5f, y);
        if (big) {
            // Rings of faint copies: wide and dim outside, a little stronger close in.
            const ImVec4 glow = line.color ? color : col::Accent;
            for (const float r : { 9.0f, 6.0f, 3.0f })
                for (int i = 0; i < 12; ++i) {
                    const float a = 6.2831853f * (i + r * 0.1f) / 12;
                    dl->AddText(font, px, ImVec2(at.x + std::cos(a) * r * s, at.y + std::sin(a) * r * s), U32(glow, 0.018f), line.text.c_str());
                }
        }
        dl->AddText(font, px, at, U32(color), line.text.c_str());
    }
    return big ? ts.y * 0.94f + 4 * s : ts.y;
}

// Groups of wrist lines, stacked and centered in `width`, separated by a short rule.
// Returns the height used; with `dl` null it only measures.
float DrawHudContent(const HudGroups& groups, ImDrawList* dl, ImVec2 p, float width, float scale)
{
    float y = p.y;
    bool first = true;
    for (const auto& [addon, lines] : groups) {
        if (!first) {
            if (dl)
                dl->AddLine(ImVec2(p.x + width * 0.25f, y + 9 * scale), ImVec2(p.x + width * 0.75f, y + 9 * scale), U32(col::Line), 2 * scale);
            y += 18 * scale;
        }
        first = false;
        g_buttonSink.addon = addon;
        g_prevWasButton = false;
        for (const addons::HudLine& line : *lines) {
            y += DrawHudLine(line, dl, p.x, y, width, scale);
            g_prevWasButton = line.style == "button";
        }
    }
    g_buttonSink.addon = nullptr;
    return y - p.y;
}

// One wrist-display card: soft glow, dark glassy body, edge (brighter and thicker while a
// hand can grab it / holds it) and a lit notch in the middle of the top edge.
static void DrawHudCard(ImDrawList* dl, ImVec2 a, ImVec2 b, const Ui& ui)
{
    const ImVec4 edgeColor = ui.wristGrabbed ? col::Accent2 : col::Accent;
    const float radius = 30.0f;
    for (int i = 1; i <= 5; ++i) {
        const float g = 2.0f * i;
        dl->AddRect(ImVec2(a.x - g, a.y - g), ImVec2(b.x + g, b.y + g), U32(edgeColor, 0.03f * (6 - i) / 5), radius + g, 0, 2.5f);
    }
    dl->AddRectFilled(a, b, U32(ImVec4(0.035f, 0.04f, 0.055f, 0.78f)), radius); // see-through, like glass
    dl->AddRect(ImVec2(a.x + 4, a.y + 4), ImVec2(b.x - 4, b.y - 4), U32(ImVec4(1, 1, 1, 0.03f)), radius - 4, 0, 1.5f);
    // Grabbable (SteamVR menu open, other hand close) / held: a soft brighten, not a bold line.
    const float edge = ui.wristGrabbed ? 0.7f : ui.wristHot ? 0.4f : 0.14f;
    dl->AddRect(a, b, U32(edgeColor, edge), radius, 0, ui.wristGrabbed ? 2.5f : ui.wristHot ? 2.0f : 1.2f);
    const float cx = (a.x + b.x) * 0.5f, nw = 90.0f;
    dl->AddRectFilledMultiColor(ImVec2(cx - nw, a.y - 1.5f), ImVec2(cx, a.y + 1.5f), U32(col::Accent, 0), U32(col::Accent), U32(col::Accent),
        U32(col::Accent, 0));
    dl->AddRectFilledMultiColor(ImVec2(cx, a.y - 1.5f), ImVec2(cx + nw, a.y + 1.5f), U32(col::Accent2), U32(col::Accent2, 0), U32(col::Accent2, 0),
        U32(col::Accent2));
}

// `text` cut to fit `width` with an ellipsis.
static std::string Ellipsize(ImFont* font, float px, const std::string& text, float width)
{
    if (font->CalcTextSizeA(px, FLT_MAX, 0.0f, text.c_str()).x <= width)
        return text;
    std::string s = text;
    while (!s.empty()) {
        while (!s.empty()) { // drop one whole UTF-8 character
            const unsigned char c = static_cast<unsigned char>(s.back());
            s.pop_back();
            if ((c & 0xC0) != 0x80)
                break;
        }
        while (!s.empty() && s.back() == ' ')
            s.pop_back();
        const std::string t = s + "\xE2\x80\xA6"; // …
        if (font->CalcTextSizeA(px, FLT_MAX, 0.0f, t.c_str()).x <= width)
            return t;
    }
    return "\xE2\x80\xA6";
}

// The little device pictures on the battery chips, centered on `c`, about `s` tall.
static void DrawDeviceIcon(ImDrawList* dl, int kind, ImVec2 c, float s, ImU32 color)
{
    const float t = 2.2f;
    if (kind == 0) { // headset: visor with two lenses
        dl->AddRect(ImVec2(c.x - s * 0.75f, c.y - s * 0.38f), ImVec2(c.x + s * 0.75f, c.y + s * 0.38f), color, s * 0.3f, 0, t);
        dl->AddCircleFilled(ImVec2(c.x - s * 0.33f, c.y), s * 0.14f, color);
        dl->AddCircleFilled(ImVec2(c.x + s * 0.33f, c.y), s * 0.14f, color);
    } else if (kind == 1 || kind == 2) { // controller: grip under a tracking ring with L or R in it
        const ImVec2 ring(c.x, c.y - s * 0.12f);
        dl->AddRectFilled(ImVec2(c.x - s * 0.13f, ring.y + s * 0.3f), ImVec2(c.x + s * 0.13f, c.y + s * 0.62f), color, s * 0.13f);
        dl->AddCircle(ring, s * 0.42f, color, 24, t);
        const char* letter = kind == 1 ? "L" : "R";
        const float px = s * 0.62f;
        const ImVec2 ls = g_fonts.bold->CalcTextSizeA(px, FLT_MAX, 0.0f, letter);
        dl->AddText(g_fonts.bold, px, ImVec2(ring.x - ls.x * 0.5f, ring.y - ls.y * 0.5f), color, letter);
    } else { // tracker: puck
        dl->AddCircle(c, s * 0.45f, color, 20, t);
        dl->AddCircleFilled(c, s * 0.15f, color);
    }
}

// Media buttons: 0 previous, 1 play/pause, 2 next.
static void DrawMediaButton(ImDrawList* dl, int which, ImVec2 c, float r, bool playing, bool enabled, bool hover, bool pressed)
{
    const ImVec4 tint = which == 1 ? col::Accent : col::Text;
    const float alpha = enabled ? 1.0f : 0.3f;
    if (which == 1)
        dl->AddCircleFilled(c, r, U32(col::Accent, (pressed ? 0.45f : hover ? 0.3f : 0.18f) * alpha), 40);
    else
        dl->AddCircleFilled(c, r, U32(col::Text, (pressed ? 0.25f : hover ? 0.14f : 0.06f) * alpha), 40);
    dl->AddCircle(c, r, U32(tint, (hover || pressed ? 0.9f : 0.45f) * alpha), 40, hover || pressed ? 3.0f : 1.8f);
    const ImU32 ic = U32(which == 1 ? col::Accent : col::Text, alpha);
    const float s = r * 0.36f;
    if (which == 1) {
        if (playing) { // pause: two bars
            dl->AddRectFilled(ImVec2(c.x - s * 0.8f, c.y - s), ImVec2(c.x - s * 0.25f, c.y + s), ic, 2);
            dl->AddRectFilled(ImVec2(c.x + s * 0.25f, c.y - s), ImVec2(c.x + s * 0.8f, c.y + s), ic, 2);
        } else { // play: triangle, nudged right so it looks centered
            dl->AddTriangleFilled(ImVec2(c.x - s * 0.6f, c.y - s), ImVec2(c.x - s * 0.6f, c.y + s), ImVec2(c.x + s, c.y), ic);
        }
    } else {
        const float m = which == 0 ? -1.0f : 1.0f; // previous points left
        dl->AddTriangleFilled(ImVec2(c.x - m * s * 0.7f, c.y - s * 0.85f), ImVec2(c.x - m * s * 0.7f, c.y + s * 0.85f),
            ImVec2(c.x + m * s * 0.45f, c.y), ic);
        dl->AddRectFilled(ImVec2(c.x + m * s * 0.5f - (m < 0 ? s * 0.22f : 0), c.y - s * 0.85f),
            ImVec2(c.x + m * s * 0.5f + (m > 0 ? s * 0.22f : 0), c.y + s * 0.85f), ic, 1);
    }
}

// SlimeVR's face (add-on button icon "@slimevr"), as in its logo: two happy eyes and the
// long mouth with its hook, drawn as strokes in `color` so it sits like the other buttons'
// icons. Centered on `c`, `w` wide.
static void DrawSlimeIcon(ImDrawList* dl, ImVec2 c, float w, ImU32 color)
{
    const float k = w / 270.0f; // the logo is drawn in a 380-unit square; the face is 270 wide
    auto P = [&](float x, float y) { return ImVec2(c.x + (x - 191.0f) * k, c.y + (y - 191.0f) * k); };
    const float t = std::max(2.0f, w * 0.075f);
    const ImVec2 left[] = { P(73, 192), P(110, 153), P(149, 189) }, right[] = { P(209, 188), P(247, 153), P(283, 191) };
    dl->AddPolyline(left, 3, color, 0, t);
    dl->AddPolyline(right, 3, color, 0, t);
    // The mouth: three Bezier pieces (from the logo's path).
    dl->AddBezierCubic(P(56.9f, 253.7f), P(56.9f, 253.7f), P(187.5f, 222.6f), P(304.9f, 258.7f), color, t, 24);
    dl->AddBezierCubic(P(304.9f, 258.7f), P(318.3f, 262.9f), P(325.1f, 261.7f), P(324.9f, 250.7f), color, t, 12);
    dl->AddBezierCubic(P(324.9f, 250.7f), P(324.6f, 239.8f), P(326.8f, 124.7f), P(278.9f, 119.7f), color, t, 20);
}

// The watch card's content: time and date, what's playing with its buttons, batteries.
// Returns its height; with `dl` null it only measures. Records the buttons' rectangles.
static float DrawWatch(Ui& ui, ImDrawList* dl, ImVec2 p, float width)
{
    const Ui::WatchState& w = ui.watch;
    float y = p.y;
    // Time, big; the date under it.
    const float timePx = 84, datePx = 25;
    const ImVec2 ts = g_fonts.bold->CalcTextSizeA(timePx, FLT_MAX, 0.0f, w.time.c_str());
    y -= timePx * 0.14f; // the font's line box has room for accents above the digits: skip it
    if (dl) {
        for (const float r : { 7.0f, 4.0f }) // the same soft glow as the add-ons' big numbers
            for (int i = 0; i < 12; ++i) {
                const float an = 6.2831853f * (i + r * 0.1f) / 12;
                dl->AddText(g_fonts.bold, timePx, ImVec2(p.x + std::cos(an) * r, y + std::sin(an) * r), U32(col::Accent, 0.02f), w.time.c_str());
            }
        dl->AddText(g_fonts.bold, timePx, ImVec2(p.x, y), U32(col::Text), w.time.c_str());
    }
    y += ts.y * 0.92f;
    const ImVec2 ds = g_fonts.regular->CalcTextSizeA(datePx, FLT_MAX, 0.0f, w.date.c_str());
    if (dl)
        dl->AddText(g_fonts.regular, datePx, ImVec2(p.x + 3, y), U32(col::Dim), w.date.c_str());
    y += ds.y * 0.85f;
    for (ImVec4& b : ui.watchButtons)
        b = ImVec4(0, 0, 0, 0);
    {
        // The performance card's button, at the time row's right end: bars, lit while open.
        const float r = 27;
        const ImVec2 c(p.x + width - r, (p.y + y) * 0.5f);
        ui.watchButtons[3] = ImVec4(c.x - r, c.y - r, c.x + r, c.y + r);
        // Add-ons' round buttons (watch.buttons), just left of it: pressing one calls the
        // add-on's on_button(id). Up to 3, in add-on order.
        float left = c.x - r; // the left edge of everything on this row's right end
        if (ui.addons) {
            int slot = 0;
            for (const auto& a : ui.addons->List()) {
                if (!a->enabled)
                    continue;
                for (const addons::WatchButton& b : a->buttons) {
                    if (slot >= 3)
                        break;
                    const ImVec2 bc(left - 12 - r, c.y);
                    left = bc.x - r;
                    ++slot;
                    if (!dl)
                        continue;
                    int index = -1;
                    if (b.enabled && !b.id.empty()) {
                        index = static_cast<int>(ui.addonButtons.size());
                        ui.addonButtons.push_back({ 0, ImVec4(bc.x - r - kHudX, bc.y - r, bc.x + r - kHudX, bc.y + r), a.get(), b.id });
                    }
                    const bool hover = index >= 0 && ui.AddonButtonLit(index), pressed = index >= 0 && ui.addonPress == index;
                    const bool gray = b.dim || !b.enabled;
                    const ImVec4 tint = gray ? col::Dim : b.color ? HudColor(b.color) : b.active ? col::Accent : col::Text;
                    const float fade = gray ? 0.55f : 1.0f;
                    dl->AddCircleFilled(bc, r, U32(tint, (pressed ? 0.4f : b.active ? 0.2f : hover ? 0.14f : 0.06f) * fade), 40);
                    dl->AddCircle(bc, r, U32(tint, (hover || pressed ? 0.9f : 0.45f) * fade), 40, hover || pressed ? 3.0f : 1.8f);
                    if (b.icon == "@slimevr") {
                        DrawSlimeIcon(dl, bc, 2 * r - 20, U32(tint, fade));
                        continue;
                    }
                    const float ip = b.icon.size() > 2 ? 20.0f : 28.0f;
                    const ImVec2 is = g_fonts.bold->CalcTextSizeA(ip, FLT_MAX, 0.0f, b.icon.c_str());
                    dl->AddText(g_fonts.bold, ip, ImVec2(bc.x - is.x * 0.5f, bc.y - is.y * 0.5f), U32(tint, fade), b.icon.c_str());
                }
            }
        }
        if (dl && !w.session.empty() && left - 16 - 110 > p.x + ts.x + 12) { // (hidden when the buttons crowd it)
            // Time in VR this session, right-aligned just left of the buttons:
            //   IN VR
            //   1h 23m
            const float labelPx = 15, valuePx = 28, right = left - 16;
            const float lw = SpacedTextWidth(g_fonts.semibold, labelPx, "IN VR", labelPx * 0.16f);
            const ImVec2 vs = g_fonts.semibold->CalcTextSizeA(valuePx, FLT_MAX, 0.0f, w.session.c_str());
            const float top = c.y - (labelPx * 1.25f + vs.y) * 0.5f;
            AddSpacedText(dl, g_fonts.semibold, labelPx, ImVec2(right - lw, top), U32(col::Dim), "IN VR", labelPx * 0.16f);
            dl->AddText(g_fonts.semibold, valuePx, ImVec2(right - vs.x, top + labelPx * 1.25f), U32(col::Text, 0.9f), w.session.c_str());
        }
        if (dl) {
            const bool open = ui.wrist.cards[kCardStats].open, hover = ui.watchHover == 3, pressed = ui.watchPress == 3;
            const ImVec4 tint = open ? col::Accent : col::Text;
            dl->AddCircleFilled(c, r, U32(tint, pressed ? 0.4f : open ? 0.2f : hover ? 0.14f : 0.06f), 40);
            dl->AddCircle(c, r, U32(tint, hover || pressed ? 0.9f : 0.45f), 40, hover || pressed ? 3.0f : 1.8f);
            const float bw = 5, gap = 4, base = c.y + 9;
            const float heights[3] = { 8, 18, 12 };
            for (int i = 0; i < 3; ++i) {
                const float x0 = c.x - (3 * bw + 2 * gap) * 0.5f + i * (bw + gap);
                dl->AddRectFilled(ImVec2(x0, base - heights[i]), ImVec2(x0 + bw, base), U32(tint), 1.5f);
            }
        }
    }

    // What's playing, with previous / play-pause / next.
    if (ui.wrist.media && w.media.available) {
        y += 14;
        if (dl)
            dl->AddLine(ImVec2(p.x, y), ImVec2(p.x + width, y), U32(col::Line), 1.5f);
        y += 16;
        const float r = 30, gap = 12, buttonsW = 6 * r + 2 * gap;
        const float textW = width - buttonsW - 20;
        const float appPx = 17, titlePx = 30, artistPx = 23;
        std::string app = w.media.app;
        for (char& c : app)
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        const std::string title = Ellipsize(g_fonts.semibold, titlePx, w.media.title.empty() ? "Unknown title" : w.media.title, textW);
        const std::string artist = Ellipsize(g_fonts.regular, artistPx, w.media.artist, textW);
        const float appH = app.empty() ? 0 : g_fonts.semibold->CalcTextSizeA(appPx, FLT_MAX, 0.0f, "A").y;
        const float titleH = g_fonts.semibold->CalcTextSizeA(titlePx, FLT_MAX, 0.0f, "A").y;
        const float artistH = artist.empty() ? 0 : g_fonts.regular->CalcTextSizeA(artistPx, FLT_MAX, 0.0f, "A").y;
        const float textH = appH + titleH + artistH, rowH = std::max(textH, 2 * r);
        if (dl) {
            float ty = y + (rowH - textH) * 0.5f;
            if (!app.empty()) {
                AddSpacedText(dl, g_fonts.semibold, appPx, ImVec2(p.x, ty), U32(col::Accent, 0.85f), app, appPx * 0.14f);
                ty += appH;
            }
            dl->AddText(g_fonts.semibold, titlePx, ImVec2(p.x, ty), U32(col::Text), title.c_str());
            ty += titleH;
            if (!artist.empty())
                dl->AddText(g_fonts.regular, artistPx, ImVec2(p.x, ty), U32(col::Dim), artist.c_str());
        }
        const bool enabled[3] = { w.media.canPrevious, w.media.canPlayPause, w.media.canNext };
        for (int i = 0; i < 3; ++i) {
            const ImVec2 c(p.x + width - buttonsW + r + i * (2 * r + gap), y + rowH * 0.5f);
            ui.watchButtons[i] = enabled[i] ? ImVec4(c.x - r, c.y - r, c.x + r, c.y + r) : ImVec4(0, 0, 0, 0);
            if (dl)
                DrawMediaButton(dl, i, c, r, w.media.playing, enabled[i], ui.watchHover == i, ui.watchPress == i);
        }
        y += rowH;
    }

    // Battery chips: device, level, a bar under it; a bolt while charging.
    if (ui.wrist.batteries && !w.batteries.empty()) {
        y += 18;
        const float px = 24, chipH = 46, padX = 14, iconW = 30, gap = 10;
        std::vector<float> widths;
        float total = 0;
        for (const Ui::Battery& b : w.batteries) {
            char t[16];
            snprintf(t, sizeof(t), "%.0f%%", b.level * 100.0f);
            const float cw = padX + iconW + 6 + g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, t).x + (b.charging ? 18 : 0) + padX;
            widths.push_back(cw);
            total += cw;
        }
        total += gap * (widths.size() - 1);
        const float scale = total > width ? width / total : 1.0f; // many trackers: shrink to one row
        float x = p.x + (width - total * scale) * 0.5f;
        for (size_t i = 0; i < w.batteries.size(); ++i) {
            const Ui::Battery& b = w.batteries[i];
            const float cw = widths[i] * scale, h = chipH * scale;
            const ImVec4 lc = b.charging ? col::Accent : b.level > 0.5f ? col::Good : b.level > 0.2f ? col::Warn : col::Bad;
            if (dl) {
                const ImVec2 a(x, y), z(x + cw, y + h);
                dl->AddRectFilled(a, z, U32(col::Line, 0.55f), h * 0.32f);
                // The level bar along the bottom, inside the chip's rounding.
                const float inset = h * 0.3f, by = z.y - 7 * scale;
                dl->AddRectFilled(ImVec2(a.x + inset, by), ImVec2(z.x - inset, by + 3 * scale), U32(col::Bg, 0.9f), 2);
                dl->AddRectFilled(ImVec2(a.x + inset, by), ImVec2(a.x + inset + (cw - 2 * inset) * std::clamp(b.level, 0.0f, 1.0f), by + 3 * scale),
                    U32(lc), 2);
                const float cy = y + (h - 6 * scale) * 0.5f;
                DrawDeviceIcon(dl, b.kind, ImVec2(x + (padX + iconW * 0.5f) * scale, cy), 22 * scale, U32(col::Text, 0.85f));
                char t[16];
                snprintf(t, sizeof(t), "%.0f%%", b.level * 100.0f);
                const float tpx = px * scale;
                const ImVec2 tsz = g_fonts.semibold->CalcTextSizeA(tpx, FLT_MAX, 0.0f, t);
                const float tx = x + (padX + iconW + 6) * scale;
                dl->AddText(g_fonts.semibold, tpx, ImVec2(tx, cy - tsz.y * 0.5f), U32(col::Text), t);
                if (b.charging) { // lightning bolt
                    const float bx = tx + tsz.x + 9 * scale, s = 8 * scale;
                    const ImVec2 pts[] = { { bx + s * 0.2f, cy - s }, { bx - s * 0.5f, cy + s * 0.15f }, { bx, cy + s * 0.15f },
                        { bx - s * 0.2f, cy + s }, { bx + s * 0.5f, cy - s * 0.15f }, { bx, cy - s * 0.15f } };
                    dl->AddConcavePolyFilled(pts, 6, U32(col::Accent));
                }
            }
            x += cw + gap * scale;
        }
        y += chipH * scale;
    }
    return y - p.y;
}

// The wrist display: its own window, rendered to its own texture (see RenderTo). The
// watch card (when on) is centered on kHudAnchorY, the point placed on your wrist; the
// add-ons' card goes under it (or there itself without the watch).
void DrawHudWindow(Ui& ui)
{
    ui.hudList = nullptr;
    ui.hudCards[0] = ui.hudCards[1] = ImVec4(0, 0, 0, 0);
    const HudGroups groups = WristContent(ui);
    const bool watch = ui.wrist.watch;
    if (groups.empty() && !watch) {
        for (ImVec4& b : ui.watchButtons)
            b = ImVec4(0, 0, 0, 0);
        return;
    }
    ImGui::SetNextWindowPos(ImVec2(kHudX, 0));
    ImGui::SetNextWindowSize(ImVec2(static_cast<float>(kHudWidth), static_cast<float>(kHudHeight)));
    ImGui::Begin("##hud", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNav);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ui.hudList = dl;
    // pad: room around the cards for their glow and the pointer's ring.
    const float pad = 26, inner = 26, W = static_cast<float>(kHudWidth), H = static_cast<float>(kHudHeight);
    const float contentW = W - 2 * (pad + inner);
    float next = -1; // where the next card starts
    if (watch) {
        const float innerY = 20; // tighter top and bottom than the sides
        const float h = DrawWatch(ui, nullptr, ImVec2(0, 0), contentW);
        const float top = kHudAnchorY - h * 0.5f - innerY;
        DrawHudCard(dl, ImVec2(kHudX + pad, top), ImVec2(kHudX + W - pad, top + h + 2 * innerY), ui);
        ui.hudCards[0] = ImVec4(pad, top, W - pad, top + h + 2 * innerY);
        DrawWatch(ui, dl, ImVec2(kHudX + pad + inner, top + innerY), contentW);
        next = top + h + 2 * innerY + 18;
    } else {
        for (ImVec4& b : ui.watchButtons)
            b = ImVec4(0, 0, 0, 0);
    }
    if (!groups.empty()) {
        float h = DrawHudContent(groups, nullptr, ImVec2(0, 0), contentW, 1.0f);
        const float avail = next < 0 ? 2 * (kHudAnchorY - pad - inner) : H - next - pad - 2 * inner;
        const float scale = h > avail ? avail / h : 1.0f; // shrink to fit
        h *= scale;
        const float top = next < 0 ? kHudAnchorY - h * 0.5f - inner : next;
        DrawHudCard(dl, ImVec2(kHudX + pad, top), ImVec2(kHudX + W - pad, top + h + 2 * inner), ui);
        ui.hudCards[1] = ImVec4(pad, top, W - pad, top + h + 2 * inner);
        g_buttonSink = { &ui, 0, ImVec2(kHudX, 0), nullptr }; // add-on buttons can be pressed
        DrawHudContent(groups, dl, ImVec2(kHudX + pad + inner, top + inner), contentW, scale);
        g_buttonSink = ButtonSink();
    }
    if (ui.cursorOn) {
        // The other controller's tip: a ring that closes in and brightens as it gets nearer,
        // around a dot; touching turns it solid.
        const ImVec2 c(kHudX + ui.cursor.x, ui.cursor.y);
        const float closeness = std::clamp(1.0f - ui.cursorDepth / kPointerRange, 0.0f, 1.0f); // 0 at the range's end, 1 touching
        const bool touching = ui.watchHover >= 0 || ui.AddonButtonLit(ui.addonHover[0]) || ui.AddonButtonLit(ui.addonHover[1]);
        const ImVec4 color = touching ? col::Accent2 : col::Accent;
        // Clipped to the card it's on, so it never spills past the card's edge.
        for (const ImVec4& r : ui.hudCards) {
            if (!(r.z > r.x && ui.cursor.x > r.x && ui.cursor.x < r.z && ui.cursor.y > r.y && ui.cursor.y < r.w))
                continue;
            dl->PushClipRect(ImVec2(kHudX + r.x, r.y), ImVec2(kHudX + r.z, r.w), true);
            const float ring = 24 - 14 * closeness;
            dl->AddCircleFilled(c, ring, U32(color, 0.10f + 0.15f * closeness), 32);
            dl->AddCircle(c, ring, U32(color, 0.45f + 0.5f * closeness), 32, 3.0f);
            dl->AddCircleFilled(c, touching ? 8.0f : 5.0f, U32(touching ? color : col::Text, 0.95f), 20);
            dl->PopClipRect();
            break;
        }
    }
    ImGui::End();
}

// Frame time against the frame budget: green under it, amber a bit over, red well over.
static ImVec4 FrameColor(float ms, float budget)
{
    return budget <= 0 ? col::Text : ms <= budget ? col::Good : ms <= budget * 1.5f ? col::Warn : col::Bad;
}

// One bar per frame, scaled so the frame budget (dashed line) sits at 60% height.
static void DrawFrameGraph(ImDrawList* dl, ImVec2 a, ImVec2 b, const std::vector<float>& v, float budget)
{
    dl->AddRectFilled(a, b, U32(col::Line, 0.35f), 6);
    if (v.empty())
        return;
    const float h = b.y - a.y, top = budget > 0 ? budget / 0.6f : *std::max_element(v.begin(), v.end());
    const float bw = (b.x - a.x) / 180.0f; // the probe keeps 180 frames
    float x = b.x - bw * v.size();
    for (const float ms : v) {
        const float bh = std::min(h, h * ms / std::max(top, 0.1f));
        dl->AddRectFilled(ImVec2(x, b.y - bh), ImVec2(x + std::max(1.0f, bw - 0.4f), b.y), U32(FrameColor(ms, budget), 0.85f));
        x += bw;
    }
    if (budget > 0) {
        const float by = b.y - h * 0.6f;
        for (float dx = a.x; dx < b.x; dx += 10)
            dl->AddLine(ImVec2(dx, by), ImVec2(std::min(dx + 5, b.x), by), U32(col::Text, 0.35f), 1.5f);
    }
}

// The performance card's content. Returns its height; with `dl` null it only measures.
static float DrawStats(const Ui& ui, ImDrawList* dl, ImVec2 p, float width)
{
    const perf::Stats& s = ui.perf;
    const float budget = s.targetFps > 0 ? 1000.0f / s.targetFps : 0;
    float y = p.y;
    char t[96];
    // 51 fps                                    avg 60.1
    const float fpsPx = 58;
    const ImVec4 fpsColor = s.targetFps <= 0 || s.fps <= 0 ? col::Text
                            : s.fps >= s.targetFps * 0.95f ? col::Good
                            : s.fps >= s.targetFps * 0.75f ? col::Warn
                                                           : col::Bad;
    snprintf(t, sizeof(t), "%.0f", s.fps);
    const ImVec2 fs = g_fonts.bold->CalcTextSizeA(fpsPx, FLT_MAX, 0.0f, t);
    if (dl) {
        dl->AddText(g_fonts.bold, fpsPx, ImVec2(p.x, y - fpsPx * 0.12f), U32(fpsColor), t);
        dl->AddText(g_fonts.semibold, 24, ImVec2(p.x + fs.x + 8, y + fs.y * 0.5f - 14), U32(col::Dim), "fps");
        snprintf(t, sizeof(t), "avg %.1f", s.avgFps);
        const float tw = g_fonts.semibold->CalcTextSizeA(24, FLT_MAX, 0.0f, t).x;
        dl->AddText(g_fonts.semibold, 24, ImVec2(p.x + width - tw, y + fs.y * 0.5f - 14), U32(col::Dim), t);
    }
    y += fs.y * 0.82f;
    // GPU 53% 67°C   6.4 ms        CPU 43%   14.7 ms
    // [graph]                     [graph]
    const float gap = 20, colW = (width - gap) * 0.5f, graphH = 46, px = 23;
    for (int i = 0; i < 2; ++i) {
        const float x = p.x + i * (colW + gap);
        const float ms = i == 0 ? s.gpuMs : s.cpuMs;
        if (dl) {
            dl->AddText(g_fonts.semibold, px, ImVec2(x, y), U32(col::Dim), i == 0 ? "GPU" : "CPU");
            char load[32] = "";
            const float pct = i == 0 ? s.gpuLoad : s.cpuLoad;
            if (i == 0 && s.gpuLoad >= 0 && s.gpuTempC >= 0)
                snprintf(load, sizeof(load), "%.0f%%  %.0f\xC2\xB0" "C", s.gpuLoad, s.gpuTempC);
            else if (pct >= 0)
                snprintf(load, sizeof(load), "%.0f%%", pct);
            const float lx = x + g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, "GPU").x + 10;
            dl->AddText(g_fonts.semibold, px, ImVec2(lx, y), U32(i == 0 && s.gpuTempC >= 83 ? col::Warn : col::Text), load);
            snprintf(t, sizeof(t), "%.1f ms", ms);
            const float tw = g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, t).x;
            dl->AddText(g_fonts.semibold, px, ImVec2(x + colW - tw, y), U32(FrameColor(ms, budget)), t);
            DrawFrameGraph(dl, ImVec2(x, y + px + 6), ImVec2(x + colW, y + px + 6 + graphH), i == 0 ? s.gpuHistory : s.cpuHistory, budget);
        }
    }
    y += px + 6 + graphH + 14;
    // Two columns of label / value rows.
    auto pair = [&](int column, float rowY, const char* label, const char* value, const ImVec4& color) {
        if (!dl)
            return;
        const float x = p.x + column * (colW + gap);
        dl->AddText(g_fonts.regular, px, ImVec2(x, rowY), U32(col::Dim), label);
        const float tw = g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, value).x;
        dl->AddText(g_fonts.semibold, px, ImVec2(x + colW - tw, rowY), U32(color), value);
    };
    const float rowH = 30;
    char a[48], b[48];
    if (s.vramTotalGb > 0)
        snprintf(a, sizeof(a), "%.1f / %.1f GB", s.vramUsedGb, s.vramTotalGb);
    else
        snprintf(a, sizeof(a), "-");
    snprintf(b, sizeof(b), "%.1f / %.1f GB", s.ramUsedGb, s.ramTotalGb);
    pair(0, y, "VRAM", a, s.vramTotalGb > 0 && s.vramUsedGb > s.vramTotalGb * 0.92f ? col::Warn : col::Text);
    pair(1, y, "RAM", b, s.ramTotalGb > 0 && s.ramUsedGb > s.ramTotalGb * 0.9f ? col::Warn : col::Text);
    y += rowH;
    snprintf(a, sizeof(a), "%u", s.dropped);
    snprintf(b, sizeof(b), "%.1f%%", s.reprojectedPct);
    pair(0, y, "Dropped", a, s.dropped > 0 ? col::Warn : col::Text);
    pair(1, y, "Reprojected", b, col::Text);
    y += rowH - 6;
    return y - p.y;
}

// A card's header: TITLE ............ info  [pop out / back to wrist] [close]
// Returns its height; records the buttons (window-relative) in `view`.
static float DrawCardHeader(Ui& ui, int kind, ImDrawList* dl, ImVec2 p, float width, ImVec2 origin)
{
    const float labelPx = 17, r = 17, gap = 8;
    char info[48] = "";
    std::string title = "PERFORMANCE";
    if (kind == kCardStats && ui.perf.targetFps > 0)
        snprintf(info, sizeof(info), "%.0f Hz", ui.perf.targetFps);
    if (kind >= kCardAddon) {
        const addons::Panel* panel = ui.addons ? ui.addons->PanelAt(kind - kCardAddon).panel : nullptr;
        title = panel ? panel->title : "";
        for (char& c : title)
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    Ui::CardView& view = ui.cards[kind];
    const bool floating = ui.wrist.cards[kind].floating;
    const float cy = p.y + r - 4;
    for (int i = 0; i < 2; ++i) {
        const ImVec2 c(p.x + width - r - (1 - i) * (2 * r + gap), cy); // [0] pop/attach, [1] close (rightmost)
        view.buttons[i] = ImVec4(c.x - r - origin.x, c.y - r - origin.y, c.x + r - origin.x, c.y + r - origin.y);
        if (!dl)
            continue;
        const bool hover = view.hover == i, pressed = view.press == i;
        dl->AddCircleFilled(c, r, U32(col::Text, pressed ? 0.3f : hover ? 0.16f : 0.06f), 28);
        dl->AddCircle(c, r, U32(col::Text, hover || pressed ? 0.85f : 0.35f), 28, hover || pressed ? 2.5f : 1.5f);
        const ImU32 ic = U32(col::Text, 0.9f);
        if (i == 1) { // close: x
            dl->AddLine(ImVec2(c.x - 6, c.y - 6), ImVec2(c.x + 6, c.y + 6), ic, 2.2f);
            dl->AddLine(ImVec2(c.x - 6, c.y + 6), ImVec2(c.x + 6, c.y - 6), ic, 2.2f);
        } else if (!floating) { // pop out: a frame with an arrow leaving it up and right
            dl->AddRect(ImVec2(c.x - 7, c.y - 3), ImVec2(c.x + 3, c.y + 7), ic, 2, 0, 2.0f);
            dl->AddLine(ImVec2(c.x - 1, c.y + 1), ImVec2(c.x + 7, c.y - 7), ic, 2.2f);
            dl->AddLine(ImVec2(c.x + 1, c.y - 7), ImVec2(c.x + 7, c.y - 7), ic, 2.2f);
            dl->AddLine(ImVec2(c.x + 7, c.y - 7), ImVec2(c.x + 7, c.y - 1), ic, 2.2f);
        } else { // back to the wrist: an arrow down into a bar
            dl->AddLine(ImVec2(c.x, c.y - 7), ImVec2(c.x, c.y + 3), ic, 2.2f);
            dl->AddLine(ImVec2(c.x - 5, c.y - 2), ImVec2(c.x, c.y + 3), ic, 2.2f);
            dl->AddLine(ImVec2(c.x + 5, c.y - 2), ImVec2(c.x, c.y + 3), ic, 2.2f);
            dl->AddLine(ImVec2(c.x - 7, c.y + 7), ImVec2(c.x + 7, c.y + 7), ic, 2.2f);
        }
    }
    if (dl) {
        AddSpacedText(dl, g_fonts.semibold, labelPx, ImVec2(p.x, cy - labelPx * 0.6f), U32(col::Dim), title, labelPx * 0.16f);
        if (info[0]) {
            const float tw = g_fonts.semibold->CalcTextSizeA(labelPx, FLT_MAX, 0.0f, info).x;
            dl->AddText(g_fonts.semibold, labelPx, ImVec2(p.x + width - 2 * (2 * r + gap) - tw, cy - labelPx * 0.6f), U32(col::Dim), info);
        }
    }
    return 2 * r + 10;
}

// One watch card: its own window off to the side (kCardY), rendered to its own texture and
// overlay (see RenderTo, RunOverlay). The card sits at the texture's bottom edge, so the
// overlay can be placed with that edge just above the watch.
void DrawCardWindow(Ui& ui, int kind)
{
    Ui::CardView& view = ui.cards[kind];
    view.list = nullptr;
    view.rect = ImVec4(0, 0, 0, 0);
    if (!ui.wrist.watch || !ui.wrist.cards[kind].open)
        return;
    const ImVec2 origin(kCardX[kind], kCardY[kind]);
    ImGui::SetNextWindowPos(origin);
    ImGui::SetNextWindowSize(ImVec2(static_cast<float>(kStatsWidth), static_cast<float>(kStatsHeight)));
    ImGui::Begin(kind == kCardStats ? "##card_stats" : kind == kCardAddon ? "##card_addon" : kind == kCardAddon + 1 ? "##card_addon2" : "##card_addon3", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNav);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    view.list = dl;
    const float pad = 26, inner = 26, W = static_cast<float>(kStatsWidth), H = static_cast<float>(kStatsHeight);
    const float contentW = W - 2 * (pad + inner);
    const addons::Host::SlotPanel slotPanel = kind >= kCardAddon && ui.addons ? ui.addons->PanelAt(kind - kCardAddon) : addons::Host::SlotPanel{};
    addons::Addon* addon = slotPanel.addon;
    const int slot = std::max(0, kind - kCardAddon);
    auto body = [&](ImDrawList* d, ImVec2 at) {
        if (kind == kCardStats)
            return DrawStats(ui, d, at, contentW);
        if (!addon)
            return 0.0f;
        g_buttonSink = { &ui, kind, origin, nullptr }; // its buttons press like the wrist's
        const float h = DrawHudContent({ { addon, &slotPanel.panel->lines } }, d, at, contentW, 1.0f);
        g_buttonSink = ButtonSink();
        return h;
    };
    const float headH = DrawCardHeader(ui, kind, nullptr, ImVec2(0, 0), contentW, ImVec2(0, 0));
    // The card can't be taller than its texture: an add-on panel with more lines than fit
    // scrolls (the stick, while you point at it).
    float bodyH = body(nullptr, ImVec2(0, 0)), scroll = 0;
    if (kind >= kCardAddon) {
        const float room = H - pad - 2 * inner - headH;
        ui.addonScrollMax[slot] = std::max(0.0f, bodyH - room);
        ui.addonScroll[slot] = std::clamp(ui.addonScroll[slot], 0.0f, ui.addonScrollMax[slot]);
        scroll = ui.addonScroll[slot];
        bodyH = std::min(bodyH, room);
    }
    const float h = headH + bodyH;
    // On the wrist it sits at the bottom edge (just above the watch); floating, in the
    // middle, so resizing (which scales around the middle) grows it in place.
    const bool floating = ui.wrist.cards[kind].floating;
    const float bottom = floating ? origin.y + (H + h) * 0.5f + inner : origin.y + H - pad, top = bottom - h - 2 * inner;
    DrawHudCard(dl, ImVec2(origin.x + pad, top), ImVec2(origin.x + W - pad, bottom), ui);
    view.rect = ImVec4(pad, top - origin.y, W - pad, bottom - origin.y);
    DrawCardHeader(ui, kind, dl, ImVec2(origin.x + pad + inner, top + inner), contentW, origin);
    const ImVec2 bodyAt(origin.x + pad + inner, top + inner + headH);
    if (kind >= kCardAddon && ui.addonScrollMax[slot] > 0) {
        dl->PushClipRect(bodyAt, ImVec2(bodyAt.x + contentW, bodyAt.y + bodyH), true);
        body(dl, ImVec2(bodyAt.x, bodyAt.y - scroll));
        dl->PopClipRect();
        // A thin scroll bar down the card's right edge.
        const float trackX = origin.x + W - pad - 11, full = bodyH + ui.addonScrollMax[slot];
        const float thumb = std::max(24.0f, bodyH * bodyH / full);
        const float thumbY = bodyAt.y + (bodyH - thumb) * (scroll / ui.addonScrollMax[slot]);
        dl->AddRectFilled(ImVec2(trackX - 2, bodyAt.y), ImVec2(trackX + 2, bodyAt.y + bodyH), U32(col::Text, 0.08f), 2.0f);
        dl->AddRectFilled(ImVec2(trackX - 3, thumbY), ImVec2(trackX + 3, thumbY + thumb), U32(col::Accent, 0.8f), 3.0f);
    } else {
        body(dl, bodyAt);
    }
    for (int hand = 0; hand < 2; ++hand) { // each hand's pointer, as on the watch
        if (!view.cursorOn[hand])
            continue;
        const ImVec2 c(origin.x + view.cursor[hand].x, origin.y + view.cursor[hand].y);
        const float range = ui.wrist.cards[kind].floating ? kFloatRange : kPointerRange;
        const float closeness = std::clamp(1.0f - view.cursorDepth[hand] / range, 0.0f, 1.0f);
        const int ab = ui.addonHover[hand];
        const bool onButton = view.handHover[hand] >= 0 || (ab >= 0 && ab < static_cast<int>(ui.addonButtons.size()) && ui.addonButtons[ab].surface == kind);
        const ImVec4 color = onButton ? col::Accent2 : col::Accent;
        const float ring = 22 - 12 * closeness;
        dl->PushClipRect(ImVec2(origin.x + view.rect.x, origin.y + view.rect.y), ImVec2(origin.x + view.rect.z, origin.y + view.rect.w), true);
        dl->AddCircleFilled(c, ring, U32(color, 0.10f + 0.15f * closeness), 32);
        dl->AddCircle(c, ring, U32(color, 0.45f + 0.5f * closeness), 32, 3.0f);
        dl->AddCircleFilled(c, onButton ? 7.0f : 5.0f, U32(onButton ? color : col::Text, 0.95f), 20);
        dl->PopClipRect(); // never past the card's edge
    }
    ImGui::End();
}

} // namespace panel
