// The wrist display and the watch's cards: add-on lines, the watch face, the performance card.

#include "panel.h"

#include <cstdlib>
#include <unordered_map>

namespace panel {

static ImVec4 HudColor(uint32_t rgb)
{
    if (!rgb)
        return col::Text;
    return ImVec4(((rgb >> 16) & 255) / 255.0f, ((rgb >> 8) & 255) / 255.0f, (rgb & 255) / 255.0f, 1.0f);
}

static const ImVec4 kIce(0.72f, 0.85f, 0.91f, 1.0f);       // small caps labels on the wrist
static const ImVec4 kCardFill(0.075f, 0.07f, 0.165f, 0.95f); // wrist card body

// Hand-inked outline of a rounded rectangle, like the mockup's: not one smooth line but short
// pieces (12-30 px) that each sit a few pixels in or out from the true edge, so the outline
// steps and breaks into blocks, with now and then a tiny gap and pieces of slightly different
// weight. Built once per size and reused every frame. `seed` gives each shape its own pattern.
struct InkShape
{
    std::vector<ImVec2> from, to;
    std::vector<float> weight;
};

static const InkShape& InkPieces(float w, float h, float radius, int seed)
{
    static std::unordered_map<uint64_t, InkShape> cache;
    const uint64_t key = (static_cast<uint64_t>(std::lround(w)) & 0xFFFF) << 48 | (static_cast<uint64_t>(std::lround(h)) & 0xFFFF) << 32 |
                         (static_cast<uint64_t>(std::lround(radius)) & 0xFF) << 16 | (static_cast<uint64_t>(seed) & 0xFFFF);
    if (cache.size() > 256)
        cache.clear(); // sizes that stopped being used (a resized card) don't pile up
    InkShape& shape = cache[key];
    if (!shape.from.empty())
        return shape;
    const float r = std::min(radius, std::min(w, h) * 0.5f);
    std::vector<ImVec2> pts, normals; // the true edge every ~3 px, and which way is out
    auto add = [&](float x, float y, float nx, float ny) {
        pts.push_back(ImVec2(x, y));
        normals.push_back(ImVec2(nx, ny));
    };
    auto edge = [&](ImVec2 a, ImVec2 b, ImVec2 n) {
        const float len = std::hypot(b.x - a.x, b.y - a.y);
        const int steps = std::max(1, static_cast<int>(len / 3.0f));
        for (int i = 0; i < steps; ++i)
            add(a.x + (b.x - a.x) * i / steps, a.y + (b.y - a.y) * i / steps, n.x, n.y);
    };
    auto corner = [&](ImVec2 c, float a0) {
        const int steps = std::max(3, static_cast<int>(1.5707963f * r / 3.0f));
        for (int i = 0; i < steps; ++i) {
            const float a = a0 + 1.5707963f * i / steps;
            add(c.x + std::cos(a) * r, c.y + std::sin(a) * r, std::cos(a), std::sin(a));
        }
    };
    edge(ImVec2(r, 0), ImVec2(w - r, 0), ImVec2(0, -1));
    corner(ImVec2(w - r, r), -1.5707963f);
    edge(ImVec2(w, r), ImVec2(w, h - r), ImVec2(1, 0));
    corner(ImVec2(w - r, h - r), 0.0f);
    edge(ImVec2(w - r, h), ImVec2(r, h), ImVec2(0, 1));
    corner(ImVec2(r, h - r), 1.5707963f);
    edge(ImVec2(0, h - r), ImVec2(0, r), ImVec2(-1, 0));
    corner(ImVec2(r, r), 3.1415927f);
    const int n = static_cast<int>(pts.size());
    uint32_t rng = 2463534242u + static_cast<uint32_t>(seed) * 977u;
    auto rnd = [&]() {
        rng = rng * 1664525u + 1013904223u;
        return static_cast<float>(rng >> 8) / 16777216.0f;
    };
    float off = 0; // the edge drifts in and out in small steps from one piece to the next
    for (int i = 0; i < n;) {
        const bool tiny = std::min(w, h) < 70.0f; // chips: shorter pieces, smaller steps, so corners stay round
        int j = i + (tiny ? 3 + static_cast<int>(rnd() * 3.0f) : 7 + static_cast<int>(rnd() * 8.0f)); // 21-45 px long (9-18 on small shapes)
        if (n - j < (tiny ? 4 : 8))
            j = n; // don't leave a stub at the end
        // A piece is a straight chord, so around a corner it must stay short: end it once the edge has turned ~20 degrees.
        while (j > i + 1) {
            const ImVec2& turned = normals[j % n];
            if (normals[i].x * turned.x + normals[i].y * turned.y >= 0.94f)
                break;
            --j;
        }
        const float step = tiny ? 0.5f : 0.9f, limit = tiny ? 1.0f : 1.8f;
        off = std::clamp(off + (static_cast<int>(rnd() * 3.0f) - 1) * step, -limit, limit);
        const ImVec2 a = ImVec2(pts[i].x + normals[i].x * off, pts[i].y + normals[i].y * off);
        const int jj = j % n;
        ImVec2 b = ImVec2(pts[jj].x + normals[jj].x * off, pts[jj].y + normals[jj].y * off);
        if (j < n && rnd() < 0.1f) { // now and then a hairline gap before the next piece
            b.x -= (b.x - a.x) * 0.1f;
            b.y -= (b.y - a.y) * 0.1f;
        }
        shape.from.push_back(a);
        shape.to.push_back(b);
        shape.weight.push_back(0.92f + 0.16f * rnd());
        i = j;
    }    return shape;
}
// A texture tiled over a rectangle (`tilePx` per repeat), rounded like the card under it. One
// quad plus two callbacks that switch to the wrapping sampler and back; nothing is drawn
// until the sampler exists.
static void DrawTiled(ImDrawList* dl, ImTextureID tex, ImVec2 a, ImVec2 b, float tilePx, ImU32 tint, float rounding, ImVec2 shift = ImVec2(0, 0))
{
    if (!tex || !TilingReady())
        return;
    dl->AddCallback(UseWrapSampler, nullptr);
    dl->AddImageRounded(ImTextureRef(tex), a, b, shift, ImVec2(shift.x + (b.x - a.x) / tilePx, shift.y + (b.y - a.y) / tilePx), tint, rounding);
    dl->AddCallback(ImDrawCallback_ResetRenderState, nullptr);
}

static void InkRect(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius, ImU32 color, float thickness, int seed)
{
    const InkShape& shape = InkPieces(b.x - a.x, b.y - a.y, radius, seed + 4099 * (g_inkFrame % kInkFrames)); // each frame its own drawing
    for (size_t i = 0; i < shape.from.size(); ++i)
        dl->AddLine(ImVec2(a.x + shape.from[i].x, a.y + shape.from[i].y), ImVec2(a.x + shape.to[i].x, a.y + shape.to[i].y), color,
            thickness * shape.weight[i]);
}
// The spiky pill behind the session time: 150 x 66 at scale 1, all spikes the same length and
// evenly spaced, with a notch (not a lone spike) at each end. Built once.
static const std::vector<ImVec2>& BurstPoints()
{
    static std::vector<ImVec2> pts;
    if (!pts.empty())
        return pts;
    const float b = 22, h = 42, tip = 10, cx = 75, cy = 33;
    const int spikes = 22;
    const float quarter = 1.5707963f * b, total = 2 * 3.1415927f * b + 4 * h;
    auto at = [&](float s, float out[4]) { // position and outward direction, s along the outline from the right end's middle
        s = std::fmod(s, total);
        if (s < quarter) {
            const float t = s / b;
            out[0] = h + b * std::cos(t), out[1] = b * std::sin(t), out[2] = std::cos(t), out[3] = std::sin(t);
            return;
        }
        s -= quarter;
        if (s < 2 * h) {
            out[0] = h - s, out[1] = b, out[2] = 0, out[3] = 1;
            return;
        }
        s -= 2 * h;
        if (s < 3.1415927f * b) {
            const float t = 1.5707963f + s / b;
            out[0] = -h + b * std::cos(t), out[1] = b * std::sin(t), out[2] = std::cos(t), out[3] = std::sin(t);
            return;
        }
        s -= 3.1415927f * b;
        if (s < 2 * h) {
            out[0] = -h + s, out[1] = -b, out[2] = 0, out[3] = -1;
            return;
        }
        s -= 2 * h;
        const float t = 4.7123890f + s / b;
        out[0] = h + b * std::cos(t), out[1] = b * std::sin(t), out[2] = std::cos(t), out[3] = std::sin(t);
    };
    for (int j = 0; j < 2 * spikes; ++j) {
        float o[4];
        at(total * j / (2 * spikes), o);
        const float push = j % 2 ? tip : -2.0f; // odd: spike, even: valley (the ends are valleys)
        pts.push_back(ImVec2(cx + o[0] + o[2] * push, cy + o[1] + o[3] * push));
    }
    return pts;
}

// The burst centered on `c`, `scale` times its 150 x 66 size.
static void DrawBurst(ImDrawList* dl, ImVec2 c, float scale, const ImVec4& color)
{
    const std::vector<ImVec2>& base = BurstPoints();
    ImVec2 pts[64];
    const int n = std::min<int>(static_cast<int>(base.size()), 64);
    for (int i = 0; i < n; ++i)
        pts[i] = ImVec2(c.x + (base[i].x - 75.0f) * scale, c.y + (base[i].y - 33.0f) * scale);
    dl->AddConcavePolyFilled(pts, n, U32(color));
}

// A round button: lit fill while pressed/hovered/active, pale ring (lime when hovered).
static void DrawRoundButton(ImDrawList* dl, ImVec2 c, float r, const ImVec4& tint, bool active, bool hover, bool pressed, float fade = 1.0f)
{
    dl->AddCircleFilled(c, r, U32(tint, (pressed ? 0.4f : active ? 0.22f : hover ? 0.16f : 0.0f) * fade), 40);
    dl->AddCircle(c, r - 1.5f, U32(hover || pressed ? col::Good : tint, (active || hover || pressed ? 1.0f : 0.85f) * fade), 40,
        hover || pressed ? 3.5f : 2.6f);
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
            const ImVec4 c = line.color ? color : col::Text;
            dl->AddRectFilled(a, b, U32(col::Ink, 0.9f), h * 0.5f);
            if (hover || pressed)
                dl->AddRectFilled(a, b, U32(col::Good, pressed ? 0.35f : 0.2f), h * 0.5f);
            dl->AddRect(a, b, U32(hover || pressed ? col::Good : c, 0.95f), h * 0.5f, 0, hover || pressed ? 3.5f : 2.6f);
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
            const ImVec4 c = line.color ? color : kIce;
            AddSpacedText(dl, g_fonts.semibold, px, ImVec2(x + (width - tw) * 0.5f, y), U32(c), upper, spacing);
        }
        return th + 8 * s;
    }
    if (line.style == "badge") {
        // A tinted pill with a dot: for events (helicopter called, you died...).
        const ImVec2 ts = g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, line.text.c_str());
        const float padX = 16 * s, padY = 4 * s, dot = 5 * s * line.size;
        const float w = ts.x + 2 * padX + dot * 2 + 10 * s, h = ts.y + 2 * padY;
        if (dl) {
            const ImVec4 c = line.color ? color : col::Warn;
            const ImVec2 a(x + (width - w) * 0.5f, y + 3 * s), b(a.x + w, a.y + h);
            dl->AddRectFilled(a, b, U32(c), h * 0.5f); // solid, dark text and dot on it
            dl->AddCircleFilled(ImVec2(a.x + padX + dot, a.y + h * 0.5f), dot, U32(col::Ink));
            dl->AddText(g_fonts.semibold, px, ImVec2(a.x + padX + dot * 2 + 10 * s, a.y + padY), U32(col::Ink), line.text.c_str());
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
                const ImVec4 c = line.color ? color : col::Warn;
                for (const auto& [chip, w] : row) {
                    dl->AddRectFilled(ImVec2(cx, cy), ImVec2(cx + w, cy + chipH), U32(c), chipH * 0.5f); // solid, dark text
                    dl->AddText(g_fonts.semibold, px, ImVec2(cx + padX, cy + padY), U32(col::Ink), chip->c_str());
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
    // Plain text; big lines (the timer) in bold. One draw each: no glow copies.
    const bool big = line.size >= 1.5f;
    ImFont* font = big ? g_fonts.bold : g_fonts.regular;
    const ImVec2 ts = font->CalcTextSizeA(px, FLT_MAX, 0.0f, line.text.c_str());
    if (dl)
        dl->AddText(font, px, ImVec2(x + (width - ts.x) * 0.5f, y), U32(color), line.text.c_str());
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
    // A flat dark body with a hand-inked pale outline (no glow, no blur). Grabbable (SteamVR
    // menu open, other hand close): lime and a bit thicker; held: periwinkle and thicker still.
    const float radius = 30.0f;
    dl->AddRectFilled(a, b, U32(kCardFill), radius);
    DrawTiled(dl, ui.texDots, a, b, 12.0f, U32(col::Pale, 0.09f), radius); // halftone dots, one tiled quad
    const ImVec4& edge = ui.wristGrabbed ? col::Accent2 : ui.wristHot ? col::Good : col::Pale;
    InkRect(dl, a, b, radius, U32(edge), ui.wristGrabbed ? 5.0f : ui.wristHot ? 4.5f : 3.6f, 1);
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
    // Flat discs: a dim slate (lime for play/pause); a lime ring while pointed at.
    const float alpha = enabled ? 1.0f : 0.3f;
    if (which == 1)
        dl->AddCircleFilled(c, r, U32(col::Good, (pressed ? 0.8f : 1.0f) * alpha), 40);
    else
        dl->AddCircleFilled(c, r, U32(col::Track, (pressed ? 1.0f : hover ? 0.85f : 0.7f) * alpha), 40);
    if (hover || pressed)
        dl->AddCircle(c, r - 1.5f, U32(which == 1 ? col::Text : col::Good, alpha), 40, 3.5f);
    const ImU32 ic = U32(which == 1 ? col::Ink : col::Text, alpha);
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
    if (dl)
        dl->AddText(g_fonts.bold, timePx, ImVec2(p.x, y), U32(col::Text), w.time.c_str());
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
                    const ImVec4 tint = gray ? col::Dim : b.color ? HudColor(b.color) : b.active ? col::Good : col::Text;
                    const float fade = gray ? 0.55f : 1.0f;
                    DrawRoundButton(dl, bc, r, tint, b.active, hover, pressed, fade);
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
        const float burstW = 150, burstGap = 14;
        if (dl && !w.session.empty() && left - burstGap - burstW > p.x + ts.x + 12) { // (hidden when the buttons crowd it)
            // Time in VR this session: a spiky coral tag just left of the buttons,
            //   IN VR
            //   1h 23m
            const float labelPx = 13, valuePx = 25, cxs = left - burstGap - burstW * 0.5f;
            DrawBurst(dl, ImVec2(cxs, c.y), 1.0f, col::Warn);
            const float lw = SpacedTextWidth(g_fonts.semibold, labelPx, "IN VR", labelPx * 0.16f);
            const ImVec2 vs = g_fonts.bold->CalcTextSizeA(valuePx, FLT_MAX, 0.0f, w.session.c_str());
            const float top = c.y - (labelPx * 1.1f + vs.y * 0.85f) * 0.5f;
            AddSpacedText(dl, g_fonts.semibold, labelPx, ImVec2(cxs - lw * 0.5f, top), U32(col::Ink), "IN VR", labelPx * 0.16f);
            dl->AddText(g_fonts.bold, valuePx, ImVec2(cxs - vs.x * 0.5f, top + labelPx * 1.1f), U32(col::Ink), w.session.c_str());
        }
        if (dl) {
            const bool open = ui.wrist.cards[kCardStats].open, hover = ui.watchHover == 3, pressed = ui.watchPress == 3;
            const ImVec4 tint = open ? col::Good : col::Text;
            DrawRoundButton(dl, c, r, tint, open, hover, pressed);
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
        y += 16;
        const float blockX = 16, blockY = 14; // inside the dark block with its inked outline
        const float r = 28, gap = 12, buttonsW = 6 * r + 2 * gap;
        const float textW = width - 2 * blockX - buttonsW - 20;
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
        const float rowTop = y + blockY;
        if (dl) {
            const ImVec2 a(p.x, y), z(p.x + width, y + rowH + 2 * blockY);
            dl->AddRectFilled(a, z, U32(col::Ink, 0.92f), 22);
            InkRect(dl, a, z, 22, U32(col::Pale), 3.0f, 2);
            float ty = rowTop + (rowH - textH) * 0.5f;
            const float tx = p.x + blockX;
            if (!app.empty()) {
                AddSpacedText(dl, g_fonts.semibold, appPx, ImVec2(tx, ty), U32(col::Warn), app, appPx * 0.14f);
                ty += appH;
            }
            dl->AddText(g_fonts.semibold, titlePx, ImVec2(tx, ty), U32(col::Text), title.c_str());
            ty += titleH;
            if (!artist.empty())
                dl->AddText(g_fonts.regular, artistPx, ImVec2(tx, ty), U32(col::Dim), artist.c_str());
        }
        const bool enabled[3] = { w.media.canPrevious, w.media.canPlayPause, w.media.canNext };
        for (int i = 0; i < 3; ++i) {
            const ImVec2 c(p.x + width - blockX - buttonsW + r + i * (2 * r + gap), rowTop + rowH * 0.5f);
            ui.watchButtons[i] = enabled[i] ? ImVec4(c.x - r, c.y - r, c.x + r, c.y + r) : ImVec4(0, 0, 0, 0);
            if (dl)
                DrawMediaButton(dl, i, c, r, w.media.playing, enabled[i], ui.watchHover == i, ui.watchPress == i);
        }
        y += rowH + 2 * blockY;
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
                dl->AddRectFilled(a, z, U32(col::Ink, 0.92f), h * 0.32f);
                InkRect(dl, a, z, h * 0.32f, U32(col::Pale), 2.6f, 3 + static_cast<int>(i));
                // The level bar along the bottom, inside the chip's rounding.
                const float inset = h * 0.3f, by = z.y - 8 * scale;
                dl->AddRectFilled(ImVec2(a.x + inset, by), ImVec2(z.x - inset, by + 4 * scale), U32(col::Track), 2);
                dl->AddRectFilled(ImVec2(a.x + inset, by), ImVec2(a.x + inset + (cw - 2 * inset) * std::clamp(b.level, 0.0f, 1.0f), by + 4 * scale),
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
    static double openAt[kCardCount]; // when each card appeared (0: not open)
    if (!ui.wrist.watch || !ui.wrist.cards[kind].open) {
        openAt[kind] = 0;
        g_cardAppearing[kind] = false;
        return;
    }
    const double now = ImGui::GetTime();
    if (openAt[kind] <= 0)
        openAt[kind] = std::max(now, 1e-6);
    // Appearing: a CRT turn-on lasting kAppearTime. Test hook: FVR_FXTIME freezes it at that second.
    float fxT = g_cardFx ? static_cast<float>(now - openAt[kind]) : 99.0f;
    if (const char* forced = std::getenv("FVR_FXTIME"))
        fxT = static_cast<float>(std::atof(forced));
    g_cardAppearing[kind] = fxT < kAppearTime; // the overlay loop redraws the card every frame while this is set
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
    view.rect = ImVec4(pad, top - origin.y, W - pad, bottom - origin.y);
    const float midY = (top + bottom) * 0.5f;
    if (fxT < kSpark) { // a bright spark opening from the middle: glow in layers, white core, a flare, a bit of static
        const float half = (W - 2 * pad) * 0.5f * std::max(0.08f, fxT / kSpark);
        const float cx = origin.x + W * 0.5f;
        DrawTiled(dl, ui.texNoise, ImVec2(cx - half - 24, midY - 30), ImVec2(cx + half + 24, midY + 30), 128.0f, U32(col::Text, 0.3f), 20.0f,
            ImVec2(std::fmod(static_cast<float>(now) * 7.31f, 1.0f), std::fmod(static_cast<float>(now) * 3.77f, 1.0f)));
        const float glow[5][2] = { { 90.0f, 0.12f }, { 60.0f, 0.2f }, { 38.0f, 0.3f }, { 22.0f, 0.5f }, { 12.0f, 0.75f } };
        for (const auto& g : glow)
            dl->AddRectFilled(ImVec2(cx - half - 16, midY - g[0] * 0.5f), ImVec2(cx + half + 16, midY + g[0] * 0.5f), U32(g[0] > 30.0f ? col::Warn : col::Good, g[1]), g[0] * 0.5f);
        dl->AddRectFilled(ImVec2(cx - half, midY - 4.0f), ImVec2(cx + half, midY + 4.0f), U32(col::Text), 4.0f);
        const float flare = 1.0f - fxT / kSpark;
        dl->AddRectFilled(ImVec2(cx - 3.0f, midY - 80.0f), ImVec2(cx + 3.0f, midY + 80.0f), U32(col::Text, 0.95f * flare), 3.0f); // star flare
        dl->AddRectFilled(ImVec2(cx - 14.0f, midY - 14.0f), ImVec2(cx + 14.0f, midY + 14.0f), U32(col::Text, 0.9f * flare), 14.0f);
        ImGui::End();
        return;
    }
    const int firstVertex = dl->VtxBuffer.Size;
    if (fxT < kAppearTime) {
        // A soft halo behind the card: stacked translucent rounded shapes, each a bit bigger and
        // fainter (a few quads; no blur). It is drawn inside the range that gets squashed and
        // torn, so it follows the card, and it stays within the card's texture margin (26 px).
        const float phase = fxT < kSquash ? 0.0f : std::min(1.0f, (fxT - kSquash) / (kAppearTime - kSquash) * 2.0f);
        const ImVec4 halo(col::Warn.x + (col::Good.x - col::Warn.x) * phase, col::Warn.y + (col::Good.y - col::Warn.y) * phase,
            col::Warn.z + (col::Good.z - col::Warn.z) * phase, 1.0f);
        const float haloFade = fxT < kSquash ? 1.0f : 0.3f + 0.7f * (1.0f - (fxT - kSquash) / (kAppearTime - kSquash));
        for (int i = 6; i >= 1; --i) {
            const float grow = i * 3.6f; // up to 21.6 px
            dl->AddRectFilled(ImVec2(origin.x + pad - grow, top - grow), ImVec2(origin.x + W - pad + grow, bottom + grow), U32(halo, 0.075f * haloFade),
                30.0f + grow);
        }
    }
    DrawHudCard(dl, ImVec2(origin.x + pad, top), ImVec2(origin.x + W - pad, bottom), ui);
    const int splitVertex = dl->VtxBuffer.Size, splitIndex = dl->IdxBuffer.Size; // the RGB split copies what is drawn from here on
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
    if (fxT < kAppearTime) {
        const float left = origin.x + pad, right = origin.x + W - pad;
        const bool squash = fxT < kSquash;
        const float k = std::max(0.08f, (fxT - kSpark) / (kSquash - kSpark)); // how open the squashed card is (squash phase)
        const float fade = squash ? 1.0f : 1.0f - (fxT - kSquash) / (kAppearTime - kSquash); // 1 -> 0 over the tear
        const float tearDx = 44.0f * fade;
        const float pop = squash ? 1.0f + 0.05f * k : 1.0f + 0.05f * fade * fade; // overshoots a little wider, then settles
        const float midX = origin.x + W * 0.5f;
        const float tearY = top + (bottom - top) * 0.45f;
        unsigned seed = static_cast<unsigned>(now * 997.0) * 2654435761u + static_cast<unsigned>(kind);
        auto rnd = [&]() {
            seed = seed * 1664525u + 1013904223u;
            return static_cast<float>(seed >> 8) / 16777216.0f;
        };
        // 1. Bend what was drawn: squashed toward the middle line; then every band of rows
        //    (14 px) slides sideways by its own random amount, like a bad TV signal, with one
        //    big tear at tearY.
        constexpr int kBands = 64;
        float bandShift[kBands];
        for (float& s : bandShift)
            s = rnd() < 0.5f ? (rnd() - 0.5f) * 2.0f * tearDx * 0.6f : 0.0f;
        for (int i = firstVertex; i < dl->VtxBuffer.Size; ++i) {
            ImDrawVert& v = dl->VtxBuffer[i];
            v.pos.x = midX + (v.pos.x - midX) * pop;
            if (squash) {
                v.pos.y = midY + (v.pos.y - midY) * k;
            } else {
                const int band = std::clamp(static_cast<int>((v.pos.y - origin.y) / 14.0f), 0, kBands - 1);
                v.pos.x += bandShift[band] + (v.pos.y < tearY ? tearDx * 0.6f : -tearDx * 0.5f);
            }
        }
        // 2. RGB split: the text and buttons again, left in red and right in cyan.
        const int nV = dl->VtxBuffer.Size - splitVertex, nI = dl->IdxBuffer.Size - splitIndex;
        if (nV > 0 && nI > 0 && dl->VtxBuffer.Size + 2 * nV < 60000) {
            const std::vector<ImDrawVert> vs(dl->VtxBuffer.Data + splitVertex, dl->VtxBuffer.Data + splitVertex + nV);
            const std::vector<ImDrawIdx> is(dl->IdxBuffer.Data + splitIndex, dl->IdxBuffer.Data + splitIndex + nI);
            const float spread = squash ? 16.0f : 3.0f + 14.0f * fade;
            for (int c = 0; c < 2; ++c) {
                dl->PrimReserve(nI, nV);
                const ImDrawIdx base = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
                const uint32_t rgb = c == 0 ? IM_COL32(255, 40, 80, 0) : IM_COL32(40, 230, 255, 0);
                for (int j = 0; j < nV; ++j) {
                    ImDrawVert w = vs[j];
                    w.pos.x += c == 0 ? -spread : spread;
                    w.col = rgb | (static_cast<uint32_t>(((w.col >> 24) & 255) * 0.8f) << 24);
                    dl->_VtxWritePtr[j] = w;
                }
                for (int j = 0; j < nI; ++j)
                    dl->_IdxWritePtr[j] = static_cast<ImDrawIdx>(is[j] - splitVertex + base);
                dl->_VtxWritePtr += nV;
                dl->_IdxWritePtr += nI;
                dl->_VtxCurrentIdx += nV;
            }
        }
        // 3. Static, only inside the card's own shape and see-through: a thin veil of speckle
        //    everywhere, heavier in a few bands that jump around, so the card shows through.
        const float cTop = squash ? midY - (bottom - top) * k * 0.5f : top, cBottom = squash ? midY + (bottom - top) * k * 0.5f : bottom;
        const float sx = squash ? 0.0f : bandShift[0] * 0.0f; // (the static stays with the card's frame, the content slides under it)
        const ImVec2 ca(left + sx, cTop), cb(right + sx, cBottom);
        const float veil = squash ? 0.35f : 0.12f + 0.2f * fade;
        // Flashes: white when the card opens, a pale one when the tear starts.
        const float flashOpen = squash ? std::max(0.0f, 1.0f - (fxT - kSpark) / 0.035f) : 0.0f;
        const float flashTear = squash ? 0.0f : std::max(0.0f, 1.0f - (fxT - kSquash) / 0.035f);
        if (flashOpen + flashTear > 0.0f)
            dl->AddRectFilled(ca, cb, U32(col::Text, 0.7f * flashOpen + 0.4f * flashTear), 20.0f);
        DrawTiled(dl, ui.texNoise, ca, cb, 128.0f, U32(col::Text, veil), 20.0f, ImVec2(rnd(), rnd()));
        const int heavyBands = squash ? 2 : 4;
        for (int i = 0; i < heavyBands; ++i) {
            const float bh = 10.0f + rnd() * 34.0f;
            const float by = ca.y + rnd() * std::max(1.0f, cb.y - ca.y - bh);
            dl->PushClipRect(ImVec2(ca.x, by), ImVec2(cb.x, std::min(by + bh, cb.y)), true);
            DrawTiled(dl, ui.texNoise, ca, cb, 64.0f, U32(col::Text, 0.75f * (0.4f + 0.6f * fade)), 20.0f, ImVec2(rnd(), rnd()));
            dl->PopClipRect();
        }
        for (float y = ca.y + 2.0f; y < cb.y; y += 6.0f) // scanlines, light
            dl->AddRectFilled(ImVec2(ca.x + 6, y), ImVec2(cb.x - 6, std::min(y + 2.0f, cb.y)), U32(ImVec4(0, 0, 0, 1), 0.2f));
        // Thin bars of color riding the card and a few glitch blocks, new every frame.
        const float spanH = std::max(24.0f, cBottom - cTop);
        const ImVec4* barColors[3] = { &col::Warn, &col::Good, &kIce };
        for (int i = 0; i < 5; ++i) {
            const float y = cTop + rnd() * (spanH - 12.0f);
            const float bx = (rnd() - 0.5f) * 2.0f * tearDx; // bars overshoot the card's sides a little
            dl->AddRectFilled(ImVec2(left + 4 + bx, y), ImVec2(right - 4 + bx, y + (i % 3 == 0 ? 10.0f : i % 3 == 1 ? 6.0f : 3.0f)),
                U32(*barColors[i % 3], 0.95f));
        }
        for (int i = 0; i < 8; ++i) {
            const float bw = 30.0f + rnd() * 120.0f, bh = 6.0f + rnd() * 18.0f;
            const float x = left + rnd() * (right - left - bw), y = cTop + rnd() * std::max(1.0f, spanH - bh);
            dl->AddRectFilled(ImVec2(x, y), ImVec2(x + bw, y + bh), U32(i % 3 == 0 ? col::Warn : i % 3 == 1 ? col::Good : col::Accent2, 0.75f * fade + 0.15f));
        }
    }    for (int hand = 0; hand < 2; ++hand) { // each hand's pointer, as on the watch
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
