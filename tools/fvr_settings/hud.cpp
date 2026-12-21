// The wrist display and the watch's cards: add-on lines, the watch face, the performance card.

#include "panel.h"
#include "alerts.h"
#include "dock.h"
#include "desk.h"
#include "thumbs.h"

static constexpr float kPi = 3.14159265f;

// A text size from a mockup (CSS: the em) as ImGui's, which is the whole line's height: 1.33 em for Segoe UI. Without it text
// comes out a quarter too small.
static constexpr float Em(float css) { return css * 1.33f; }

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
// A comic-book explosion behind a card landing on the watch: coral spikes, each with a pale-blue
// core inside it, radiating from the card's middle and sticking out past its edges by
// `grow` times their length. Deliberately uneven: random spacing, random lengths, a few spikes
// far longer than the rest. `seed` picks the shape (change it to make it flicker). Tips stay
// inside `lo`..`hi` (the card's image, minus a little), so none are cut off at its edge.
static void DrawExplosion(ImDrawList* dl, ImVec2 c, float halfW, float halfH, float grow, float alpha, unsigned seed, ImVec2 lo, ImVec2 hi)
{
    auto rnd = [&seed]() {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(seed >> 8) / 16777216.0f;
    };
    // how far the card's edge is from its middle in direction `a`
    auto edge = [&](float a) {
        const float ca = std::fabs(std::cos(a)), sa = std::fabs(std::sin(a));
        return std::min(ca > 1e-4f ? halfW / ca : 1e9f, sa > 1e-4f ? halfH / sa : 1e9f);
    };
    // how far a ray from the middle can go in direction `a` before leaving lo..hi
    auto room = [&](float a) {
        const float dx = std::cos(a), dy = std::sin(a);
        float r = 1e9f;
        if (dx > 1e-4f) r = std::min(r, (hi.x - c.x) / dx);
        if (dx < -1e-4f) r = std::min(r, (lo.x - c.x) / dx);
        if (dy > 1e-4f) r = std::min(r, (hi.y - c.y) / dy);
        if (dy < -1e-4f) r = std::min(r, (lo.y - c.y) / dy);
        return r;
    };
    // One set of spikes: the coral burst, and the pale one nested inside it along the same rays
    // (each pale spike a shorter, lighter core of its coral one).
    constexpr int n = 17;
    float steps[n], sum = 0;
    for (int i = 0; i < n; ++i)
        sum += steps[i] = 0.35f + rnd() * rnd() * 2.0f; // mostly close together, now and then a wide gap
    ImVec2 outer[2 * n], core[n][3];
    float a = rnd() * 6.2831853f;
    for (int i = 0; i < n; ++i) {
        const float span = steps[i] / sum * 6.2831853f;
        const float valley = a, tipA = a + span * (0.25f + 0.5f * rnd()); // lopsided spikes
        float len = 22 + 70 * rnd() * rnd();
        if (rnd() < 0.22f)
            len = 110 + 80 * rnd(); // a big one
        // (where there's little room, as at the sides and bottom, it's cut to a random part of it:
        // pointed and uneven, never a row of tips flat against the edge)
        const float e = edge(tipA), fit = e + std::max(0.0f, room(tipA) - e) * (0.45f + 0.5f * rnd());
        const float rv = edge(valley) - 14, rt = std::min(e + len * grow, fit);
        const float ri = e + (rt - e) * (0.38f + 0.14f * rnd()); // the pale core reaches under half as far out
        const ImVec2 dv(std::cos(valley), std::sin(valley)), dt(std::cos(tipA), std::sin(tipA));
        outer[2 * i] = ImVec2(c.x + dv.x * rv, c.y + dv.y * rv);
        outer[2 * i + 1] = ImVec2(c.x + dt.x * rt, c.y + dt.y * rt);
        // the core: a narrower spike, its base halfway in from each side of the coral one's
        const float baseL = valley + (tipA - valley) * 0.5f, baseR = tipA + (valley + span - tipA) * 0.5f;
        const float rl = edge(baseL) - 14, rr = edge(baseR) - 14;
        core[i][0] = ImVec2(c.x + std::cos(baseL) * rl, c.y + std::sin(baseL) * rl);
        core[i][1] = ImVec2(c.x + dt.x * ri, c.y + dt.y * ri);
        core[i][2] = ImVec2(c.x + std::cos(baseR) * rr, c.y + std::sin(baseR) * rr);
        a += span;
    }
    dl->AddConcavePolyFilled(outer, 2 * n, U32(col::Warn, alpha));
    for (const auto& tri : core)
        dl->AddTriangleFilled(tri[0], tri[1], tri[2], U32(ImVec4(0.78f, 0.9f, 0.98f, 1.0f), alpha));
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
            if (a->enabled && !a->hud.empty() && a->catchUp == 0) // (not while it fast-forwards through the log)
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
static bool g_prevWasChips = false;  // ...and chips under chips (another color, say) are spaced like one more row of them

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
            dl->AddText(g_fonts.semibold, px, ImVec2(a.x + padX, CapsY(g_fonts.semibold, px, (a.y + b.y) * 0.5f)), U32(c), line.text.c_str());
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
    // Room around tiles and chips: the same visible gap as between a label and the big timer under it.
    constexpr float kStatsAbove = 10, kStatsBelow = 10, kChipsAbove = 14, kChipsBelow = 13;
    if (line.style == "chips") {
        // Outlined pills that wrap onto as many rows as needed, each row centered.
        const float padX = 22 * s, padY = 6 * s, gap = 10 * s; // roomy, so short words don't look squeezed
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
        float cy = y + (g_prevWasChips ? gap - kChipsBelow * s : kChipsAbove * s);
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
                    dl->AddText(g_fonts.semibold, px, ImVec2(cx + padX, CapsY(g_fonts.semibold, px, cy + chipH * 0.5f)), U32(col::Ink), chip->c_str());
                    cx += w + gap;
                }
            }
            cy += chipH + gap;
        }
        return cy - gap - y + kChipsBelow * s;
    }
    if (line.style == "stats") {
        // Side-by-side tiles, one per chip "Label|value|fraction": small spaced caps over a bold value,
        // and (with a fraction 0..1) a slim bar along the bottom with a glowing head.
        const std::vector<std::string>& chips = line.chips.empty() ? std::vector<std::string>{ line.text } : line.chips;
        const int n = std::clamp(static_cast<int>(chips.size()), 1, 4);
        const float gap = 12 * s, rowW = std::min(width, 470.0f * s); // (one tile too: lines up under a row of them)
        const float tileW = (rowW - gap * (n - 1)) / n;
        const float labelPx = px * 0.62f, valuePx = px * 1.35f, spacing = labelPx * 0.18f;
        const float labelH = g_fonts.semibold->CalcTextSizeA(labelPx, FLT_MAX, 0.0f, "A").y;
        const float valueH = g_fonts.bold->CalcTextSizeA(valuePx, FLT_MAX, 0.0f, "0").y;
        const float pad = 10 * s, barH = 5 * s;
        const float tileH = pad + labelH + 2 * s + valueH * 0.92f + pad + barH + 4 * s;
        if (dl) {
            const ImVec4 c = line.color ? color : col::Accent2;
            float tx = x + (width - rowW) * 0.5f;
            const float ty = y + kStatsAbove * s;
            for (int i = 0; i < n; ++i, tx += tileW + gap) {
                std::string label = chips[i], value, frac;
                if (const size_t bar = label.find('|'); bar != std::string::npos) {
                    value = label.substr(bar + 1);
                    label.resize(bar);
                    if (const size_t bar2 = value.find('|'); bar2 != std::string::npos) {
                        frac = value.substr(bar2 + 1);
                        value.resize(bar2);
                    }
                }
                for (char& ch : label)
                    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
                const ImVec2 a(tx, ty), b(tx + tileW, ty + tileH);
                const float r = 14 * s;
                // Like the battery chips: dark fill, the hand-inked pale outline.
                dl->AddRectFilled(a, b, U32(col::Ink, 0.92f), r);
                InkRect(dl, a, b, r, U32(col::Pale), 2.6f, 11 + i);
                const float lw = SpacedTextWidth(g_fonts.semibold, labelPx, label, spacing);
                AddSpacedText(dl, g_fonts.semibold, labelPx, ImVec2(tx + (tileW - lw) * 0.5f, ty + pad), U32(col::Dim), label, spacing);
                const ImVec2 vs = g_fonts.bold->CalcTextSizeA(valuePx, FLT_MAX, 0.0f, value.c_str());
                dl->AddText(g_fonts.bold, valuePx, ImVec2(tx + (tileW - vs.x) * 0.5f, ty + pad + labelH + 2 * s - valueH * 0.08f), U32(c),
                    value.c_str());
                const ImVec2 ba(tx + 14 * s, b.y - pad - barH + 2 * s), bb(b.x - 14 * s, ba.y + barH);
                if (!frac.empty()) { // (no fraction: no bar at all, not an empty track)
                    dl->AddRectFilled(ba, bb, U32(col::Track), barH * 0.5f);
                    const float f = std::clamp(static_cast<float>(atof(frac.c_str())), 0.0f, 1.0f);
                    const float head = ba.x + (bb.x - ba.x) * f;
                    if (head > ba.x + barH)
                        dl->AddRectFilled(ba, ImVec2(head, bb.y), U32(c), barH * 0.5f);
                    const ImVec2 hc(std::max(head, ba.x + barH * 0.5f), (ba.y + bb.y) * 0.5f);
                    dl->AddCircleFilled(hc, barH * 1.9f, U32(c, 0.22f), 20);
                    dl->AddCircleFilled(hc, barH * 0.95f, U32(col::Text), 16);
                }
            }
        }
        return kStatsAbove * s + tileH + kStatsBelow * s;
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
    // Big lines: the font leaves empty room above the digits; pull them up into it.
    const float lift = big ? ts.y * 0.2f : 0.0f;
    if (dl)
        dl->AddText(font, px, ImVec2(x + (width - ts.x) * 0.5f, y - lift), U32(color), line.text.c_str());
    return big ? ts.y * 0.94f - lift + 4 * s : ts.y;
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
        g_prevWasButton = g_prevWasChips = false;
        for (const addons::HudLine& line : *lines) {
            y += DrawHudLine(line, dl, p.x, y, width, scale);
            g_prevWasButton = line.style == "button";
            g_prevWasChips = line.style == "chips";
        }
    }
    g_buttonSink.addon = nullptr;
    return y - p.y;
}

// A card's inked outline. Grabbable (SteamVR menu open, other hand close): lime and a bit thicker; held: periwinkle.
static void DrawHudEdge(ImDrawList* dl, ImVec2 a, ImVec2 b, const Ui& ui, float radius)
{
    const ImVec4& edge = ui.wristGrabbed ? col::Accent2 : ui.wristHot ? col::Good : col::Pale;
    InkRect(dl, a, b, radius, U32(edge), ui.wristGrabbed ? 5.0f : ui.wristHot ? 4.5f : 3.6f, 1);
}


// One wrist-display card: soft glow, dark glassy body, edge (brighter and thicker while a
// hand can grab it / holds it) and a lit notch in the middle of the top edge.
static void DrawHudCard(ImDrawList* dl, ImVec2 a, ImVec2 b, const Ui& ui, float radius = 30.0f, bool edgeToo = true)
{
    // A flat dark body with a hand-inked pale outline (no glow, no blur). Grabbable (SteamVR
    // menu open, other hand close): lime and a bit thicker; held: periwinkle and thicker still.
    dl->AddRectFilled(a, b, U32(kCardFill), radius);
    DrawTiled(dl, ui.texDots, a, b, 12.0f, U32(col::Pale, 0.09f), radius); // halftone dots, one tiled quad
    if (edgeToo)
        DrawHudEdge(dl, a, b, ui, radius);
}

// ---- The square style shared by the watch's cards (docs/mockups/cards1-3, sound2, keys1; 2026-12-20): a bold title,
// square dark buttons, and boxes with a colored edge and a solid shadow offset down-right.
static const ImVec4 kSqFill(0.165f, 0.137f, 0.251f, 1.0f);  // #2a2340, buttons and plain boxes
static const ImVec4 kSqHover(0.235f, 0.204f, 0.345f, 1.0f); // #3c3458, ...pointed at
static const ImVec4 kSqWell(0.051f, 0.039f, 0.094f, 1.0f);  // #0d0a18, inside an outlined box
static const ImVec4 kSqLabel(0.725f, 0.71f, 0.824f, 1.0f);  // #b9b5d2, labels and second lines
static const ImVec4 kSqWhite(0.945f, 0.933f, 0.988f, 1.0f); // #f1eefc, a filled box's shadow
static const ImVec4 kSqYellow(1.0f, 0.761f, 0.302f, 1.0f);  // #ffc24d
static const ImVec4 kSqRed(1.0f, 0.298f, 0.357f, 1.0f);     // #ff4c5b, "Remove?"
static constexpr float kSqRadius = 9, kSqButtonR = 10, kCardRadius = 20, kHeadH = 54; // (kHeadH: the header row, 40, and the gap under it)

// The shadow an outlined box in color c casts: c mixed 38% into the card's night (#14112b).
static ImVec4 SqShade(const ImVec4& c)
{
    const ImVec4 n(0.078f, 0.067f, 0.169f, 1.0f);
    return ImVec4(n.x + (c.x - n.x) * 0.38f, n.y + (c.y - n.y) * 0.38f, n.z + (c.z - n.z) * 0.38f, c.w);
}

// A box in color c: outlined (dark inside, 3 px edge, a dim shadow of its color) or filled (its color, a white shadow).
// Pointed at, its shadow turns periwinkle and grows; the caller lifts and tilts it (SqLift).
static void SqBox(ImDrawList* dl, ImVec2 a, ImVec2 b, const ImVec4& c, bool filled, bool hover = false, float radius = kSqRadius, float alpha = 1.0f)
{
    const float off = hover ? 6.0f : 4.0f;
    dl->AddRectFilled(ImVec2(a.x + off, a.y + off), ImVec2(b.x + off, b.y + off), U32(hover ? col::Accent2 : filled ? kSqWhite : SqShade(c), alpha), radius);
    if (filled) {
        dl->AddRectFilled(a, b, U32(c, alpha), radius);
    } else {
        dl->AddRectFilled(a, b, U32(kSqWell, alpha), radius);
        dl->AddRect(ImVec2(a.x + 1.5f, a.y + 1.5f), ImVec2(b.x - 1.5f, b.y - 1.5f), U32(c, alpha), radius - 1.5f, 0, 3.0f);
    }
}

// What was drawn since `first`: lifted, tilted and grown a little around the box's middle (a box being pointed at).
static void SqLift(ImDrawList* dl, int first, ImVec2 a, ImVec2 b, float amount = 1.0f)
{
    const ImVec2 c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
    const float ang = -2.0f * kPi / 180.0f * amount, sc = 1.0f + 0.07f * amount, cs = std::cos(ang), sn = std::sin(ang);
    for (int i = first; i < dl->VtxBuffer.Size; ++i) {
        ImVec2& v = dl->VtxBuffer[i].pos;
        const float x = (v.x - c.x) * sc, y = (v.y - c.y) * sc;
        v = ImVec2(c.x + x * cs - y * sn, c.y + x * sn + y * cs - 5.0f * amount);
    }
}

// A square button (the header's, the transport's): dark, lighter with a lime edge while pointed at; `go`: lime (on).
static void SqButton(ImDrawList* dl, ImVec2 a, ImVec2 b, bool hover, bool pressed, bool go = false, float alpha = 1.0f, float radius = kSqButtonR)
{
    const ImVec4& fill = go ? col::Good : hover || pressed ? kSqHover : kSqFill;
    dl->AddRectFilled(a, b, U32(fill, alpha * (pressed ? 0.75f : 1.0f)), radius);
    if (hover || pressed)
        dl->AddRect(ImVec2(a.x - 2, a.y - 2), ImVec2(b.x + 2, b.y + 2), U32(go ? kSqWhite : col::Good, alpha), radius + 2, 0, 2.5f);
}

// A small filled tag beside a title ("5 new", "1 of 24"). Returns its width.
static float SqTag(ImDrawList* dl, ImVec2 at, float cy, const std::string& text, const ImVec4& fill, float px = 20)
{
    const float w = g_fonts.bold->CalcTextSizeA(px, FLT_MAX, 0, text.c_str()).x + 24, h = px * 1.7f;
    if (dl) {
        dl->AddRectFilled(ImVec2(at.x, cy - h * 0.5f), ImVec2(at.x + w, cy + h * 0.5f), U32(fill), 8);
        dl->AddText(g_fonts.bold, px, ImVec2(at.x + 12, CapsY(g_fonts.bold, px, cy)), U32(col::Ink), text.c_str());
    }
    return w;
}

// ---- small animations (2026-12-20, user: "anything that lacks animation that likely should"). Whatever draws one must
// keep frames coming while it plays: g_cardAppearing[card] |= moving on a card (after DrawCardWindow sets it), or
// ui.dockMoving = true on the watch (after DrawTiles sets it).

// 0..1 over `dur` seconds since `at`, easing out (fast, then settling). 1 once it's done, or if `at` is 0.
static float EaseOut(double at, double dur)
{
    if (at <= 0 || dur <= 0)
        return 1;
    const float t = std::clamp(static_cast<float>((media::SteadyNow() - at) / dur), 0.0f, 1.0f);
    return 1 - (1 - t) * (1 - t) * (1 - t);
}

// Something with two sides (a switch, a tile's fill, a row lit while someone talks): when `on` changes for `key`, it
// slides from wherever it is to the other side over `dur`. 0 off .. 1 on; `moving` is set while it's on its way. The
// first time a key is seen it's simply there.
static float Flip(const std::string& key, bool on, double dur, bool& moving)
{
    struct State { bool on; double at; float from; };
    static std::unordered_map<std::string, State> states;
    const auto [it, fresh] = states.try_emplace(key, State{ on, 0.0, on ? 1.0f : 0.0f });
    State& s = it->second;
    const float target = s.on ? 1.0f : 0.0f;
    float value = s.from + (target - s.from) * EaseOut(s.at, dur);
    if (!fresh && on != s.on) { // turned: from here to the other side
        s = { on, media::SteadyNow(), value };
        value = s.from;
    }
    if (s.at > 0 && media::SteadyNow() - s.at < dur)
        moving = true;
    return value;
}

// A message shown on `card` for `life` seconds from `at`: how solid it is now. It fades in (0.15 s) and out (its last
// 0.25 s), with frames booked for both. 1 throughout while `at` is in the future (one held until something's done).
static float MessageFade(int card, double at, double life)
{
    const double now = media::SteadyNow(), age = now - at, outAt = at + life - 0.25;
    if (age < 0)
        return 1;
    const float in = std::clamp(static_cast<float>(age / 0.15), 0.0f, 1.0f), out = std::clamp(static_cast<float>((at + life - now) / 0.25), 0.0f, 1.0f);
    if (in < 1 || (out < 1 && out > 0))
        g_cardAppearing[card] = true;
    else if (now < outAt && (g_cardRedrawAt[card] <= 0 || outAt < g_cardRedrawAt[card]))
        g_cardRedrawAt[card] = outAt; // (wakes it to start fading)
    return std::min(in, out);
}

// Moves what was drawn since vertex `first` down by `dy` and fades it to `alpha` (for a list sliding or fading in).
static void ShiftFade(ImDrawList* dl, int first, float dy, float alpha)
{
    for (int i = first; i < dl->VtxBuffer.Size; ++i) {
        ImDrawVert& v = dl->VtxBuffer[i];
        v.pos.y += dy;
        if (alpha < 1)
            v.col = (v.col & ~IM_COL32_A_MASK) | (static_cast<ImU32>(((v.col >> IM_COL32_A_SHIFT) & 0xFF) * std::clamp(alpha, 0.0f, 1.0f)) << IM_COL32_A_SHIFT);
    }
}

// `text` cut to fit `width` with an ellipsis.
static std::string Ellipsize(ImFont* font, float px, const std::string& text, float width)
{
    if (font->CalcTextSizeA(px, FLT_MAX, 0.0f, text.c_str()).x <= width)
        return text;
    // The longest start (whole UTF-8 characters, trailing spaces dropped) that fits with "…" after it. It only grows with
    // the length, so a binary search over where characters start finds it in a few measures (it used to try every one).
    std::vector<size_t> cuts; // where each character starts: the lengths a start can have (not the whole text: too wide)
    for (size_t i = 0; i < text.size(); ++i)
        if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80)
            cuts.push_back(i);
    auto with = [&](size_t length) {
        while (length > 0 && text[length - 1] == ' ')
            --length;
        return text.substr(0, length) + "\xE2\x80\xA6"; // …
    };
    auto fits = [&](size_t length) { return font->CalcTextSizeA(px, FLT_MAX, 0.0f, with(length).c_str()).x <= width; };
    size_t lo = 0, hi = cuts.size(); // cuts[0..lo) fit as far as we know; cuts[hi..) don't
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (fits(cuts[mid]))
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo > 0 ? with(cuts[lo - 1]) : "\xE2\x80\xA6";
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

// Previous, play / pause or next, `s` half its height.
static void DrawMediaGlyph(ImDrawList* dl, int which, ImVec2 c, float s, bool playing, ImU32 ic)
{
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

constexpr float kLyricPx = 27, kNextLyricPx = 21;

// Two lines for the sung one, one each for the next two: fixed, so nothing jumps as lines change length.
static float LyricsHeight(float lyricPx = kLyricPx, float nextPx = kNextLyricPx)
{
    return 2 * g_fonts.semibold->CalcTextSizeA(lyricPx, FLT_MAX, 0.0f, "A").y + 4 + 2 * g_fonts.regular->CalcTextSizeA(nextPx, FLT_MAX, 0.0f, "A").y + 2;
}

// The line being sung at `pos` seconds and the next two, in `height` from p down. `show`: 0..1, fading in.
static void DrawLyrics(Ui& ui, ImDrawList* dl, ImVec2 p, float width, float height, const lyrics::Result& lyr, double pos, float show, float lyricPx = kLyricPx, float nextPx = kNextLyricPx)
{
    const float lyricLineH = g_fonts.semibold->CalcTextSizeA(lyricPx, FLT_MAX, 0.0f, "A").y;
    const float nextLineH = g_fonts.regular->CalcTextSizeA(nextPx, FLT_MAX, 0.0f, "A").y;
    // A quarter second early: reading takes a moment.
    const double at_s = pos + 0.25;
    const int at = lyrics::LineAt(lyr, at_s);
    const int count = static_cast<int>(lyr.lines.size());
    const double tnow = media::SteadyNow();
    // Moving on by one line slides it up (the old one fades out above, the next one
    // grows into its place); a jump (seek, new song) just switches.
    if (at != ui.lyricLine || lyr.key != ui.lyricKey) {
        const bool slide = lyr.key == ui.lyricKey && at == ui.lyricLine + 1;
        ui.lyricPrev = ui.lyricLine;
        ui.lyricLine = at;
        ui.lyricKey = lyr.key;
        ui.lyricChangedAt = slide ? tnow : -100.0;
    }
    const float raw = static_cast<float>(std::clamp((tnow - ui.lyricChangedAt) / kLyricSlideSeconds, 0.0, 1.0));
    const float e = 1 - (1 - raw) * (1 - raw) * (1 - raw); // ease out
    auto textOf = [&](int i) {
        return i >= 0 && i < count && !lyr.lines[i].text.empty() ? lyr.lines[i].text : std::string("\xC2\xB7  \xC2\xB7  \xC2\xB7");
    };
    const float lx = p.x, lw = width, below = p.y;
    // A sung line wraps to two lines at most; past that it's cut short.
    auto fit = [&](std::string s, float px) {
        const float maxH = 2 * g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, "A").y + 1;
        if (g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, lw, s.c_str()).y <= maxH)
            return s;
        // The longest start (whole UTF-8 characters) that fits with "..." after it: a binary search, as Ellipsize does (this
        // runs every frame while a line slides, at a new size each frame; it used to try one character at a time).
        std::vector<size_t> cuts;
        for (size_t i = 0; i < s.size(); ++i)
            if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80)
                cuts.push_back(i);
        auto fits = [&](size_t keep) { return g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, lw, (s.substr(0, keep) + "...").c_str()).y <= maxH; };
        size_t lo = 0, hi = cuts.size();
        while (lo < hi) {
            const size_t mid = (lo + hi) / 2;
            if (fits(cuts[mid]))
                lo = mid + 1;
            else
                hi = mid;
        }
        return s.substr(0, lo > 0 ? cuts[lo - 1] : 0) + "...";
    };
    auto heightOf = [&](const std::string& s, float px) {
        return std::min(2 * lyricLineH, g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, lw, s.c_str()).y);
    };
    // The sung line: words already sung bright, the rest faint (karaoke style).
    auto drawSung = [&](int i, const std::string& s, ImVec2 at2, float px, float alpha) {
        const bool words = i >= 0 && i < count && !lyr.lines[i].text.empty();
        if (!words) {
            dl->AddText(g_fonts.semibold, px, at2, U32(col::Dim, alpha * show), s.c_str(), nullptr, lw);
            return;
        }
        dl->AddText(g_fonts.semibold, px, at2, U32(col::Text, 0.4f * alpha * show), s.c_str(), nullptr, lw);
        const size_t sung = std::min(lyrics::SungBytes(lyr, i, at_s), s.size());
        if (sung > 0)
            dl->AddText(g_fonts.semibold, px, at2, U32(col::Text, alpha * show), s.c_str(), s.c_str() + sung, lw);
    };
    dl->PushClipRect(ImVec2(lx, below - 2), ImVec2(lx + lw, below + height + 2), true);
    const std::string nxt = at + 1 < count ? Ellipsize(g_fonts.regular, nextPx, lyr.lines[at + 1].text, lw) : "";
    const std::string nxt2 = at + 2 < count ? Ellipsize(g_fonts.regular, nextPx, lyr.lines[at + 2].text, lw) : "";
    constexpr float kLater = 0.5f; // the line after next: fainter
    if (raw < 1) {
        // Sliding: the previous line leaves upward, this one comes up from the "next" spot.
        const std::string old = fit(textOf(ui.lyricPrev), lyricPx);
        const float oldH = heightOf(old, lyricPx);
        if (ui.lyricPrev >= 0)
            dl->AddText(g_fonts.semibold, lyricPx, ImVec2(lx, below - e * (oldH + 4)), U32(col::Text, (1 - e) * show), old.c_str(), nullptr, lw);
        const float px = nextPx + (lyricPx - nextPx) * e;
        const float cy = below + (1 - e) * (oldH + 4);
        const std::string grow = fit(textOf(at), px);
        drawSung(at, grow, ImVec2(lx, cy), px, 0.55f + 0.45f * e);
        // the next line moves up from the spot after it, the one after that fades in below
        const float ny = cy + heightOf(grow, px) + 4 + (1 - e) * (nextLineH + 2);
        if (!nxt.empty())
            dl->AddText(g_fonts.regular, nextPx, ImVec2(lx, ny), U32(col::Dim, (kLater + (1 - kLater) * e) * show), nxt.c_str());
        if (!nxt2.empty())
            dl->AddText(g_fonts.regular, nextPx, ImVec2(lx, ny + nextLineH + 2 + (1 - e) * 14), U32(col::Dim, kLater * e * show), nxt2.c_str());
    } else {
        const std::string cur = fit(textOf(at), lyricPx); // (only here: sliding, it's fitted at its growing size)
        drawSung(at, cur, ImVec2(lx, below), lyricPx, 1.0f);
        const float ny = below + heightOf(cur, lyricPx) + 4;
        if (!nxt.empty())
            dl->AddText(g_fonts.regular, nextPx, ImVec2(lx, ny), U32(col::Dim, show), nxt.c_str());
        if (!nxt2.empty())
            dl->AddText(g_fonts.regular, nextPx, ImVec2(lx, ny + nextLineH + 2), U32(col::Dim, kLater * show), nxt2.c_str());
    }
    dl->PopClipRect();
}

// Where the Now playing card's pointer targets go, and the pointer on it.
struct MediaTargets
{
    ImVec4* rects = nullptr; // [kWatchButtons], in the surface's pixels
    ImVec2 origin{};         // the surface's top-left in ImGui's display
    int hover = -1, press = -1;
    bool cursorOn = false;
    ImVec2 cursor{};         // surface pixels
};

// What's playing: the cover, the song, previous / play-pause / next; under them how far
// along it is (point + trigger there to jump) and, with the Lyrics switch on, the line
// being sung and the next ones. Returns its height. (The watch has its own: DrawSongBox.)
static float DrawMediaBlock(Ui& ui, ImDrawList* dl, ImVec2 p, float width, const MediaTargets& t)
{
    // The Now playing card (cards1.png): the art with a white shadow, the title in bold, the artist and the app; square
    // previous / play-pause (lime) / next; the bar with both times; then the lyrics.
    const Ui::WatchState& w = ui.watch;
    auto put = [&](int i, ImVec4 r) {
        t.rects[i] = r.z > r.x ? ImVec4(r.x - t.origin.x, r.y - t.origin.y, r.z - t.origin.x, r.w - t.origin.y) : ImVec4(0, 0, 0, 0);
    };
    const float side = 58, gap = 10, buttonsW = 3 * side + 2 * gap;
    const float titlePx = 30, artistPx = 22, appPx = 19;
    const float artS = ui.texArt ? 104.0f : 0.0f, artGap = ui.texArt ? 20.0f : 0.0f;
    const float textW = width - buttonsW - 16 - artS - artGap;
    const std::string title = Ellipsize(g_fonts.bold, titlePx, w.media.title.empty() ? "Unknown title" : w.media.title, textW);
    const std::string artist = Ellipsize(g_fonts.regular, artistPx, w.media.artist, textW);
    const std::string app = Ellipsize(g_fonts.bold, appPx, w.media.app, textW);
    const float titleH = 34, artistH = artist.empty() ? 0.0f : 29.0f, appH = app.empty() ? 0.0f : 26.0f;
    const float textH = titleH + artistH + appH, rowH = std::max({ textH, artS, side });
    const float rowTop = p.y;

    // Under the song row: the progress bar (when the app says how long the song is)...
    const double pos = w.media.PositionNow(media::SteadyNow());
    const bool timeline = w.media.duration > 0;
    const float clockPx = 19, barGap = 20, barRowH = timeline ? 26.0f : 0.0f;
    // ...and the lyrics: a fixed height (two lines for the sung one, one each for the next two)
    // so the card doesn't jump as lines change length.
    const lyrics::Result* lyr = ui.wrist.lyrics && w.lyrics && w.lyrics->found ? w.lyrics.get() : nullptr;
    const float lyricGap = 14, lyricsH = lyr ? LyricsHeight() : 0;
    const float blockH = rowH + (timeline ? barGap + barRowH : 0) + (lyr ? lyricGap + lyricsH : 0);
    if (dl) {
        if (ui.texArt) {
            const ImVec2 aa(p.x, rowTop + (rowH - artS) * 0.5f), az(aa.x + artS, aa.y + artS);
            dl->AddRectFilled(ImVec2(aa.x + 4, aa.y + 4), ImVec2(az.x + 4, az.y + 4), U32(kSqWhite), kSqRadius);
            dl->AddImageRounded(ui.texArt, aa, az, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, kSqRadius);
        }
        float ty = rowTop + (rowH - textH) * 0.5f;
        const float tx = p.x + artS + artGap;
        dl->AddText(g_fonts.bold, titlePx, ImVec2(tx, CapsY(g_fonts.bold, titlePx, ty + titleH * 0.5f)), U32(col::Text), title.c_str());
        ty += titleH;
        if (!artist.empty()) {
            dl->AddText(g_fonts.regular, artistPx, ImVec2(tx, CapsY(g_fonts.regular, artistPx, ty + artistH * 0.5f)), U32(kSqLabel), artist.c_str());
            ty += artistH;
        }
        if (!app.empty())
            dl->AddText(g_fonts.bold, appPx, ImVec2(tx, CapsY(g_fonts.bold, appPx, ty + appH * 0.5f)), IM_COL32(255, 122, 89, 255), app.c_str());
    }
    const bool enabled[3] = { w.media.canPrevious, w.media.canPlayPause, w.media.canNext };
    for (int i = 0; i < 3; ++i) {
        const ImVec2 a(p.x + width - buttonsW + i * (side + gap), rowTop + (rowH - side) * 0.5f), b(a.x + side, a.y + side);
        put(i, enabled[i] ? ImVec4(a.x, a.y, b.x, b.y) : ImVec4(0, 0, 0, 0));
        if (!dl)
            continue;
        const float alpha = enabled[i] ? 1.0f : 0.3f;
        SqButton(dl, a, b, enabled[i] && t.hover == i, enabled[i] && t.press == i, i == 1, alpha);
        DrawMediaGlyph(dl, i, ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), 10.0f, w.media.playing, U32(i == 1 ? col::Ink : col::Text, alpha));
    }
    float below = rowTop + rowH; // where the next row starts
    if (timeline) {
        below += barGap;
        auto clock = [&](double s) {
            const int t = static_cast<int>(std::max(0.0, s));
            char b[16];
            if (w.media.duration >= 3600)
                snprintf(b, sizeof(b), "%d:%02d:%02d", t / 3600, t / 60 % 60, t % 60);
            else
                snprintf(b, sizeof(b), "%d:%02d", t / 60, t % 60);
            return std::string(b);
        };
        const std::string done = clock(pos), total = clock(w.media.duration);
        const float left = p.x, right = p.x + width, cy = below + barRowH * 0.5f;
        // Both labels as wide as the longer one could be, so the bar keeps its length.
        const float labelW = g_fonts.semibold->CalcTextSizeA(clockPx, FLT_MAX, 0.0f, w.media.duration >= 3600 ? "0:00:00" : "00:00").x;
        const float x0 = left + labelW + 14, x1 = right - labelW - 14;
        const bool hover = t.hover == kWatchSeek;
        put(kWatchSeek, w.media.canSeek ? ImVec4(x0, cy - 16, x1, cy + 16) : ImVec4(0, 0, 0, 0));
        if (dl) {
            dl->AddText(g_fonts.semibold, clockPx, ImVec2(left, CapsY(g_fonts.semibold, clockPx, cy)), U32(kSqLabel), done.c_str());
            const float tw = g_fonts.semibold->CalcTextSizeA(clockPx, FLT_MAX, 0.0f, total.c_str()).x;
            dl->AddText(g_fonts.semibold, clockPx, ImVec2(right - tw, CapsY(g_fonts.semibold, clockPx, cy)), U32(kSqLabel), total.c_str());
            const float f = static_cast<float>(std::clamp(pos / w.media.duration, 0.0, 1.0));
            const float bh = hover ? 14.0f : 11.0f, fx = x0 + (x1 - x0) * f;
            const ImVec4 fill = w.media.playing ? col::Good : col::Dim;
            dl->AddRectFilled(ImVec2(x0, cy - bh * 0.5f), ImVec2(x1, cy + bh * 0.5f), U32(kSqFill), 4);
            if (fx > x0 + 1)
                dl->AddRectFilled(ImVec2(x0, cy - bh * 0.5f), ImVec2(fx, cy + bh * 0.5f), U32(fill), 4);
            if (w.media.canSeek)
                dl->AddCircleFilled(ImVec2(fx, cy), hover ? 12.5f : 10.5f, U32(kSqWhite), 20);
            if (hover && t.cursorOn) { // where a trigger pull would jump to
                const float hx = std::clamp(t.cursor.x + t.origin.x, x0, x1);
                dl->AddCircle(ImVec2(hx, cy), 13.0f, U32(col::Good), 20, 2.5f);
            }
        }
    }
    below += barRowH;

    if (lyr && dl)
        DrawLyrics(ui, dl, ImVec2(p.x, below + lyricGap), width, lyricsH, *lyr, pos, 1);
    return blockH;
}

// The watch's mic button icon (24-unit grid, centered on c, `s` px): a capsule mic on a stand;
// muted, a slash across it (drawn with a `gap`-colored edge so it reads over the mic).
static void DrawMicIcon(ImDrawList* dl, ImVec2 c, float s, ImU32 color, bool muted, ImU32 gap)
{
    const float u = s / 24.0f;
    auto P = [&](float x, float y) { return ImVec2(c.x + (x - 12) * u, c.y + (y - 12) * u); };
    dl->AddRectFilled(P(8, 2), P(16, 15), color, 4 * u);
    dl->PathArcTo(P(12, 11), 7.5f * u, 3.14159265f, 0.0f, 20);
    dl->PathStroke(color, ImDrawFlags_None, 2.6f * u);
    dl->AddLine(P(12, 18.5f), P(12, 22), color, 2.6f * u);
    if (muted) {
        dl->AddLine(P(3, 3), P(21, 21), gap, 5.0f * u);
        dl->AddLine(P(3, 3), P(21, 21), color, 2.4f * u);
    }
}

// A bell, about `s` tall: a dome flaring into a rim, and the clapper under it.
static void DrawHeadsetIcon(ImDrawList* dl, ImVec2 c, float s, ImU32 color, bool off = false, ImU32 gap = 0) // (off: crossed out, like the mic's)
{
    const float u = s / 24.0f;
    auto P = [&](float x, float y) { return ImVec2(c.x + (x - 12) * u, c.y + (y - 12) * u); };
    dl->PathArcTo(P(12, 13), 8.2f * u, kPi, 2 * kPi, 18); // the band
    dl->PathStroke(color, 0, 2.4f * u);
    dl->AddRectFilled(P(3, 12.5f), P(8, 20.5f), color, 2.2f * u); // the ear cups
    dl->AddRectFilled(P(16, 12.5f), P(21, 20.5f), color, 2.2f * u);
    if (off) {
        dl->AddLine(P(2, 2.5f), P(22, 22.5f), gap, 5.6f * u);
        dl->AddLine(P(2, 2.5f), P(22, 22.5f), color, 2.6f * u);
    }
}

void DrawBellIcon(ImDrawList* dl, ImVec2 c, float s, ImU32 color)
{
    const float u = s / 24.0f;
    auto P = [&](float x, float y) { return ImVec2(c.x + (x - 12) * u, c.y + (y - 12) * u); };
    dl->PathArcTo(P(12, 9.5f), 6.2f * u, kPi, 2 * kPi, 16);
    dl->PathLineTo(P(18.2f, 13));
    dl->PathLineTo(P(20.5f, 17));
    dl->PathLineTo(P(3.5f, 17));
    dl->PathLineTo(P(5.8f, 13));
    dl->PathFillConvex(color);
    dl->PathArcTo(P(12, 18.6f), 2.6f * u, 0, kPi, 10);
    dl->PathStroke(color, 0, 2.4f * u);
}

// ---- the watch's buttons: the ones on the watch and the tiles on the Buttons card (dock.h)

static void DrawAlertTile(ImDrawList* dl, ImVec2 a, float s, const alerts::Alert& al, float alpha, bool round, float radius = -1, ImDrawFlags corners = ImDrawFlags_RoundCornersAll);

static const ImVec4 kNight(0.075f, 0.07f, 0.165f, 1.0f); // the card body, solid

// Turns, scales and moves everything drawn since vertex `first`, around `c`.
static void Transform(ImDrawList* dl, int first, ImVec2 c, float radians, float scale, ImVec2 move)
{
    const float cs = std::cos(radians) * scale, sn = std::sin(radians) * scale;
    for (int i = first; i < dl->VtxBuffer.Size; ++i) {
        ImVec2& v = dl->VtxBuffer[i].pos;
        const float x = v.x - c.x, y = v.y - c.y;
        v = ImVec2(c.x + x * cs - y * sn + move.x, c.y + x * sn + y * cs + move.y);
    }
}

static void DrawStarIcon(ImDrawList* dl, ImVec2 c, float r, ImU32 color)
{
    ImVec2 pts[10];
    for (int i = 0; i < 10; ++i) {
        const float a = -kPi * 0.5f + i * kPi / 5, d = i % 2 ? r * 0.48f : r;
        pts[i] = ImVec2(c.x + std::cos(a) * d, c.y + std::sin(a) * d);
    }
    dl->AddConcavePolyFilled(pts, 10, color);
}

// ---- your PC's windows in VR (desk.h): the picker's body, the watch's page, the bar under a window and a minimized one's card

static const ImVec4 kLilac(0.84f, 0.61f, 1.0f, 1.0f);

// Two windows, one behind the other. `s`: the size of its 24-unit grid.
static void DrawWindowsIcon(ImDrawList* dl, ImVec2 c, float s, const ImVec4& color, const ImVec4& gap)
{
    const float u = s / 24;
    dl->AddRectFilled(ImVec2(c.x - 5 * u, c.y - 10 * u), ImVec2(c.x + 11 * u, c.y + 4 * u), U32(Mix(gap, color, 0.5f)), 3.5f * u);
    dl->AddRectFilled(ImVec2(c.x - 13 * u, c.y - 7 * u), ImVec2(c.x + 7 * u, c.y + 11 * u), U32(gap), 4.5f * u);
    dl->AddRectFilled(ImVec2(c.x - 11 * u, c.y - 5 * u), ImVec2(c.x + 5 * u, c.y + 9 * u), U32(color), 3.5f * u);
}

// A picture filling a..b, its sides or top and bottom cut off as needed.
static void DrawCover(ImDrawList* dl, ImTextureID tex, ImVec2 size, ImVec2 a, ImVec2 b, float radius, ImU32 tint, ImDrawFlags corners = ImDrawFlags_RoundCornersAll, float trim = 0)
{
    const float want = (b.x - a.x) / std::max(1.0f, b.y - a.y), have = size.x / std::max(1.0f, size.y);
    ImVec2 u0(0, 0), u1(1, 1);
    if (have > want) {
        const float cut = (1 - want / have) * 0.5f;
        u0.x = cut, u1.x = 1 - cut;
    } else { // (its top matters most)
        u1.y = have / want;
    }
    const ImVec2 t(trim / std::max(1.0f, size.x), trim / std::max(1.0f, size.y)); // (its own edge)
    u0 = ImVec2(std::max(u0.x, t.x), std::max(u0.y, t.y));
    u1 = ImVec2(std::min(u1.x, 1 - t.x), std::min(u1.y, 1 - t.y));
    dl->AddImageRounded(ImTextureRef(tex), a, b, u0, u1, tint, radius, corners);
}

static const ImVec4& DeskTint(const desk::Source& s)
{
    static const ImVec4 kTints[] = { ImVec4(1.0f, 0.48f, 0.35f, 1), ImVec4(0.44f, 0.83f, 1.0f, 1), col::Good, ImVec4(1.0f, 0.76f, 0.30f, 1), kLilac, ImVec4(0.37f, 0.88f, 0.66f, 1) };
    unsigned hash = 0;
    for (const char c : s.app)
        hash = hash * 31 + static_cast<unsigned char>(c);
    return s.screen ? col::Accent2 : kTints[hash % std::size(kTints)];
}

static void CenterText(ImDrawList* dl, ImFont* font, float px, float x, float y, ImU32 color, const std::string& s)
{
    dl->AddText(font, px, ImVec2(x - font->CalcTextSizeA(px, FLT_MAX, 0.0f, s.c_str()).x * 0.5f, CapsY(font, px, y)), color, s.c_str());
}

// How a button looks right now.
struct ButtonLook
{
    ImVec4 tint = col::Text;
    bool on = false;    // filled on the watch
    bool full = false;  // its tile is solid: something wants your attention
    bool faded = false; // an add-on's, grayed out
    bool muted = false, deaf = false;
    int count = 0;               // the badge
    std::string name, tag, info; // its tile's name, what pressing it does (the mic), the tile's live line
};

static ButtonLook LookOf(const Ui& ui, const dock::Item& it)
{
    static const ImVec4 kAmber(1.0f, 0.76f, 0.30f, 1.0f), kSky(0.44f, 0.83f, 1.0f, 1.0f), kMint(0.37f, 0.88f, 0.66f, 1.0f);
    ButtonLook l;
    switch (it.target) {
    case kWatchAlerts:
        l.count = ui.alerts ? ui.alerts->Unread() : 0;
        l.tint = col::Accent;
        l.full = l.count > 0;
        l.on = l.full || ui.wrist.cards[kCardAlerts].open;
        l.name = "Alerts";
        l.info = l.count > 0 ? std::to_string(l.count) + " new" : "All caught up";
        break;
    case kWatchMic:
        l.muted = l.full = ui.micMuted;
        l.tint = l.muted ? col::Warn : col::Good;
        l.on = true;
        l.name = "Mic";
        l.tag = l.muted ? "Unmute" : "Mute";
        l.info = l.muted ? "Muted" : "Live";
        break;
    case kWatchSound: {
        const int playing = ui.soundState.index, n = static_cast<int>(ui.sounds.size());
        const bool plays = playing >= 0 && playing < n;
        l.tint = kAmber;
        l.on = plays || ui.wrist.cards[kCardSound].open;
        l.name = "Sounds";
        l.info = plays ? ui.sounds[playing].name : n == 0 ? "None yet" : std::to_string(n) + " ready";
        break;
    }
    case kWatchWindows: {
        const int in = ui.desk ? static_cast<int>(ui.desk->Windows().size()) : 0, shown = in ? ui.desk->Shown() : 0;
        l.tint = kLilac;
        l.on = in > 0 || ui.wrist.cards[kCardWindows].open;
        l.name = "Windows";
        l.info = !in ? "Your PC" : shown ? std::to_string(shown) + " in VR" : std::to_string(in) + " hidden";
        break;
    }
    case kWatchStats:
        l.tint = kSky;
        l.on = ui.wrist.cards[kCardStats].open;
        l.name = "Stats";
        l.info = ui.perf.valid ? std::to_string(static_cast<int>(std::lround(ui.perf.fps))) + " fps" : "Frame rate";
        break;
    case kWatchVoice: {
        const bool in = ui.voice.kind == discord::Voice::InCall;
        l.deaf = in && ui.voice.Deafened();
        l.muted = in && ui.voice.Muted();
        l.tint = l.muted || l.deaf ? col::Warn : col::Accent2;
        l.name = "Discord";
        std::string who;
        int talking = 0;
        for (const discord::Member& m : ui.voice.members)
            if (in && m.speaking && ++talking == 1)
                who = m.me ? "You're" : m.name + " is";
        l.on = in || ui.wrist.cards[kCardVoice].open;
        l.info = !in           ? "Not in a call"
                 : talking > 1 ? std::to_string(talking) + " people talking"
                 : talking     ? who + " talking"
                 : l.deaf      ? "Deafened"
                 : l.muted     ? "Muted"
                               : std::to_string(ui.voice.members.size()) + " in the call";
        break;
    }
    default:
        if (const addons::WatchButton* b = it.button) {
            static const ImVec4 kTints[] = { ImVec4(1.0f, 0.48f, 0.35f, 1), ImVec4(0.84f, 0.61f, 1.0f, 1), kMint, kSky, kAmber };
            unsigned hash = 0;
            for (const char c : it.key)
                hash = hash * 31 + static_cast<unsigned char>(c);
            l.tint = b->color ? HudColor(b->color) : b->icon == "@slimevr" ? kMint : kTints[hash % 5];
            l.on = b->active;
            l.faded = b->dim || !b->enabled;
            l.name = !b->name.empty() ? b->name : !it.addon->name.empty() ? it.addon->name : b->id;
            l.info = !b->info.empty() ? b->info : b->active ? "On" : l.faded ? "Off" : "";
        }
    }
    if (l.tag.empty())
        l.tag = l.name;
    return l;
}

// `gap`: what's behind it (a crossed-out icon's slash is cut out with it). `s`: the size of its 24-unit grid.
static void DrawButtonIcon(ImDrawList* dl, const dock::Item& it, const ButtonLook& l, ImVec2 c, float s, const ImVec4& color, const ImVec4& gap)
{
    switch (it.target) {
    case kWatchAlerts:
        DrawBellIcon(dl, c, s, U32(color));
        return;
    case kWatchMic:
        DrawMicIcon(dl, c, s, U32(color), l.muted, U32(gap));
        return;
    case kWatchSound:
        if (const ImTextureID tex = s > 64 ? g_iconSoundboardBig : g_iconSoundboard)
            dl->AddImage(ImTextureRef(tex), ImVec2(c.x - s * 0.5f, c.y - s * 0.5f), ImVec2(c.x + s * 0.5f, c.y + s * 0.5f), ImVec2(0, 0), ImVec2(1, 1), U32(color));
        return;
    case kWatchWindows:
        if (s > 50) // a tile on the Buttons card: clear of the name
            DrawWindowsIcon(dl, ImVec2(c.x + s * 0.16f, c.y - s * 0.06f), s * 0.78f, color, gap);
        else
            DrawWindowsIcon(dl, c, s, color, gap);
        return;
    case kWatchStats:
        for (int i = 0; i < 3; ++i) {
            static constexpr float kHeights[3] = { 8, 18, 12 };
            const float u = s / 24.0f, x = c.x + (-9.7f + i * 7.2f) * u;
            dl->AddRectFilled(ImVec2(x, c.y + (9 - kHeights[i]) * u), ImVec2(x + 5 * u, c.y + 9 * u), U32(color), 1.5f * u);
        }
        return;
    case kWatchVoice:
        if (l.muted && !l.deaf)
            DrawMicIcon(dl, c, s, U32(color), true, U32(gap));
        else
            DrawHeadsetIcon(dl, c, s, U32(color), l.deaf, U32(gap));
        return;
    default:
        break;
    }
    if (!it.button)
        return;
    if (it.button->icon == "@slimevr") {
        DrawSlimeIcon(dl, c, s * 1.2f, U32(color));
        return;
    }
    const float px = it.button->icon.size() > 2 ? s * 0.72f : s;
    const ImVec2 ts = g_fonts.bold->CalcTextSizeA(px, FLT_MAX, 0.0f, it.button->icon.c_str());
    dl->AddText(g_fonts.bold, px, ImVec2(c.x - ts.x * 0.5f, CapsY(g_fonts.bold, px, c.y)), U32(color), it.button->icon.c_str());
}

// ---- the watch's face: the sky with the clock, two rows of wide buttons, the song, the batteries. Its corner stretches it
// (Ui::watchLevel): 0 the clock and the song, 1 everything, 2 the song box with the words in it.

constexpr float kDockLiftTime = 0.10f; // seconds to lift under the pointer
constexpr double kTileBackWait = 0.25, kTileBackTime = 0.35; // a button pulled off: its slot stays empty, then it grows back in
constexpr float kFaceHead = 92, kFaceFoot = 20; // the clock's part, and the room under the last row
constexpr float kTileH = 60, kTileGap = 10, kTileRowGap = 13, kTileRadius = 9;
constexpr float kSongH = 88, kSongGrow = 162; // the song box, and how much taller it is with the words
constexpr float kSkyH = 98, kSkyFade = 74; // the sky, and how far below it the land sinks into the watch

// A picture in a circle: a person's, or their first letter (`color` behind it).
static void DrawFace(ImDrawList* dl, const std::string& name, const std::string& avatarUrl, ImVec2 c, float r, const ImVec4& color)
{
    if (const ImTextureID tex = avatarUrl.empty() ? ImTextureID{} : ThumbTexture("web:" + avatarUrl)) {
        dl->AddImageRounded(tex, ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, r);
        return;
    }
    dl->AddCircleFilled(c, r, U32(color), 28);
    const char* end = name.c_str() + (name.empty() ? 0 : 1);
    while ((static_cast<unsigned char>(*end) & 0xC0) == 0x80)
        ++end; // a whole UTF-8 character
    const float px = r * 1.41f;
    const ImVec2 ls = g_fonts.bold->CalcTextSizeA(px, FLT_MAX, 0.0f, name.c_str(), end);
    dl->AddText(g_fonts.bold, px, ImVec2(c.x - ls.x * 0.5f, CapsY(g_fonts.bold, px, c.y)), U32(col::Ink), name.c_str(), end);
}

static const ImVec4& FaceColor(int i)
{
    static const ImVec4 kTints[3] = { col::Warn, col::Pale, col::Good };
    return kTints[i % 3];
}

// What a watch button says while nothing points at it.
static std::string TileText(const Ui& ui, const dock::Item& it, const ButtonLook& l)
{
    switch (it.target) {
    case kWatchAlerts: return l.count > 0 ? l.info : l.name;
    case kWatchMic: return l.tag;
    case kWatchSound: return ui.soundState.index >= 0 && ui.soundState.index < static_cast<int>(ui.sounds.size()) ? l.info : l.name;
    case kWatchWindows: return ui.desk && !ui.desk->Windows().empty() ? l.info : l.name;
    case kWatchStats: return ui.perf.valid ? l.info : l.name;
    case kWatchVoice: {
        const auto others = std::count_if(ui.voice.members.begin(), ui.voice.members.end(), [](const discord::Member& m) { return !m.me; });
        return others > 0 ? std::to_string(others) + " on" : "Just you";
    }
    default: return l.info.empty() ? l.name : l.info;
    }
}

// One wide button. What's live about it is drawn behind its words: your voice's bars, how far a sound is, the frame times.
// `lift` 0..1: how far it has risen under the pointer (it says its own name then). item null: More.
static bool g_tileFlipping = false; // a watch button is turning on or off: the watch keeps redrawing (DrawWatchFace)

void DrawWatchTile(ImDrawList* dl, const Ui& ui, const dock::Item* item, ImVec2 a, ImVec2 b, float lift, bool pressed)
{
    const int first = dl->VtxBuffer.Size;
    ButtonLook l;
    if (item) {
        l = LookOf(ui, *item);
    } else {
        l.tint = col::Pale;
        l.name = "More";
        l.on = ui.wrist.cards[kCardButtons].open;
    }
    const ImVec4 tint = l.faded ? Mix(kNight, l.tint, 0.55f) : l.tint;
    const ImVec4 dark(0.051f, 0.039f, 0.094f, 1.0f);
    const float on = Flip("tile." + (item ? item->key : std::string("more")), l.on, 0.15, g_tileFlipping); // (fills and empties)
    const ImVec4 fill = Mix(Mix(dark, tint, on), Mix(tint, col::Ink, on), pressed ? 0.25f : 0.0f);
    const ImVec4 ink = Mix(col::Text, col::Ink, on), icon = Mix(tint, col::Ink, on);
    const float w = b.x - a.x, cy = (a.y + b.y) * 0.5f;
    const ImVec4 shadow = lift > 0 ? col::Accent2 : Mix(Mix(kNight, tint, 0.38f), col::Text, on);
    dl->AddRectFilled(ImVec2(a.x + 4, a.y + 4), ImVec2(b.x + 4, b.y + 4), U32(shadow), kTileRadius);
    dl->AddRectFilled(a, b, U32(fill), kTileRadius);

    bool graph = false;
    if (item && item->target == kWatchMic && !l.muted) { // your voice, in steps (redrawn only when it changes)
        static constexpr float kBars[14] = { 14, 22, 17, 33, 44, 27, 38, 50, 31, 42, 25, 36, 20, 12 };
        const float v = std::floor(std::clamp((ui.micLevel + 50.0f) / 35.0f, 0.0f, 1.0f) * 8) / 8, step = (w - 16) / 14;
        for (int i = 0; i < 14; ++i) {
            const float bh = 4 + kBars[i] * v, x = a.x + 8 + i * step;
            dl->AddRectFilled(ImVec2(x, b.y - bh), ImVec2(x + step - 3, b.y), U32(col::Ink, 0.2f), 2, ImDrawFlags_RoundCornersTop);
        }
    } else if (item && item->target == kWatchSound && ui.soundState.index >= 0) { // the part still to come is darker
        const float x = a.x + w * std::clamp(ui.soundState.progress, 0.0f, 1.0f);
        if (x < b.x - 1)
            dl->AddRectFilled(ImVec2(x, a.y), b, U32(col::Ink, 0.24f), kTileRadius, x < a.x + 2 ? ImDrawFlags_RoundCornersAll : ImDrawFlags_RoundCornersRight);
    } else if (item && item->target == kWatchStats && ui.perf.valid && ui.perf.gpuHistory.size() > 24 && !l.on) { // the last frames; a slow one dips
        const std::vector<float>& ms = ui.perf.gpuHistory;
        const float budget = 1000.0f / std::max(30.0f, ui.perf.targetFps > 0 ? ui.perf.targetFps : 72.0f);
        constexpr int kPoints = 24;
        ImVec2 pts[kPoints];
        for (int i = 0; i < kPoints; ++i) {
            float worst = 0;
            for (size_t j = ms.size() * i / kPoints; j < ms.size() * (i + 1) / kPoints; ++j)
                worst = std::max(worst, ms[j]);
            pts[i] = ImVec2(a.x + 3 + (w - 6) * i / (kPoints - 1.0f), b.y - 24 + 20 * std::clamp(worst / budget - 0.35f, 0.0f, 1.0f));
        }
        const ImDrawListFlags flags = dl->Flags;
        dl->Flags &= ~ImDrawListFlags_AntiAliasedFill;
        for (int i = 0; i + 1 < kPoints; ++i)
            dl->AddQuadFilled(pts[i], pts[i + 1], ImVec2(pts[i + 1].x, b.y - 3), ImVec2(pts[i].x, b.y - 3), U32(tint, 0.3f));
        dl->Flags = flags;
        dl->AddPolyline(pts, kPoints, U32(tint), 0, 2.4f);
        graph = true;
    }
    if (on < 1)
        dl->AddRect(ImVec2(a.x + 1.5f, a.y + 1.5f), ImVec2(b.x - 1.5f, b.y - 1.5f), U32(tint, 1 - on), kTileRadius - 1.5f, 0, 3.0f);

    // A face or the icon, and the words.
    const alerts::Alert* from = nullptr; // the newest one you haven't read
    if (item && item->target == kWatchAlerts && l.count > 0)
        for (const alerts::Alert& al : ui.alerts->List())
            if (!al.read) {
                from = &al;
                break;
            }
    std::vector<const discord::Member*> people; // two at most, the ones talking first
    if (item && item->target == kWatchVoice && !l.muted && !l.deaf)
        for (const bool talking : { true, false })
            for (const discord::Member& m : ui.voice.members)
                if (!m.me && m.speaking == talking && people.size() < 2)
                    people.push_back(&m);
    const bool word = item && item->button && item->button->icon != "@slimevr"; // an add-on's icon is a word or a letter
    const float iconPx = word ? Em(19) : 28.0f;
    float iconW = from ? 31.0f : !people.empty() ? 31.0f + 22.0f * (people.size() - 1) : graph ? 0.0f : item && item->button && !word ? 38.0f : 26.0f;
    if (word)
        iconW = g_fonts.bold->CalcTextSizeA(item->button->icon.size() > 2 ? iconPx * 0.72f : iconPx, FLT_MAX, 0.0f, item->button->icon.c_str()).x;
    const bool named = lift > 0 && !(item && item->target == kWatchMic);
    std::string text = !item || named ? l.name : TileText(ui, *item, l);
    if (word && text == item->button->icon)
        iconW = 0; // (it would say the same thing twice)
    const float room = w - 16;
    auto wide = [&](float px) { return g_fonts.bold->CalcTextSizeA(px, FLT_MAX, 0.0f, text.c_str()).x; };
    constexpr float kTilePx = Em(20), kTilePxLeast = Em(15);
    float px = kTilePx;
    auto shrink = [&] {
        for (px = kTilePx; px > kTilePxLeast && iconW + (iconW > 0 ? 7 : 0) + wide(px) > room;)
            px -= 1;
    };
    shrink();
    if (named && iconW > 0 && iconW + 7 + wide(px) > room) { // its whole name matters more than the icon
        iconW = 0;
        shrink();
    }
    const float gap = iconW > 0 ? 7.0f : 0.0f;
    text = Ellipsize(g_fonts.bold, px, text, room - iconW - gap);
    const float x = a.x + (w - iconW - gap - wide(px)) * 0.5f;
    if (iconW > 0) {
        const ImVec2 c(x + iconW * 0.5f, cy);
        if (from) {
            dl->AddCircleFilled(c, 17.5f, U32(col::Ink), 30);
            DrawAlertTile(dl, ImVec2(c.x - 15, c.y - 15), 30, *from, 1, true);
        } else if (!people.empty()) {
            for (size_t i = people.size(); i-- > 0;) { // (the first on top)
                const ImVec2 f(x + 15.5f + i * 22, cy);
                dl->AddCircleFilled(f, people[i]->speaking ? 18.5f : 17.0f, U32(people[i]->speaking ? col::Good : col::Ink), 30);
                DrawFace(dl, people[i]->name, people[i]->avatarUrl, f, 15, FaceColor(static_cast<int>(i)));
            }
        } else if (item) {
            DrawButtonIcon(dl, *item, l, c, iconPx, icon, fill);
        } else {
            for (int i = 0; i < 9; ++i)
                dl->AddRectFilled(ImVec2(c.x - 11 + (i % 3) * 8.0f, c.y - 11 + (i / 3) * 8.0f), ImVec2(c.x - 5 + (i % 3) * 8.0f, c.y - 5 + (i / 3) * 8.0f), U32(icon), 1.5f);
        }
    }
    dl->AddText(g_fonts.bold, px, ImVec2(x + iconW + gap, CapsY(g_fonts.bold, px, cy)), U32(ink), text.c_str());
    if (lift > 0)
        Transform(dl, first, ImVec2((a.x + b.x) * 0.5f, cy), -2.0f * kPi / 180 * lift, 1 + 0.1f * lift, ImVec2(0, -6 * lift));
}

// A free place: a dashed outline (where favorites will go; `lit`: where the card in your hand goes back to).
static void DrawTileSlot(ImDrawList* dl, ImVec2 a, ImVec2 b, float lit)
{
    const ImU32 c = U32(Mix(col::Dim, col::Good, lit), 0.6f + 0.4f * lit);
    if (lit > 0)
        dl->AddRectFilled(a, b, U32(col::Good, 0.18f * lit), kTileRadius);
    const float t = 2.5f + 1.5f * lit;
    for (float x = a.x + 6; x < b.x - 8; x += 18) {
        dl->AddLine(ImVec2(x, a.y + 2), ImVec2(std::min(x + 10, b.x - 6), a.y + 2), c, t);
        dl->AddLine(ImVec2(x, b.y - 2), ImVec2(std::min(x + 10, b.x - 6), b.y - 2), c, t);
    }
    for (float y = a.y + 8; y < b.y - 8; y += 18) {
        dl->AddLine(ImVec2(a.x + 2, y), ImVec2(a.x + 2, std::min(y + 10, b.y - 6)), c, t);
        dl->AddLine(ImVec2(b.x - 2, y), ImVec2(b.x - 2, std::min(y + 10, b.y - 6)), c, t);
    }
}

// What's on the face and how tall that makes it.
struct Face
{
    std::vector<dock::Item> items;
    int places = 0, top = 0; // buttons, free places and More; how many of them are in the upper row
    float tilesH = 0, tilesShown = 0; // the buttons' height, and as drawn now (easing when a row comes or goes)
    bool song = false;
    std::vector<float> chips; // the battery chips' widths, and what fits them in one row
    float chipScale = 1, chipsH = 0;
    float pageH = 0; // a page is open instead of the song and the batteries
    float pageE = 1, pageShift = 0; // a page opening, closing or changing: 0..1 on its way, and how much taller it still is than it'll be

    float Height(float level) const // (a little past either end while it wobbles)
    {
        const float open = std::clamp(level, 0.0f, 1.0f);
        float h = kFaceHead + kFaceFoot + open * (tilesShown + 16) + std::min(level, 0.0f) * 40;
        if (pageH > 0)
            return h + open * pageH;
        if (song)
            h += kSongH + std::max(0.0f, level - 1) * kSongGrow;
        else
            h -= 16 * open;
        if (chipsH > 0)
            h += open * (18 + chipsH);
        return h;
    }
    float Shown(float level) const { return Height(level) + pageShift; } // (as drawn now, while a page opens or closes)
};

constexpr float kChipPx = Em(20), kChipH = 50, kChipPad = 7, kChipIcon = 27, kChipText = 5, kChipGap = 7; // (kChipText: icon to text)

static float WatchPageHeight(const Ui& ui);

static Face MeasureFace(const Ui& ui, float width)
{
    Face f;
    const std::vector<dock::Item> items = dock::Items(ui);
    for (const dock::Item& it : items)
        if (it.docked && f.items.size() < static_cast<size_t>(dock::kSlots))
            f.items.push_back(it);
    f.places = ui.buttonsEdit ? dock::kSlots + 1 : static_cast<int>(f.items.size()) + 1;
    f.top = f.places <= 4 ? f.places : f.places / 2; // (More is always the last, at the bottom right)
    f.tilesH = f.places <= 4 ? kTileH : 2 * kTileH + kTileRowGap;
    { // a second row coming or going: the buttons' height eases over (0.22 s) instead of the watch jumping 73 px
        static float last = -1, from = 0, displayed = 0;
        static double at = 0;
        if (last < 0) {
            from = displayed = f.tilesH;
        } else if (f.tilesH != last) {
            from = displayed; // (from wherever it is now)
            at = media::SteadyNow();
        }
        last = f.tilesH;
        displayed = from + (f.tilesH - from) * EaseOut(at, 0.22);
        f.tilesShown = displayed;
    }
    f.pageH = WatchPageHeight(ui);
    f.song = ui.wrist.media && ui.watch.media.available;
    if (ui.wrist.batteries && !ui.watch.batteries.empty()) {
        float total = kChipGap * (ui.watch.batteries.size() - 1);
        for (const Ui::Battery& b : ui.watch.batteries) {
            char t[16];
            snprintf(t, sizeof(t), "%.0f%%", b.level * 100.0f);
            f.chips.push_back((b.kind == 0 ? 7 : 0) + kChipPad + kChipIcon + kChipText + g_fonts.semibold->CalcTextSizeA(kChipPx, FLT_MAX, 0.0f, t).x + (b.charging ? 18 : 0) + kChipPad);
            total += f.chips.back();
        }
        f.chipScale = total > width ? width / total : 1.0f; // many trackers: shrink to one row
        f.chipsH = kChipH * f.chipScale;
    }
    // A page opening, closing or changing: the face's height goes over smoothly from what it was (0.22 s), the new content
    // fading in (DrawWatchFace) - it used to jump, both edges at once (2026-12-20).
    static int lastPage = -1;
    static float shown = 0, from = 0;
    static double at = 0;
    const float target = f.Height(ui.watchLevel);
    if (lastPage != -1 && ui.watchPage != lastPage) {
        from = shown;
        at = media::SteadyNow();
    }
    lastPage = ui.watchPage;
    f.pageE = EaseOut(at, 0.22);
    if (f.pageE < 1)
        f.pageShift = (from - target) * (1 - f.pageE);
    shown = target + f.pageShift;
    return f;
}

// ---- pages that open on the watch, under its buttons, where the song and the batteries are

static bool PageHover(const Ui& ui, int i) { return ui.watchHover == kWatchPage + i; }

static void PagePut(Ui& ui, int i, ImVec2 a, ImVec2 b) { ui.watchButtons[kWatchPage + i] = ImVec4(a.x - kHudX, a.y, b.x - kHudX, b.y); }

static void PageButton(Ui& ui, ImDrawList* dl, int i, ImVec2 a, ImVec2 b, const char* text, const ImVec4& fill, const ImVec4& ink)
{
    const bool hover = PageHover(ui, i), pressed = ui.watchPress == kWatchPage + i;
    PagePut(ui, i, a, b);
    dl->AddRectFilled(a, b, U32(pressed ? Mix(fill, col::Ink, 0.25f) : fill), kTileRadius);
    if (hover)
        dl->AddRect(ImVec2(a.x + 1.5f, a.y + 1.5f), ImVec2(b.x - 1.5f, b.y - 1.5f), U32(Mix(col::Good, col::Text, fill.x > 0.5f ? 1.0f : 0.0f)), kTileRadius - 1.5f, 0, 3.5f);
    float px = Em(21);
    while (px > Em(14) && g_fonts.bold->CalcTextSizeA(px, FLT_MAX, 0.0f, text).x > b.x - a.x - 14)
        px -= 1;
    CenterText(dl, g_fonts.bold, px, (a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f, U32(ink), text);
}

static float WatchPageHeight(const Ui& ui)
{
    if (ui.watchPage == Ui::PageWindows && ui.desk)
        return ui.desk->Windows().size() > 3 ? 176.0f : 152.0f;
    if (ui.watchPage == Ui::PageVoice) {
        const auto others = std::count_if(ui.voice.members.begin(), ui.voice.members.end(), [](const discord::Member& m) { return !m.me; });
        return std::clamp(static_cast<int>(others), 1, kPageFriends) * 50.0f + (others > kPageFriends ? 30.0f : 0.0f) + 70;
    }
    return 0;
}

// The windows you have in VR, as small live pictures: pressing one hides it or shows it again.
static void DrawWindowsPage(Ui& ui, ImDrawList* dl, ImVec2 a, float width, float height)
{
    const auto& windows = ui.desk->Windows();
    const int n = static_cast<int>(windows.size()), rows = n > 3 ? 2 : 1;
    const float side = 122, gap = 12, w = (width - side - 3 * gap) / 3, h = (height - (rows - 1) * gap) / rows, labelH = rows == 1 ? 36.0f : 0.0f;
    for (int i = 0; i < std::min(n, 6); ++i) {
        const ImVec2 p(a.x + (i % 3) * (w + gap), a.y + (i / 3) * (h + gap)), q(p.x + w, p.y + h - labelH);
        const bool hover = PageHover(ui, i), pressed = ui.watchPress == kWatchPage + i;
        PagePut(ui, i, p, ImVec2(q.x, p.y + h));
        dl->AddRectFilled(p, q, IM_COL32(13, 10, 24, 255), 10);
        if (n > 6 && i == 5) { // the rest are in the picker
            CenterText(dl, g_fonts.bold, Em(26), (p.x + q.x) * 0.5f, (p.y + q.y) * 0.5f, U32(col::Text), "+" + std::to_string(n - 5));
        } else {
            const desk::Window& d = *windows[i];
            const bool off = d.hidden || d.source.minimized;
            if (d.Picture())
                DrawCover(dl, d.Picture(), ImVec2(static_cast<float>(d.w), static_cast<float>(d.h)), p, q, 10, IM_COL32(255, 255, 255, off ? 70 : pressed ? 190 : 255), ImDrawFlags_RoundCornersAll, 18);
            else
                DrawWindowsIcon(dl, ImVec2((p.x + q.x) * 0.5f, (p.y + q.y) * 0.5f), 34, Mix(kNight, kLilac, 0.6f), ImVec4(0.051f, 0.039f, 0.094f, 1));
            const char* say = hover ? d.hidden ? "Show" : "Hide" : d.hidden ? "Hidden" : d.source.minimized ? "Minimized" : nullptr;
            if (say) {
                const float px = Em(18), tw = g_fonts.bold->CalcTextSizeA(px, FLT_MAX, 0.0f, say).x, cx = (p.x + q.x) * 0.5f, cy = (p.y + q.y) * 0.5f;
                dl->AddRectFilled(ImVec2(cx - tw * 0.5f - 10, cy - 17), ImVec2(cx + tw * 0.5f + 10, cy + 17), U32(col::Ink, 0.85f), 7);
                CenterText(dl, g_fonts.bold, px, cx, cy, U32(col::Text), say);
            }
            if (labelH > 0) {
                const std::string name = Ellipsize(g_fonts.semibold, Em(20), d.source.screen ? "Screen " + std::to_string(d.source.screen) : d.source.app.empty() ? d.source.title : d.source.app, w + 8);
                CenterText(dl, g_fonts.semibold, Em(20), (p.x + q.x) * 0.5f, q.y + 21, U32(off ? col::Dim : col::Text), name);
            }
        }
        dl->AddRect(ImVec2(p.x + 1.5f, p.y + 1.5f), ImVec2(q.x - 1.5f, q.y - 1.5f), U32(hover ? col::Good : kLilac, hover || n <= i || !windows[i]->hidden ? 1.0f : 0.4f), 8.5f, 0, hover ? 4.5f : 3.0f);
    }
    const float bx = a.x + width - side, bh = (height - 2 * 9) / 3;
    const bool any = ui.desk->Shown() > 0;
    PageButton(ui, dl, kPageBring, ImVec2(bx, a.y), ImVec2(bx + side, a.y + bh), "Bring all", kLilac, col::Ink);
    PageButton(ui, dl, kPageHide, ImVec2(bx, a.y + bh + 9), ImVec2(bx + side, a.y + 2 * bh + 9), any ? "Hide all" : "Show all", col::Track, col::Text);
    PageButton(ui, dl, kPageAdd, ImVec2(bx, a.y + 2 * (bh + 9)), ImVec2(bx + side, a.y + height), "Add", col::Track, col::Text);
}

// The call: how loud each friend is (Discord's own volume for them, 100% in the middle), deafen, leave.
static void DrawVoicePage(Ui& ui, ImDrawList* dl, ImVec2 a, float width, float height)
{
    constexpr float namePx = Em(21);
    int i = 0, others = 0;
    for (const discord::Member& m : ui.voice.members) {
        if (m.me)
            continue;
        ++others;
        if (i >= kPageFriends)
            continue;
        const float cy = a.y + i * 50.0f + 22;
        bool moving = false; // (the ring fades in and out instead of flashing between words)
        if (const float talk = Flip("page." + m.id, m.speaking, 0.18, moving); talk > 0)
            dl->AddCircleFilled(ImVec2(a.x + 20, cy), 16 + 4 * talk, U32(col::Good, talk), 32);
        ui.dockMoving |= moving;
        DrawFace(dl, m.name, m.avatarUrl, ImVec2(a.x + 20, cy), 16, FaceColor(i));
        const float nameX = a.x + 50, barX = a.x + 204, barEnd = a.x + width - 84;
        dl->AddText(g_fonts.semibold, namePx, ImVec2(nameX, CapsY(g_fonts.semibold, namePx, cy)), U32(m.Quiet() ? col::Dim : col::Text), Ellipsize(g_fonts.semibold, namePx, m.name, barX - nameX - 14).c_str());
        const bool held = ui.voiceDrag == m.id, hot = held || PageHover(ui, i);
        const float volume = std::clamp(held ? ui.voiceDragVolume : m.volume, 0.0f, 200.0f), at = barX + (barEnd - barX) * volume / 200;
        const float t = hot ? 8.0f : 6.5f;
        dl->AddRectFilled(ImVec2(barX, cy - t), ImVec2(barEnd, cy + t), U32(col::Track), 5);
        dl->AddRectFilled(ImVec2(barX, cy - t), ImVec2(std::max(at, barX + 8), cy + t), U32(col::Accent2), 5);
        dl->AddRectFilled(ImVec2((barX + barEnd) * 0.5f - 1.5f, cy + 12), ImVec2((barX + barEnd) * 0.5f + 1.5f, cy + 18), U32(col::Dim), 1);
        dl->AddRectFilled(ImVec2(at - 8, cy - 14), ImVec2(at + 8, cy + 14), U32(hot ? col::Good : col::Text), 6);
        PagePut(ui, i, ImVec2(barX - 10, cy - 22), ImVec2(barEnd + 10, cy + 22));
        char v[16];
        snprintf(v, sizeof(v), "%.0f%%", volume);
        const float tw = g_fonts.semibold->CalcTextSizeA(namePx, FLT_MAX, 0.0f, v).x;
        dl->AddText(g_fonts.semibold, namePx, ImVec2(a.x + width - 2 - tw, CapsY(g_fonts.semibold, namePx, cy)), U32(col::Text), v);
        ++i;
    }
    if (!others)
        dl->AddText(g_fonts.regular, namePx, ImVec2(a.x + 4, CapsY(g_fonts.regular, namePx, a.y + 22)), U32(col::Dim), "Nobody else is in the call yet");
    if (others > kPageFriends)
        dl->AddText(g_fonts.regular, Em(19), ImVec2(a.x + 50, CapsY(g_fonts.regular, Em(19), a.y + i * 50.0f + 12)), U32(col::Dim), ("and " + std::to_string(others - kPageFriends) + " more").c_str());
    const ImVec2 b(a.x + width, a.y + height), mid((a.x + b.x) * 0.5f, b.y - 56);
    const bool deaf = ui.voice.Deafened();
    PageButton(ui, dl, kPageDeafen, ImVec2(a.x, mid.y), ImVec2(mid.x - 6, b.y), deaf ? "Undeafen" : "Deafen", deaf ? col::Warn : col::Track, deaf ? col::Ink : col::Text);
    const bool sure = ui.leaveAskUntil > media::SteadyNow();
    PageButton(ui, dl, kPageLeave, ImVec2(mid.x + 6, mid.y), b, sure ? "Press again to leave" : "Leave call", col::Bad, sure ? col::Text : col::Ink);
}

// The two rows of buttons. Records where they are (Ui::watchButtons, Ui::addonButtons).
static void DrawTiles(Ui& ui, ImDrawList* dl, const Face& f, ImVec2 p, float width, bool live)
{
    struct Shown
    {
        const dock::Item* item; // null: More
        ImVec2 a, b;
        bool hover, pressed;
    };
    std::vector<Shown> shown;
    std::string hover;
    for (int i = 0; i < f.places; ++i) {
        const bool upper = i < f.top, more = i == f.places - 1;
        const int columns = upper ? f.top : f.places - f.top, at = upper ? i : i - f.top;
        const float w = (width - 4 - (columns - 1) * kTileGap) / columns;
        const ImVec2 a(p.x + at * (w + kTileGap), p.y + (upper ? 0 : kTileH + kTileRowGap)), b(a.x + w, a.y + kTileH);
        if (!more && i >= static_cast<int>(f.items.size())) {
            DrawTileSlot(dl, a, b, 0);
            continue;
        }
        Shown s{ more ? nullptr : &f.items[i], a, b, false, false };
        const ImVec4 rect = live ? ImVec4(a.x - kHudX, a.y, b.x - kHudX, b.y) : ImVec4(0, 0, 0, 0);
        const std::string key = more ? "more" : s.item->key;
        if (more || s.item->target >= 0) {
            const int target = more ? static_cast<int>(kWatchMore) : s.item->target;
            ui.watchButtons[target] = rect;
            s.hover = ui.watchHover == target;
            s.pressed = ui.watchPress == target;
        } else if (live && s.item->button->enabled && !s.item->button->id.empty()) {
            const int index = static_cast<int>(ui.addonButtons.size());
            ui.addonButtons.push_back({ 0, rect, s.item->addon, s.item->button->id });
            s.hover = ui.AddonButtonLit(index);
            s.pressed = ui.addonPress == index;
        }
        if (s.hover)
            hover = key;
        shown.push_back(s);
    }
    if (hover != ui.dockHover) {
        ui.dockHover = hover;
        ui.dockHoverAt = ImGui::GetTime();
    }
    // A button starred or taken off, or edit mode opening its free places: the others glide to where they go now and
    // change width (0.22 s), and one that's new grows in (2026-12-20; they used to jump). Drawn there; pointed at where
    // they're going.
    struct Glide { ImVec2 fromA, fromB, toA, toB; double at = 0, bornAt = 0; };
    static std::unordered_map<std::string, Glide> glides;
    const bool firstDraw = glides.empty();
    const double gnow = media::SteadyNow();
    bool gliding = false;
    std::vector<std::string> keys;
    std::vector<float> grows;
    for (Shown& s : shown) {
        const std::string key = s.item ? s.item->key : std::string("more");
        keys.push_back(key);
        auto [it, fresh] = glides.try_emplace(key);
        Glide& g = it->second;
        if (fresh) {
            g = { s.a, s.b, s.a, s.b, 0, firstDraw ? 0.0 : gnow };
        } else if (g.toA.x != s.a.x || g.toA.y != s.a.y || g.toB.x != s.b.x) {
            const float e = EaseOut(g.at, 0.22);
            g.fromA = ImVec2(g.fromA.x + (g.toA.x - g.fromA.x) * e, g.fromA.y + (g.toA.y - g.fromA.y) * e);
            g.fromB = ImVec2(g.fromB.x + (g.toB.x - g.fromB.x) * e, g.fromB.y + (g.toB.y - g.fromB.y) * e);
            g.toA = s.a, g.toB = s.b, g.at = gnow;
        }
        const float e = EaseOut(g.at, 0.22);
        s.a = ImVec2(g.fromA.x + (g.toA.x - g.fromA.x) * e, g.fromA.y + (g.toA.y - g.fromA.y) * e);
        s.b = ImVec2(g.fromB.x + (g.toB.x - g.fromB.x) * e, g.fromB.y + (g.toB.y - g.fromB.y) * e);
        float grow = 1;
        if (g.bornAt > 0 && gnow - g.bornAt < kTileBackTime) {
            const float u = static_cast<float>((gnow - g.bornAt) / kTileBackTime), x = u - 1;
            grow = 1 + 2.7f * x * x * x + 1.7f * x * x; // (the grow-back's ease, a little past 1 and back)
        }
        grows.push_back(grow);
        gliding |= e < 1 || grow != 1;
    }
    for (auto it = glides.begin(); it != glides.end();) // (forgotten once gone, so coming back counts as new)
        it = std::find(keys.begin(), keys.end(), it->first) == keys.end() ? glides.erase(it) : std::next(it);
    const float t = std::clamp(static_cast<float>(ImGui::GetTime() - ui.dockHoverAt) / kDockLiftTime, 0.0f, 1.0f);
    ui.dockMoving = (!hover.empty() && t < 1) || gliding;
    const float lift = std::max(0.15f, 1 - (1 - t) * (1 - t));
    const int opened = ui.watchPage == Ui::PageWindows ? kWatchWindows : ui.watchPage == Ui::PageVoice ? kWatchVoice : -1; // its page is open below
    for (const bool over : { false, true }) // the one pointed at last, over its neighbors
        for (const Shown& s : shown)
            if (s.hover == over)
                if (ui.pull.phase && s.item && s.item->target == ui.pull.target && s.item->target >= 0) { // it's in your hand
                    DrawTileSlot(dl, s.a, s.b, ui.pull.near_ || ui.pull.phase == 3 ? 1.0f : 0.0f);
                } else if (s.item && s.item->target >= 0 && s.item->target == ui.tileBack && media::SteadyNow() - ui.tileBackAt < kTileBackWait + kTileBackTime) {
                    // pulled off and let go in the room: its slot stays empty a moment, then it grows back in with a bounce
                    const float u = static_cast<float>((media::SteadyNow() - ui.tileBackAt - kTileBackWait) / kTileBackTime);
                    ui.dockMoving = true; // (drawn every frame meanwhile)
                    DrawTileSlot(dl, s.a, s.b, 0);
                    if (u > 0) {
                        const float e = u - 1, grow = 1 + 2.7f * e * e * e + 1.7f * e * e; // ease out, a little past 1 and back
                        const ImVec2 c((s.a.x + s.b.x) * 0.5f, (s.a.y + s.b.y) * 0.5f);
                        const int first = dl->VtxBuffer.Size;
                        DrawWatchTile(dl, ui, s.item, s.a, s.b, 0, false);
                        for (int v = first; v < dl->VtxBuffer.Size; ++v) {
                            ImDrawVert& vx = dl->VtxBuffer[v];
                            vx.pos = ImVec2(c.x + (vx.pos.x - c.x) * grow, c.y + (vx.pos.y - c.y) * grow);
                            const ImVec4 was = ImGui::ColorConvertU32ToFloat4(vx.col);
                            vx.col = ImGui::ColorConvertFloat4ToU32(ImVec4(was.x, was.y, was.z, was.w * std::min(1.0f, u * 3)));
                        }
                    }
                } else {
                    const int first = dl->VtxBuffer.Size;
                    DrawWatchTile(dl, ui, s.item, s.a, s.b, over ? lift : 0, s.pressed);
                    if (const float grow = grows[&s - shown.data()]; grow != 1) { // just starred: it grows in
                        const ImVec2 c((s.a.x + s.b.x) * 0.5f, (s.a.y + s.b.y) * 0.5f);
                        for (int v = first; v < dl->VtxBuffer.Size; ++v)
                            dl->VtxBuffer[v].pos = ImVec2(c.x + (dl->VtxBuffer[v].pos.x - c.x) * grow, c.y + (dl->VtxBuffer[v].pos.y - c.y) * grow);
                    }
                    if (opened >= 0 && s.item && s.item->target == opened) {
                        dl->AddRect(ImVec2(s.a.x - 5, s.a.y - 5), ImVec2(s.b.x + 5, s.b.y + 5), U32(col::Text), kTileRadius + 5, 0, 3.5f);
                    } else if (opened >= 0 && !over) { // the others step back (as the page opens)
                        const float d = 0.38f * f.pageE;
                        for (int v = first; v < dl->VtxBuffer.Size; ++v) {
                            const ImVec4 was = ImGui::ColorConvertU32ToFloat4(dl->VtxBuffer[v].col);
                            dl->VtxBuffer[v].col = ImGui::ColorConvertFloat4ToU32(ImVec4(was.x * (1 - d) + kNight.x * d, was.y * (1 - d) + kNight.y * d, was.z * (1 - d) + kNight.z * d, was.w));
                        }
                    }
                    if (s.item && s.item->target >= 0 && s.item->target == ui.pullGlow) { // its card is held near: let go and it goes back in
                        ImVec4 tint = col::Good;
                        tint.w = 0.35f;
                        dl->AddRectFilled(s.a, s.b, U32(tint), kTileRadius);
                        dl->AddRect(ImVec2(s.a.x - 6, s.a.y - 6), ImVec2(s.b.x + 6, s.b.y + 6), U32(col::Good), kTileRadius + 6, 0, 6.0f);
                    }
                }
}

// What's playing: the cover at the left edge, three square buttons, how far it is along the bottom edge, and once the watch
// is stretched all the way (`grow` 0..1) the words under the title.
static void DrawSongBox(Ui& ui, ImDrawList* dl, ImVec2 a, float width, float grow)
{
    const media::NowPlaying& m = ui.watch.media;
    const float h = kSongH + kSongGrow * grow, barH = 9, radius = 11;
    const ImVec2 b(a.x + width, a.y + h);
    const double pos = m.PositionNow(media::SteadyNow());
    const bool timeline = m.duration > 0;
    auto put = [&](int i, ImVec2 p, ImVec2 q) { ui.watchButtons[i] = ImVec4(p.x - kHudX, p.y, q.x - kHudX, q.y); };
    dl->AddRectFilled(a, b, U32(col::Ink, 0.92f), radius);
    float x = a.x + 18;
    const bool toCard = ui.watchHover == kWatchMediaCard || ui.watchPress == kWatchMediaCard;
    if (ui.texArt) {
        const ImDrawFlags corners = grow > 0.02f ? ImDrawFlags_RoundCornersTopLeft | ImDrawFlags_RoundCornersBottomRight
                                    : timeline   ? ImDrawFlags_RoundCornersTopLeft // (the bar covers the lower one)
                                                 : ImDrawFlags_RoundCornersLeft;
        dl->AddImageRounded(ui.texArt, a, ImVec2(a.x + kSongH, a.y + kSongH), ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, radius, corners);
        x = a.x + kSongH + 16;
    }
    const float midY = a.y + (timeline ? (kSongH - barH) * 0.5f : kSongH * 0.5f);

    // Previous, play / pause, next.
    const bool enabled[3] = { m.canPrevious, m.canPlayPause, m.canNext };
    const float size[3] = { 54, 60, 54 };
    float bx = b.x - 14 - 54 - 10 - 60 - 10 - 54;
    const float textW = bx - 14 - x;
    for (int i = 0; i < 3; ++i) {
        const ImVec2 p(bx, midY - size[i] * 0.5f), q(bx + size[i], midY + size[i] * 0.5f);
        bx = q.x + 10;
        if (enabled[i])
            put(i, p, q);
        const bool hover = ui.watchHover == i, pressed = ui.watchPress == i;
        const float alpha = enabled[i] ? 1.0f : 0.3f;
        dl->AddRectFilled(p, q, i == 1 ? U32(col::Good, (pressed ? 0.8f : 1.0f) * alpha) : U32(col::Track, (pressed ? 1.0f : hover ? 0.95f : 0.8f) * alpha), 10);
        if (hover || pressed)
            dl->AddRect(ImVec2(p.x + 1.5f, p.y + 1.5f), ImVec2(q.x - 1.5f, q.y - 1.5f), U32(i == 1 ? col::Text : col::Good, alpha), 8.5f, 0, 3.5f);
        DrawMediaGlyph(dl, i, ImVec2((p.x + q.x) * 0.5f, midY), 11, m.playing, U32(i == 1 ? col::Ink : col::Text, alpha));
    }

    // The title and the artist; pointing at them or the cover offers the Now playing card, at the bar the time it would jump to.
    const bool seeking = timeline && m.canSeek && ui.watchHover == kWatchSeek && ui.cursorOn;
    const float f = timeline ? static_cast<float>(std::clamp(pos / m.duration, 0.0, 1.0)) : 0;
    const float at = std::clamp((kHudX + ui.cursor.x - a.x) / width, 0.0f, 1.0f);
    std::string under = m.artist;
    if (seeking) {
        const int to = static_cast<int>(at * m.duration), all = static_cast<int>(m.duration);
        char t[40];
        snprintf(t, sizeof(t), "%d:%02d of %d:%02d", to / 60, to % 60, all / 60, all % 60);
        under = t;
    } else if (toCard) {
        under = ui.wrist.cards[kCardMedia].open ? "Close its card" : "Open its card";
    }
    const float titlePx = Em(26), underPx = Em(20);
    const std::string title = Ellipsize(g_fonts.bold, titlePx, m.title.empty() ? "Unknown title" : m.title, textW);
    const float titleY = under.empty() ? midY : midY - 13;
    dl->AddText(g_fonts.bold, titlePx, ImVec2(x, CapsY(g_fonts.bold, titlePx, titleY)), U32(toCard ? col::Good : col::Text), title.c_str());
    if (!under.empty())
        dl->AddText(g_fonts.regular, underPx, ImVec2(x, CapsY(g_fonts.regular, underPx, midY + 16)), U32(toCard || seeking ? col::Good : col::Dim),
            Ellipsize(g_fonts.regular, underPx, under, textW).c_str());
    put(kWatchMediaCard, a, ImVec2(x + textW, a.y + kSongH - (timeline ? 16 : 0)));

    if (grow > 0.3f) { // the words
        const float show = std::clamp((grow - 0.3f) / 0.6f, 0.0f, 1.0f), lx = a.x + 20, lw = width - 40, ly = a.y + kSongH + 12;
        const lyrics::Result* words = ui.wrist.lyrics && ui.watch.lyrics ? ui.watch.lyrics.get() : nullptr;
        dl->PushClipRect(a, ImVec2(b.x, b.y - barH), true);
        if (words && words->found) {
            DrawLyrics(ui, dl, ImVec2(lx, ly), lw, LyricsHeight(Em(25), Em(20)), *words, pos, show, Em(25), Em(20));
        } else {
            const char* say = !ui.wrist.lyrics ? "Lyrics are off" : !words ? "Looking for the lyrics\xE2\x80\xA6" : "No lyrics for this song";
            dl->AddText(g_fonts.semibold, Em(22), ImVec2(lx, ly + 8), U32(col::Dim, show), say);
            if (!ui.wrist.lyrics)
                dl->AddText(g_fonts.regular, Em(19), ImVec2(lx, ly + 46), U32(col::Dim, 0.8f * show), "Turn them on on the panel's Watch page.");
        }
        dl->PopClipRect();
    }

    if (timeline) { // along the bottom edge
        const float top = b.y - (ui.watchHover == kWatchSeek ? barH + 5 : barH), head = a.x + width * f;
        dl->AddRectFilled(ImVec2(a.x, top), b, U32(col::Track), radius, ImDrawFlags_RoundCornersBottom);
        if (head > a.x + 2)
            dl->AddRectFilled(ImVec2(a.x, top), ImVec2(head, b.y), U32(m.playing ? col::Good : col::Dim), radius,
                f > 0.985f ? ImDrawFlags_RoundCornersBottom : ImDrawFlags_RoundCornersBottomLeft);
        if (seeking)
            dl->AddRectFilled(ImVec2(a.x + width * at - 2.5f, top - 5), ImVec2(a.x + width * at + 2.5f, b.y), U32(col::Text), 2);
        if (m.canSeek)
            put(kWatchSeek, ImVec2(a.x, b.y - 15), ImVec2(b.x, b.y + 5));
    }
    InkRect(dl, a, b, radius, U32(col::Pale), 3.0f, 2);
}

// Battery chips: device, level, a bar under it; a bolt while charging.
static void DrawBatteryChips(const Ui& ui, ImDrawList* dl, const Face& f, ImVec2 p, float width)
{
    const float scale = f.chipScale, h = f.chipsH, round = 9 * scale;
    float total = kChipGap * (f.chips.size() - 1);
    for (const float w : f.chips)
        total += w;
    float x = p.x + (width - total * scale) * 0.5f;
    for (size_t i = 0; i < f.chips.size(); ++i) {
        const Ui::Battery& b = ui.watch.batteries[i];
        const float cw = f.chips[i] * scale;
        const ImVec4 lc = b.charging ? col::Accent : b.level > 0.5f ? col::Good : b.level > 0.2f ? col::Warn : col::Bad;
        const ImVec2 a(x, p.y), z(x + cw, p.y + h);
        dl->AddRectFilled(a, z, U32(col::Ink, 0.92f), round);
        InkRect(dl, a, z, round, U32(col::Pale), 2.6f, 3 + static_cast<int>(i));
        // The level bar along the bottom, inside the chip's rounding.
        const float inset = h * 0.25f, by = z.y - 8 * scale;
        dl->AddRectFilled(ImVec2(a.x + inset, by), ImVec2(z.x - inset, by + 4 * scale), U32(col::Track), 2);
        dl->AddRectFilled(ImVec2(a.x + inset, by), ImVec2(a.x + inset + (cw - 2 * inset) * std::clamp(b.level, 0.0f, 1.0f), by + 4 * scale), U32(lc), 2);
        const float cy = p.y + (h - 6 * scale) * 0.5f;
        const float wider = b.kind == 0 ? 7.0f : 0.0f; // (the headset's icon)
        DrawDeviceIcon(dl, b.kind, ImVec2(x + (kChipPad + (kChipIcon + wider) * 0.5f) * scale, cy), 22 * scale, U32(col::Text, 0.85f));
        char t[16];
        snprintf(t, sizeof(t), "%.0f%%", b.level * 100.0f);
        const float px = kChipPx * scale, tx = x + (kChipPad + kChipIcon + wider + kChipText) * scale;
        dl->AddText(g_fonts.semibold, px, ImVec2(tx, CapsY(g_fonts.semibold, px, cy)), U32(col::Text), t);
        if (b.charging) { // lightning bolt
            const float bx = tx + g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, t).x + 9 * scale, s = 8 * scale;
            const ImVec2 pts[] = { { bx + s * 0.2f, cy - s }, { bx - s * 0.5f, cy + s * 0.15f }, { bx, cy + s * 0.15f }, { bx - s * 0.2f, cy + s },
                { bx + s * 0.5f, cy - s * 0.15f }, { bx, cy - s * 0.15f } };
            dl->AddConcavePolyFilled(pts, 6, U32(col::Accent));
        }
        x += cw + kChipGap * scale;
    }
}

// "29/11/2026" and "Sunday" (two lines) as "Sun 29/11": the date is in your own Windows format, whichever end its year is on.
static std::string ShortDate(const std::string& date)
{
    const size_t cut = date.find('\n');
    std::string d = date.substr(0, cut), day = cut == std::string::npos ? "" : date.substr(cut + 1);
    auto digit = [&](size_t i) { return i < d.size() && d[i] >= '0' && d[i] <= '9'; };
    for (size_t i = 0; i < d.size(); ++i)
        if (digit(i) && digit(i + 1) && digit(i + 2) && digit(i + 3)) {
            d.erase(i, 4);
            break;
        }
    auto loose = [](char c) { return c == '/' || c == '-' || c == '.' || c == ' ' || c == ','; };
    while (!d.empty() && loose(d.back()))
        d.pop_back();
    while (!d.empty() && loose(d.front()))
        d.erase(0, 1);
    size_t end = 0; // the weekday's first three letters
    for (int letters = 0; end < day.size(); ++end)
        if ((static_cast<unsigned char>(day[end]) & 0xC0) != 0x80 && ++letters > 3)
            break;
    return day.substr(0, end) + " " + d;
}

// The clock on its sky: the time at the left, the date and the time in VR at the right, on one line.
static void DrawFaceHead(const Ui& ui, ImDrawList* dl, ImVec2 a, ImVec2 b, float left, float right)
{
    const Ui::WatchState& w = ui.watch;
    // "12:11 PM": the digits big, AM/PM small beside them (like a watch).
    std::string digits = w.time, ampm;
    if (const size_t last = w.time.find_last_of("0123456789"); last != std::string::npos && last + 1 < w.time.size()) {
        digits = w.time.substr(0, last + 1);
        ampm = w.time.substr(last + 1);
        for (bool trimmed = true; trimmed;) { // spaces, also no-break ones (C2 A0, narrow E2 80 AF)
            trimmed = false;
            for (const char* sp : { " ", "\xC2\xA0", "\xE2\x80\xAF" })
                if (ampm.rfind(sp, 0) == 0) {
                    ampm.erase(0, std::strlen(sp));
                    trimmed = true;
                }
        }
    }
    const float timePx = Em(62), ampmPx = Em(22), gap = 18;
    float datePx = Em(22);
    const float timeW = g_fonts.bold->CalcTextSizeA(timePx, FLT_MAX, 0.0f, digits.c_str()).x;
    const float clockRight = left + timeW + (ampm.empty() ? 0 : 7 + g_fonts.semibold->CalcTextSizeA(ampmPx, FLT_MAX, 0.0f, ampm.c_str()).x);
    const std::string date = ShortDate(w.date), session = w.session.empty() ? "" : "IN VR " + w.session;
    float sessionX = 0, dateX = 0;
    for (;; datePx -= 1) { // (a long date or a long day: smaller, so it stays clear of the clock)
        sessionX = right - (session.empty() ? 0 : g_fonts.bold->CalcTextSizeA(datePx, FLT_MAX, 0.0f, session.c_str()).x);
        dateX = sessionX - (session.empty() ? 0 : gap) - g_fonts.semibold->CalcTextSizeA(datePx, FLT_MAX, 0.0f, date.c_str()).x;
        if (dateX > clockRight + 14 || datePx < Em(15))
            break;
    }
    DrawSky(dl, ImVec2(a.x + 1, a.y + 1), ImVec2(b.x - 1, a.y + kSkyH), 19, w.hour, ui.wrist.hills, (clockRight + dateX) * 0.5f, std::clamp(b.y - a.y - kSkyH - 6, 0.0f, kSkyFade));

    const SkyInk ink = SkyInks(w.hour);
    const float base = a.y + 68; // the line everything stands on
    auto stand = [&](ImFont* font, float px, float x, const std::string& s, const ImVec4& c) {
        dl->AddText(font, px, ImVec2(x, CapsY(font, px, base - 0.263f * px)), U32(c), s.c_str()); // (half a capital)
    };
    { // the clock printed off-register, pink and cyan, like the CRT sky behind it
        stand(g_fonts.bold, timePx, left - 5, digits, ImVec4(1.0f, 0.24f, 0.5f, 0.8f));
        stand(g_fonts.bold, timePx, left + 2, digits, ImVec4(0.35f, 0.9f, 1.0f, 0.7f));
    }
    stand(g_fonts.bold, timePx, left - 2, digits, ink.clock);
    if (!ampm.empty())
        stand(g_fonts.semibold, ampmPx, left + timeW + 5, ampm, ink.clock);
    stand(g_fonts.semibold, datePx, dateX, date, ink.date);
    if (!session.empty())
        stand(g_fonts.bold, datePx, sessionX, session, ink.session);
}

// The corner you stretch it by: a short stroke; lime while pointed at, held and with the size's name while you pull.
static void DrawFaceCorner(const Ui& ui, ImDrawList* dl, ImVec2 b)
{
    const bool held = ui.watchStretching, hot = held || ui.watchHover == kWatchCorner;
    const ImU32 c = U32(held ? col::Accent2 : hot ? col::Good : col::Pale, hot ? 1.0f : 0.45f);
    if (hot) { // the corner itself, thick
        dl->PathLineTo(ImVec2(b.x, b.y - 58));
        dl->PathArcTo(ImVec2(b.x - 20, b.y - 20), 20, 0, kPi * 0.5f, 12);
        dl->PathLineTo(ImVec2(b.x - 58, b.y));
        dl->PathStroke(c, ImDrawFlags_None, 9.0f);
    } else {
        dl->AddLine(ImVec2(b.x - 8, b.y - 17), ImVec2(b.x - 17, b.y - 8), c, 2.6f);
    }
    if (held) {
        static const char* const kNames[3] = { "Small", "Medium", "Large" };
        const char* name = kNames[std::clamp(static_cast<int>(ui.watchLevel + 0.5f), 0, 2)];
        const float px = Em(22), tw = g_fonts.bold->CalcTextSizeA(px, FLT_MAX, 0.0f, name).x;
        const ImVec2 q(b.x - 22, b.y - 18), p(q.x - tw - 26, q.y - 42);
        dl->AddRectFilled(p, q, U32(col::Text), 9);
        dl->AddText(g_fonts.bold, px, ImVec2(p.x + 13, CapsY(g_fonts.bold, px, (p.y + q.y) * 0.5f)), U32(col::Ink), name);
    }
}

// The whole face in a..b (b.y from Face::Height), its content between left and right.
static void DrawWatchFace(Ui& ui, ImDrawList* dl, const Face& f, ImVec2 a, ImVec2 b, float left, float right)
{
    const float level = ui.watchLevel, open = std::clamp(level, 0.0f, 1.0f), width = right - left;
    for (ImVec4& r : ui.watchButtons)
        r = ImVec4(0, 0, 0, 0);
    DrawHudCard(dl, a, b, ui, 20, false);
    DrawFaceHead(ui, dl, a, b, left, right);
    DrawHudEdge(dl, a, b, ui, 20);
    float y = a.y + kFaceHead;
    if (open > 0.01f) { // the buttons come out from under the clock
        const bool rowMoving = f.tilesShown != f.tilesH, clip = open < 1 || rowMoving; // (a row coming or going: cut at its edge)
        if (clip)
            dl->PushClipRect(ImVec2(a.x, a.y + kFaceHead - 4), ImVec2(b.x, y + open * (f.tilesShown + 16)), true);
        g_tileFlipping = false;
        DrawTiles(ui, dl, f, ImVec2(left, y - (1 - open) * 24), width, open > 0.98f);
        ui.dockMoving |= g_tileFlipping || rowMoving;
        if (clip)
            dl->PopClipRect();
        y += open * (f.tilesShown + 16);
    } else {
        ui.dockHover.clear();
    }
    const bool turning = f.pageE < 1; // a page opening, closing or changing: what's coming fades in and rises 12 px
    const int contentFirst = dl->VtxBuffer.Size;
    if (turning) {
        ui.dockMoving = true;
        dl->PushClipRect(ImVec2(a.x, y - 4), ImVec2(b.x, b.y - 6), true);
    }
    if (f.pageH > 0) {
        if (open > 0.98f)
            (ui.watchPage == Ui::PageWindows ? DrawWindowsPage : DrawVoicePage)(ui, dl, ImVec2(left, y), width, f.pageH);
        y += f.pageH;
    } else if (f.song) {
        const float grow = std::max(0.0f, level - 1);
        DrawSongBox(ui, dl, ImVec2(left, y), width, grow);
        y += kSongH + kSongGrow * grow;
    } else {
        y -= 16 * open;
    }
    if (f.chipsH > 0 && open > 0.01f && f.pageH <= 0) {
        if (open < 1)
            dl->PushClipRect(a, ImVec2(b.x, b.y - 6), true);
        DrawBatteryChips(ui, dl, f, ImVec2(left, y + 18), width);
        if (open < 1)
            dl->PopClipRect();
    }
    if (turning) {
        ShiftFade(dl, contentFirst, 12 * (1 - f.pageE), f.pageE);
        dl->PopClipRect();
    }
    ui.watchButtons[kWatchCorner] = ImVec4(b.x - kHudX - 30, b.y - 26, b.x - kHudX, b.y);
    ui.watchFace = ImVec4(a.x - kHudX, a.y, b.x - kHudX, b.y);
    DrawFaceCorner(ui, dl, b);
}

// One tile of the Buttons card: the icon big, tilted and cut off by the tile's corner, the name and its live line.
static void DrawButtonTile(const Ui& ui, ImDrawList* dl, const dock::Item& it, ImVec2 a, ImVec2 b, bool hover, bool pressed)
{
    const ButtonLook l = LookOf(ui, it);
    const bool edit = ui.buttonsEdit, wide = b.x - a.x > 200, out = edit && !it.starred;
    const ImVec4 tint = l.faded || out ? Mix(kNight, l.tint, 0.5f) : l.tint;
    const bool full = l.full && !edit;
    // Square style (cards1.png): dark with a 3 px edge in its color and a dim shadow of it; on, filled with its color and
    // a white shadow; pointed at, a periwinkle shadow and it lifts (SqLift, at the end).
    bool moving = false;
    const float on = Flip("button." + it.key, full, 0.15, moving); // (fills and empties)
    g_cardAppearing[kCardButtons] |= moving;
    const ImVec4 fill = Mix(Mix(kSqWell, tint, pressed ? 0.3f : 0.0f), Mix(tint, col::Ink, pressed ? 0.25f : 0.0f), on);
    const float radius = kSqRadius, off = hover ? 6.0f : 4.0f;
    const int firstVertex = dl->VtxBuffer.Size;
    const ImVec4 shade = hover ? col::Accent2 : Mix(SqShade(tint), kSqWhite, on);
    dl->AddRectFilled(ImVec2(a.x + off, a.y + off), ImVec2(b.x + off, b.y + off), U32(shade), radius);
    dl->AddRectFilled(a, b, U32(fill), radius);

    dl->PushClipRect(a, b, true);
    {
        const bool word = it.button && it.button->icon != "@slimevr";
        const float s = word ? 78.0f : it.target < 0 ? 62.0f : wide ? 130.0f : 104.0f;
        ImVec2 c(b.x - s * 0.36f, a.y + s * 0.40f);
        if (word)
            c = ImVec2(b.x + (it.button->icon.size() > 1 ? 12 : -6) - 0.5f * g_fonts.bold->CalcTextSizeA(it.button->icon.size() > 2 ? s * 0.72f : s, FLT_MAX, 0.0f, it.button->icon.c_str()).x, a.y + 42);
        else if (it.target < 0)
            c = ImVec2(b.x - s * 0.6f - 2, a.y + 32);
        const ImVec4 front = Mix(tint, col::Ink, on), back = Mix(Mix(kNight, tint, 0.36f), Mix(tint, col::Text, 0.45f), on);
        for (int pass = 0; pass < 2; ++pass) {
            const int first = dl->VtxBuffer.Size;
            const ImVec2 at(c.x + (pass ? 0 : 7), c.y + (pass ? 0 : 7));
            DrawButtonIcon(dl, it, l, at, s, pass ? front : back, pass ? fill : back);
            Transform(dl, first, at, -12.0f * kPi / 180, 1, ImVec2(0, 0));
        }
    }
    dl->PopClipRect();
    // The clip is square: what it left outside the tile's rounded corners on that side is covered again.
    auto corner = [&](ImVec2 at, ImVec2 mid, float from, const ImVec4& color) {
        for (int i = 0; i < 6; ++i) {
            const float u = from + i * kPi / 12, v = u + kPi / 12;
            dl->AddTriangleFilled(at, ImVec2(mid.x + std::cos(u) * radius, mid.y + std::sin(u) * radius),
                ImVec2(mid.x + std::cos(v) * radius, mid.y + std::sin(v) * radius), U32(color));
        }
    };
    const ImDrawListFlags flags = dl->Flags;
    dl->Flags &= ~ImDrawListFlags_AntiAliasedFill; // (smoothing such thin triangles leaves hairlines; the outline covers the edge)
    corner(ImVec2(b.x, a.y), ImVec2(b.x - radius, a.y + radius), -kPi * 0.5f, kNight);
    corner(b, ImVec2(b.x - radius, b.y - radius), 0, shade);
    dl->Flags = flags;
    if (on < 1)
        dl->AddRect(ImVec2(a.x + 1.5f, a.y + 1.5f), ImVec2(b.x - 1.5f, b.y - 1.5f), U32(tint, 1 - on), radius - 1.5f, 0, 3.0f);

    if (edit) {
        DrawStarIcon(dl, ImVec2(a.x + 30, a.y + 32), 18, it.starred ? IM_COL32(255, 194, 77, 255) : U32(col::Dim, 0.45f));
    } else if (it.target == kWatchMic && !l.muted) { // your voice
        static constexpr float kBars[11] = { 10, 18, 30, 24, 36, 28, 34, 20, 14, 24, 12 };
        const float v = std::floor(std::clamp((ui.micLevel + 50.0f) / 35.0f, 0.0f, 1.0f) * 8) / 8;
        for (int i = 0; i < 11; ++i) {
            const float h = 6 + kBars[i] * v, x = a.x + 17 + i * 10.0f;
            dl->AddRectFilled(ImVec2(x, a.y + 34 - h * 0.5f), ImVec2(x + 6, a.y + 34 + h * 0.5f), U32(tint), 3);
        }
    } else if (it.target == kWatchVoice && ui.voice.kind == discord::Voice::InCall) { // who's there, talking ones ringed
        int n = 0;
        for (const discord::Member& m : ui.voice.members) {
            if (m.me || n >= 3)
                continue;
            const ImVec2 c(a.x + 36 + n * 41.0f, a.y + 34);
            DrawFace(dl, m.name, m.avatarUrl, c, 16, FaceColor(n));
            if (m.speaking)
                dl->AddCircle(c, 18.5f, U32(col::Good), 32, 4);
            ++n;
        }
    }
    const float room = b.x - a.x - 28;
    const ImVec4 text = Mix(out ? col::Dim : col::Text, col::Ink, on);
    dl->AddText(g_fonts.bold, 23, ImVec2(a.x + 14, CapsY(g_fonts.bold, 23, b.y - 46)), U32(text), Ellipsize(g_fonts.bold, 23, l.name, room).c_str());
    dl->AddText(g_fonts.semibold, 18, ImVec2(a.x + 14, CapsY(g_fonts.semibold, 18, b.y - 21)), U32(Mix(tint, col::Ink, on)), Ellipsize(g_fonts.semibold, 18, l.info, room).c_str());
    if (hover && !pressed)
        SqLift(dl, firstVertex, a, b, 0.6f); // (a gentler lift than the pads: these are bigger)
}

// The Buttons card's body: FragmentsVR's own, two or three to a row by how many there are, then the add-ons'.
// Only what's between `clipTop` and `clipBottom` can be pressed (it scrolls). Returns its height.
static float DrawButtonsBody(Ui& ui, ImDrawList* dl, ImVec2 p, float width, ImVec2 origin, float clipTop, float clipBottom)
{
    const float gap = 13, tileH = 118;
    const std::vector<dock::Item> items = dock::Items(ui);
    std::vector<dock::Item> own, others;
    for (const int target : { int(kWatchMic), int(kWatchVoice), int(kWatchAlerts), int(kWatchWindows), int(kWatchSound), int(kWatchStats), -1 })
        for (const dock::Item& it : items)
            if (it.target == target)
                (target < 0 ? others : own).push_back(it);
    const Ui::CardView& view = ui.cards[kCardButtons];
    float y = p.y;
    auto row = [&](const std::vector<dock::Item>& list, size_t from, int columns) {
        const float w = (width - (columns - 1) * gap) / columns;
        for (int i = 0; dl && i < columns && from + i < list.size(); ++i) {
            const ImVec2 a(p.x + i * (w + gap), y), b(a.x + w, y + tileH);
            const dock::Item& it = list[from + i];
            if (b.y < clipTop || a.y > clipBottom)
                continue;
            const int index = static_cast<int>(ui.buttonTiles.size());
            const bool press = ui.buttonsEdit || it.target >= 0 || (it.button->enabled && !it.button->id.empty());
            if (press)
                ui.buttonTiles.push_back({ ImVec4(a.x - origin.x, std::max(a.y, clipTop) - origin.y, b.x - origin.x, std::min(b.y, clipBottom) - origin.y), it.key,
                    it.addon ? it.addon->fileName : "", it.button ? it.button->id : "", it.target });
            DrawButtonTile(ui, dl, it, a, b, press && (view.mediaHover[0] == index || view.mediaHover[1] == index), press && view.mediaPress == index);
        }
        y += tileH + gap;
    };
    for (size_t i = 0; i < own.size();) {
        const size_t left = own.size() - i;
        const int columns = left == 1 ? 1 : left == 2 || left == 4 || left == 5 ? 2 : 3;
        row(own, i, columns);
        i += columns;
    }
    if (!others.empty()) {
        if (dl)
            dl->AddText(g_fonts.bold, 21, ImVec2(p.x + 1, CapsY(g_fonts.bold, 21, y + 14)), IM_COL32(255, 122, 166, 255), "Add-ons");
        y += 34;
        for (size_t i = 0; i < others.size(); i += 3)
            row(others, i, 3);
    }
    return y - gap - p.y + 5; // (5: the last row's shadow)
}

// The pointers are drawn in texture pixels, so on a card made bigger they'd grow with it: this
// shrinks one (ring, dot and line together) so its ring is never wider than kPointerMaxRing in the
// room. metersPerPx: the surface's width in meters over its texture's width.
static float PointerFit(float ringPx, float metersPerPx)
{
    constexpr float kPointerMaxRing = 0.009f; // meters (radius)
    return std::min(1.0f, kPointerMaxRing / std::max(1e-6f, ringPx * metersPerPx));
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
        const Face face = MeasureFace(ui, contentW);
        auto topAt = [](float h) { return std::max(8.0f, kHudAnchorY - h * 0.5f); }; // (never off the texture)
        for (int i = 0; i < 3; ++i) { // where its lower edge is at each size, for stretching it
            const float at = face.Height(static_cast<float>(i));
            ui.watchEnds[i] = topAt(at) + at;
        }
        const float h = face.Shown(ui.watchLevel), top = topAt(h);
        ui.hudCards[0] = ImVec4(pad, top, W - pad, top + h);
        DrawWatchFace(ui, dl, face, ImVec2(kHudX + pad, top), ImVec2(kHudX + W - pad, top + h), kHudX + pad + inner, kHudX + pad + inner + contentW);
        next = top + h + 18;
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
        DrawHudCard(dl, ImVec2(kHudX + pad, top), ImVec2(kHudX + W - pad, top + h + 2 * inner), ui, 20);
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
            const float fit = PointerFit(24, WatchWidth(ui.wrist) / kHudWidth);
            const float ring = (24 - 14 * closeness) * fit;
            dl->AddCircleFilled(c, ring, U32(color, 0.10f + 0.15f * closeness), 32);
            dl->AddCircle(c, ring, U32(color, 0.45f + 0.5f * closeness), 32, std::max(1.5f, 3.0f * fit));
            dl->AddCircleFilled(c, (touching ? 8.0f : 5.0f) * std::max(0.6f, fit), U32(touching ? color : col::Text, 0.95f), 20);
            dl->PopClipRect();
            break;
        }
    }
    ImGui::End();
}

// The picker: your screens, then your open windows. Pressing one brings it into VR or puts it away.
static float DrawWindowsBody(Ui& ui, ImDrawList* dl, ImVec2 p, float width, float height, Ui::CardView& view, ImVec2 origin)
{
    ui.deskTargets.clear();
    if (!dl || !ui.desk)
        return height;
    const std::vector<desk::Entry>& list = ui.desk->List();
    auto add = [&](int kind, int index, ImVec2 a, ImVec2 b) {
        ui.deskTargets.push_back({ ImVec4(a.x - origin.x, a.y - origin.y, b.x - origin.x, b.y - origin.y), kind, index });
        if (kind == Ui::DeskTarget::Tile && index >= 0 && index < static_cast<int>(list.size()))
            ui.deskTargets.back().key = list[index].source.Key(); // (pressed by window, not by place in the list)
        const int t = static_cast<int>(ui.deskTargets.size()) - 1;
        return std::pair<bool, bool>(view.mediaHover[0] == t || view.mediaHover[1] == t, view.mediaPress == t);
    };

    // Beside the title: how many are in, and what to do with all of them.
    const int in = static_cast<int>(ui.desk->Windows().size()), shown = ui.desk->Shown();
    const float headY = p.y - 31;
    if (in > 0)
        dl->AddText(g_fonts.bold, Em(22), ImVec2(p.x + 140, CapsY(g_fonts.bold, Em(22), headY)), U32(col::Text), (std::to_string(in) + " in VR").c_str());
    float right = p.x + width - 34 - 14;
    auto pill = [&](int kind, const char* text, bool filled, float lead) {
        const float px = Em(20), tw = g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, text).x, w = tw + 36 + lead;
        const ImVec2 a(right - w, headY - 21), b(right, headY + 21);
        right = a.x - 12;
        const auto [hover, pressed] = add(kind, 0, a, b);
        if (filled)
            dl->AddRectFilled(a, b, U32(pressed ? Mix(kLilac, col::Ink, 0.25f) : kLilac), 10);
        else
            dl->AddRectFilled(a, b, U32(col::Track, pressed ? 1.0f : 0.8f), 10);
        if (hover)
            dl->AddRect(ImVec2(a.x + 1.5f, a.y + 1.5f), ImVec2(b.x - 1.5f, b.y - 1.5f), U32(filled ? col::Text : col::Good), 8.5f, 0, 3.5f);
        dl->AddText(g_fonts.semibold, px, ImVec2(a.x + 18 + lead, CapsY(g_fonts.semibold, px, headY)), U32(filled ? col::Ink : col::Text), text);
        return a;
    };
    if (in > 0) {
        pill(Ui::DeskTarget::AwayAll, "Put all away", false, 0);
        pill(Ui::DeskTarget::HideAll, shown ? "Hide all" : "Show all", false, 0);
    }
    const ImVec2 sw = pill(Ui::DeskTarget::Follow, "Follow me", false, 54);
    {
        const ImVec2 a(sw.x + 14, headY - 13), b(a.x + 46, headY + 13);
        bool moving = false;
        const float on = Flip("windows.follow", ui.wrist.deskFollow, 0.14, moving); // (slides)
        g_cardAppearing[kCardWindows] |= moving;
        dl->AddRectFilled(a, b, U32(Mix(ImVec4(col::Text.x, col::Text.y, col::Text.z, 0.14f), col::Good, on)), 8); // (off: faint, as before)
        const float kx = a.x + 3 + (b.x - a.x - 26) * on;
        dl->AddRectFilled(ImVec2(kx, a.y + 3), ImVec2(kx + 20, b.y - 3), U32(Mix(col::Pale, col::Ink, on)), 6);
    }
    if (in > 0)
        pill(Ui::DeskTarget::BringAll, "Bring all", true, 0);

    if (list.empty()) {
        dl->AddText(g_fonts.regular, Em(22), ImVec2(p.x, p.y + 24), U32(col::Dim), "Looking at what's open on your PC\xE2\x80\xA6");
        return height;
    }
    const float gap = 18, clipTop = p.y + 6, clipBottom = p.y + height;
    dl->PushClipRect(ImVec2(p.x - 8, clipTop), ImVec2(p.x + width + 10, clipBottom + 8), true);
    float y = p.y + 10 - ui.deskScroll;
    auto tile = [&](int i, ImVec2 a, ImVec2 b) {
        if (b.y < clipTop || a.y > clipBottom)
            return;
        const desk::Entry& e = list[i];
        const ImVec4& tint = DeskTint(e.source);
        const auto [hover, pressed] = add(Ui::DeskTarget::Tile, i, ImVec2(a.x, std::max(a.y, clipTop)), ImVec2(b.x, std::min(b.y, clipBottom)));
        const bool inVr = ui.desk->InVr(e.source), big = e.source.screen != 0;
        const float labelH = 74, radius = 12, split = b.y - labelH;
        const ImVec4 label = hover ? Mix(tint, col::Ink, pressed ? 0.25f : 0.0f) : Mix(kNight, tint, 0.16f);
        if (inVr || hover)
            dl->AddRectFilled(ImVec2(a.x + 6, a.y + 6), ImVec2(b.x + 6, b.y + 6), U32(inVr ? col::Good : col::Accent2), radius);
        dl->AddRectFilled(a, b, U32(label), radius);
        if (e.picture) {
            DrawCover(dl, e.picture, e.size, a, ImVec2(b.x, split), radius, IM_COL32_WHITE, ImDrawFlags_RoundCornersTop);
        } else {
            dl->AddRectFilled(a, ImVec2(b.x, split), IM_COL32(13, 10, 24, 255), radius, ImDrawFlags_RoundCornersTop);
            DrawWindowsIcon(dl, ImVec2((a.x + b.x) * 0.5f, (a.y + split) * 0.5f), 54, Mix(kNight, tint, 0.6f), ImVec4(0.051f, 0.039f, 0.094f, 1));
        }
        dl->AddLine(ImVec2(a.x, split), ImVec2(b.x, split), U32(tint), 3);
        InkRect(dl, a, b, radius, U32(tint), hover ? 4.0f : 3.0f, 60 + i);
        const ImVec4 ink = hover ? col::Ink : col::Text, dim = hover ? col::Ink : tint;
        const float room = b.x - a.x - 28 - (big ? 84 : 0);
        dl->AddText(g_fonts.bold, Em(22), ImVec2(a.x + 14, CapsY(g_fonts.bold, Em(22), split + 24)), U32(ink), Ellipsize(g_fonts.bold, Em(22), e.source.title, room).c_str());
        dl->AddText(g_fonts.semibold, Em(18), ImVec2(a.x + 14, CapsY(g_fonts.semibold, Em(18), split + 53)), U32(dim),
            Ellipsize(g_fonts.semibold, Em(18), e.source.minimized ? "Minimized" : e.source.app, room).c_str());
        if (big) { // its number, big, over the corner
            const std::string n = std::to_string(e.source.screen);
            const int firstV = dl->VtxBuffer.Size;
            const float px = Em(106), tw = g_fonts.bold->CalcTextSizeA(px, FLT_MAX, 0.0f, n.c_str()).x;
            const ImVec2 at(b.x - tw - 16, CapsY(g_fonts.bold, px, split + 22));
            dl->AddText(g_fonts.bold, px, ImVec2(at.x + 5, at.y + 5), U32(col::Ink), n.c_str());
            dl->AddText(g_fonts.bold, px, at, U32(hover ? col::Text : tint), n.c_str());
            Transform(dl, firstV, ImVec2(at.x + tw * 0.5f, split + 22), -7 * kPi / 180, 1, ImVec2(0, 0));
        }
        if (inVr) {
            const ImVec2 q(a.x + 10, a.y + 10), z(q.x + 84, q.y + 34);
            dl->AddRectFilled(ImVec2(q.x + 3, q.y + 3), ImVec2(z.x + 3, z.y + 3), U32(col::Ink), 7);
            dl->AddRectFilled(q, z, U32(col::Good), 7);
            CenterText(dl, g_fonts.bold, Em(17), (q.x + z.x) * 0.5f, (q.y + z.y) * 0.5f, U32(col::Ink), "IN VR");
        }
    };
    int screens = 0;
    while (screens < static_cast<int>(list.size()) && list[screens].source.screen)
        ++screens;
    const int columns = std::clamp(screens, 2, 3);
    const float sw_ = (width - (columns - 1) * gap) / columns, sh = columns == 2 ? 270.0f : 220.0f;
    for (int i = 0; i < screens; ++i)
        tile(i, ImVec2(p.x + (i % columns) * (sw_ + gap), y + (i / columns) * (sh + gap)), ImVec2(p.x + (i % columns) * (sw_ + gap) + sw_, y + (i / columns) * (sh + gap) + sh));
    y += (screens + columns - 1) / columns * (sh + gap);
    if (screens < static_cast<int>(list.size())) {
        AddSpacedText(dl, g_fonts.semibold, Em(17), ImVec2(p.x + 2, y + 6), U32(col::Accent), "ON YOUR PC", 2.7f);
        y += 42;
    }
    const float ww = (width - 3 * gap) / 4, wh = 224;
    const int windows = static_cast<int>(list.size()) - screens;
    for (int i = 0; i < windows; ++i) {
        const ImVec2 a(p.x + (i % 4) * (ww + gap), y + (i / 4) * (wh + gap));
        tile(screens + i, a, ImVec2(a.x + ww, a.y + wh));
    }
    y += (windows + 3) / 4 * (wh + gap);
    dl->PopClipRect();
    const float full = y + ui.deskScroll - p.y;
    ui.deskScrollMax = std::max(0.0f, full - height);
    if (ui.deskScroll > ui.deskScrollMax)
        ui.deskScroll = ui.deskScrollMax;
    if (ui.deskScrollMax > 0) {
        const float x = p.x + width + 14, thumb = std::max(30.0f, height * height / full), at = p.y + (height - thumb) * ui.deskScroll / ui.deskScrollMax;
        dl->AddRectFilled(ImVec2(x - 2, p.y), ImVec2(x + 2, p.y + height), U32(col::Text, 0.08f), 2);
        dl->AddRectFilled(ImVec2(x - 3, at), ImVec2(x + 3, at + thumb), U32(kLilac, 0.9f), 3);
    }
    return height;
}

// ---- the bar under a window, and a minimized window's card. Each in its own texture (Ui::extras).

static void DrawDeskBar(const Ui& ui, ImDrawList* dl)
{
    desk::Desk& d = *ui.desk;
    const desk::Window* w = d.Find(d.BarFor());
    if (!w)
        return;
    const ImVec2 a(26, 20), b(desk::kBarW - 26.0f, desk::kBarH - 20.0f);
    const float cy = (a.y + b.y) * 0.5f;
    dl->AddRectFilled(ImVec2(a.x + 6, a.y + 6), ImVec2(b.x + 6, b.y + 6), U32(kLilac), 18);
    DrawHudCard(dl, a, b, ui, 18);
    auto put = [&](int i, float x0, float x1) {
        d.barRects[i] = ImVec4(x0, cy - 37, x1, cy + 37);
        return std::pair<bool, bool>(d.barHover == i, d.barPress == i);
    };
    auto button = [&](int i, float x0, float x1, const ImVec4* fill) { // its box; returns its middle
        const auto [hover, pressed] = put(i, x0, x1);
        const ImVec2 p(x0, cy - 37), q(x1, cy + 37);
        dl->AddRectFilled(p, q, fill ? U32(pressed ? Mix(*fill, col::Ink, 0.25f) : *fill) : U32(col::Track, pressed ? 1.0f : 0.85f), 11);
        if (hover)
            dl->AddRect(ImVec2(p.x + 2, p.y + 2), ImVec2(q.x - 2, q.y - 2), U32(fill ? col::Text : col::Good), 9, 0, 4.0f);
        return ImVec2((x0 + x1) * 0.5f, cy);
    };
    const ImU32 ink = U32(col::Text), dark = U32(col::Ink);
    ImVec2 c = button(desk::kBarAdd, 44, 118, &kLilac);
    dl->AddLine(ImVec2(c.x - 13, c.y), ImVec2(c.x + 13, c.y), dark, 5);
    dl->AddLine(ImVec2(c.x, c.y - 13), ImVec2(c.x, c.y + 13), dark, 5);

    const bool said = !d.barMessage.empty();
    const std::string under = said ? d.barMessage : w->source.app;
    if (said && g_fonts.semibold->CalcTextSizeA(Em(18), FLT_MAX, 0.0f, under.c_str()).x > 250) { // two lines of what went wrong
        const size_t cut = under.rfind(' ', under.size() / 2 + 3);
        dl->AddText(g_fonts.semibold, Em(18), ImVec2(134, CapsY(g_fonts.semibold, Em(18), cy - 14)), U32(col::Warn), under.substr(0, cut).c_str());
        dl->AddText(g_fonts.semibold, Em(18), ImVec2(134, CapsY(g_fonts.semibold, Em(18), cy + 14)), U32(col::Warn), under.substr(cut + 1).c_str());
    } else {
        dl->AddText(g_fonts.bold, Em(23), ImVec2(134, CapsY(g_fonts.bold, Em(23), cy - 15)), ink, Ellipsize(g_fonts.bold, Em(23), w->source.title, 252).c_str());
        dl->AddText(g_fonts.semibold, Em(18), ImVec2(134, CapsY(g_fonts.semibold, Em(18), cy + 17)), U32(said ? col::Warn : col::Dim), Ellipsize(g_fonts.semibold, Em(18), under, 252).c_str());
    }

    // Look or Touch.
    dl->AddRectFilled(ImVec2(402, cy - 37), ImVec2(674, cy + 37), U32(col::Ink), 11);
    for (const bool touch : { false, true }) {
        const int i = touch ? desk::kBarTouch : desk::kBarLook;
        const float x0 = touch ? 538.0f : 402.0f, x1 = x0 + 136;
        const auto [hover, pressed] = put(i, x0, x1);
        const bool on = w->touch == touch;
        if (on)
            dl->AddRectFilled(ImVec2(x0, cy - 37), ImVec2(x1, cy + 37), U32(touch ? col::Good : kLilac), 11);
        if (hover)
            dl->AddRect(ImVec2(x0 + 2, cy - 35), ImVec2(x1 - 2, cy + 35), U32(on ? col::Text : col::Good), 9, 0, 4.0f);
        const ImU32 k = on ? dark : U32(col::Dim);
        const ImVec2 g(x0 + 33, cy);
        if (touch) { // a mouse pointer
            const ImVec2 t(g.x - 8, g.y - 15);
            dl->AddTriangleFilled(t, ImVec2(t.x + 19, t.y + 18), ImVec2(t.x, t.y + 26), k);
            dl->AddLine(ImVec2(t.x + 7, t.y + 17), ImVec2(t.x + 12, t.y + 28), k, 5.5f);
        } else { // an eye
            dl->PathArcTo(ImVec2(g.x, g.y + 9), 18, -kPi * 0.82f, -kPi * 0.18f, 16);
            dl->PathArcTo(ImVec2(g.x, g.y - 9), 18, kPi * 0.18f, kPi * 0.82f, 16);
            dl->PathStroke(k, ImDrawFlags_Closed, 3.4f);
            dl->AddCircleFilled(g, 5, k, 20);
        }
        dl->AddText(g_fonts.bold, Em(21), ImVec2(x0 + 60, CapsY(g_fonts.bold, Em(21), cy)), k, touch ? "Touch" : "Look");
    }

    c = button(desk::kBarKeys, 690, 764, nullptr);
    dl->AddRect(ImVec2(c.x - 21, c.y - 14), ImVec2(c.x + 21, c.y + 14), ink, 5, 0, 3.2f);
    for (int row = 0; row < 2; ++row)
        for (int i = 0; i < 5; ++i)
            dl->AddRectFilled(ImVec2(c.x - 15 + i * 6.5f, c.y - 8 + row * 6.5f), ImVec2(c.x - 11.5f + i * 6.5f, c.y - 4.5f + row * 6.5f), ink, 1);
    dl->AddRectFilled(ImVec2(c.x - 9, c.y + 5), ImVec2(c.x + 9, c.y + 8.5f), ink, 1);

    c = button(desk::kBarSmaller, 780, 842, nullptr);
    dl->AddLine(ImVec2(c.x - 12, c.y), ImVec2(c.x + 12, c.y), ink, 4.4f);
    c = button(desk::kBarBigger, 850, 912, nullptr);
    dl->AddLine(ImVec2(c.x - 12, c.y), ImVec2(c.x + 12, c.y), ink, 4.4f);
    dl->AddLine(ImVec2(c.x, c.y - 12), ImVec2(c.x, c.y + 12), ink, 4.4f);
    c = button(desk::kBarAway, 928, 996, nullptr);
    dl->AddLine(ImVec2(c.x - 10, c.y - 10), ImVec2(c.x + 10, c.y + 10), ink, 4.4f);
    dl->AddLine(ImVec2(c.x - 10, c.y + 10), ImVec2(c.x + 10, c.y - 10), ink, 4.4f);
    for (const ImVec2& at : d.barCursor)
        if (at.x >= 0) {
            dl->AddCircle(at, 15, U32(col::Accent2), 32, 3.5f);
            dl->AddCircleFilled(at, 5, ink, 20);
        }
}

static void DrawDeskNote(const Ui& ui, ImDrawList* dl, const Extra& e)
{
    const desk::Window* w = ui.desk->Find(e.id);
    if (!w)
        return;
    const ImVec2 a(10, 10), b(e.w - 10.0f, e.h - 10.0f), c(e.w * 0.5f, e.h * 0.5f);
    const bool hover = w->dot[0].x >= 0 || w->dot[1].x >= 0;
    dl->AddRectFilled(a, b, IM_COL32(13, 10, 24, 255), 18);
    InkRect(dl, a, b, 18, U32(hover ? col::Good : col::Pale), hover ? 4.5f : 3.5f, 90);
    DrawWindowsIcon(dl, ImVec2(c.x, c.y - 78), 88, ImVec4(1.0f, 0.76f, 0.30f, 1), ImVec4(0.051f, 0.039f, 0.094f, 1));
    CenterText(dl, g_fonts.bold, Em(27), c.x, c.y + 8, U32(col::Text), Ellipsize(g_fonts.bold, Em(27), w->source.title, e.w - 260.0f) + " is minimized");
    const ImVec2 p(c.x - 130, c.y + 46), q(c.x + 130, c.y + 106);
    dl->AddRectFilled(ImVec2(p.x + 5, p.y + 5), ImVec2(q.x + 5, q.y + 5), U32(hover ? col::Text : col::Accent), 11);
    dl->AddRectFilled(p, q, U32(col::Good), 11);
    CenterText(dl, g_fonts.bold, Em(22), c.x, (p.y + q.y) * 0.5f, U32(col::Ink), "Bring it back");
}

void DrawExtraWindows(Ui& ui)
{
    for (size_t i = 0; i < ui.extras.size(); ++i) {
        Extra& e = ui.extras[i];
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(static_cast<float>(e.w), static_cast<float>(e.h)));
        ImGui::Begin(("##extra" + std::to_string(e.id)).c_str(), nullptr,
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNav);
        e.list = ImGui::GetWindowDrawList();
        if (ui.desk)
            e.id < 0 ? DrawDeskBar(ui, e.list) : DrawDeskNote(ui, e.list, e);
        ImGui::End();
    }
}

// A button pulled off the watch, in the middle of its own texture: stretched while it holds on, a burst as it comes loose.
void DrawPullWindow(Ui& ui)
{
    ui.pull.list = nullptr;
    if (!ui.pull.phase)
        return;
    const std::vector<dock::Item> items = dock::Items(ui);
    const auto it = std::find_if(items.begin(), items.end(), [&](const dock::Item& i) { return i.target == ui.pull.target; });
    if (it == items.end())
        return;
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(static_cast<float>(kPullWidth), static_cast<float>(kPullHeight)));
    ImGui::Begin("##pull", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
            ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNav);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ui.pull.list = dl;
    const ImVec2 c(kPullWidth * 0.5f, kPullHeight * 0.5f), half(ui.pull.size.x * 0.5f, ui.pull.size.y * 0.5f);
    if (ui.pull.phase == 2) {
        const float u = static_cast<float>((media::SteadyNow() - ui.pull.looseAt) / 0.3);
        for (int i = 0; u < 1 && i < 12; ++i) {
            const float a = i / 12.0f * 2 * kPi + 0.2f, out = 1 - (1 - u) * (1 - u), len = (1 - u) * 26;
            const ImVec2 d(std::cos(a), std::sin(a)), p(c.x + d.x * (half.x + 8 + 44 * out), c.y + d.y * (half.y + 8 + 44 * out));
            dl->AddLine(p, ImVec2(p.x + d.x * len, p.y + d.y * len), IM_COL32(255, 194, 77, 255), 7);
        }
    }
    const int first = dl->VtxBuffer.Size;
    DrawWatchTile(dl, ui, &*it, ImVec2(c.x - half.x, c.y - half.y), ImVec2(c.x + half.x, c.y + half.y), 0, false);
    if (ui.pull.stretch > 0) { // longer the way it's pulled, thinner across; toward you, a bit bigger
        const float most = (c.x - 10) / half.x; // (inside the texture)
        const float k = ui.pull.stretch, along = std::min(1 + 0.55f * k * ui.pull.flat, most), across = 1 - 0.16f * k * ui.pull.flat, whole = 1 + 0.1f * k * (1 - ui.pull.flat);
        const ImVec2 d = ui.pull.dir;
        float reachX = 0, reachY = 0; // how far the stretched button reaches from the middle
        for (int i = first; i < dl->VtxBuffer.Size; ++i) {
            ImVec2& v = dl->VtxBuffer[i].pos;
            const float x = v.x - c.x, y = v.y - c.y, l = (x * d.x + y * d.y) * along * whole, t = (y * d.x - x * d.y) * across * whole;
            v = ImVec2(c.x + d.x * l - d.y * t, c.y + d.y * l + d.x * t);
            reachX = std::max(reachX, std::fabs(v.x - c.x));
            reachY = std::max(reachY, std::fabs(v.y - c.y));
        }
        // Kept inside the texture: `most` only minded its width, so pulled up or down (or slanted) the button ran past
        // the top or bottom edge and was cut off there (2026-12-20, user: "an awkward clipping look").
        const float fit = std::min({ 1.0f, reachX > 0 ? (c.x - 6) / reachX : 1.0f, reachY > 0 ? (c.y - 6) / reachY : 1.0f });
        if (fit < 1)
            for (int i = first; i < dl->VtxBuffer.Size; ++i) {
                ImVec2& v = dl->VtxBuffer[i].pos;
                v = ImVec2(c.x + (v.x - c.x) * fit, c.y + (v.y - c.y) * fit);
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
    if (v.empty())
        return;
    const float h = b.y - a.y, top = budget > 0 ? budget / 0.6f : *std::max_element(v.begin(), v.end());
    const float bw = (b.x - a.x) / 180.0f; // the probe keeps 180 frames
    float x = b.x - bw * v.size();
    for (const float ms : v) {
        const float bh = std::min(h, h * ms / std::max(top, 0.1f));
        dl->AddRectFilled(ImVec2(x, b.y - bh), ImVec2(x + std::max(1.0f, bw - 0.4f), b.y), U32(FrameColor(ms, budget), 0.9f));
        x += bw;
    }
    if (budget > 0) {
        const float by = b.y - h * 0.6f;
        for (float dx = a.x; dx < b.x; dx += 11)
            dl->AddLine(ImVec2(dx, by), ImVec2(std::min(dx + 6, b.x), by), U32(kSqWhite, 0.55f), 1.5f);
    }
}

// The performance card's content (cards1.png): the frame rate big, a box each for the graphics card and the
// processor with their frame times, then four numbers in a row, and the headset's own four under a line.
// Returns its height; with `dl` null it only measures.
static float DrawStats(const Ui& ui, ImDrawList* dl, ImVec2 p, float width)
{
    const perf::Stats& s = ui.perf;
    const float budget = s.targetFps > 0 ? 1000.0f / s.targetFps : 0;
    float y = p.y;
    char t[96];
    // 87 fps of 90                                average 84.6
    const float fpsPx = 58, rowH0 = 52;
    const ImVec4 fpsColor = s.targetFps <= 0 || s.fps <= 0 ? col::Text
                            : s.fps >= s.targetFps * 0.95f ? col::Good
                            : s.fps >= s.targetFps * 0.75f ? col::Warn
                                                           : col::Bad;
    if (dl) {
        const float base = y + rowH0 * 0.5f + fpsPx * 0.32f; // the numbers' baseline: smaller words sit on it
        auto onBase = [&](ImFont* f, float px, float x, ImU32 c, const char* text) {
            dl->AddText(f, px, ImVec2(x, CapsY(f, px, base - px * 0.35f)), c, text);
            return x + f->CalcTextSizeA(px, FLT_MAX, 0.0f, text).x;
        };
        snprintf(t, sizeof(t), "%.0f", s.fps);
        float x = onBase(g_fonts.bold, fpsPx, p.x, U32(fpsColor), t) + 8;
        x = onBase(g_fonts.semibold, 24, x, U32(col::Text), "fps") + 8;
        if (s.targetFps > 0) {
            snprintf(t, sizeof(t), "of %.0f", s.targetFps);
            onBase(g_fonts.semibold, 20, x, U32(kSqLabel), t);
        }
        snprintf(t, sizeof(t), "average %.1f", s.avgFps);
        onBase(g_fonts.semibold, 20, p.x + width - g_fonts.semibold->CalcTextSizeA(20, FLT_MAX, 0.0f, t).x, U32(kSqLabel), t);
    }
    y += rowH0 + 10;
    // [GPU 53% 67°C  8.9 ms]   [CPU 43%  12.4 ms]   boxes edged in how their frame time is doing, with its graph
    const float gap = 14, colW = (width - gap) * 0.5f, graphH = 46, boxH = 84;
    for (int i = 0; i < 2 && dl; ++i) {
        const float x = p.x + i * (colW + gap);
        const float ms = i == 0 ? s.gpuMs : s.cpuMs;
        const ImVec4 c = FrameColor(ms, budget);
        const ImVec2 a(x, y), b(x + colW, y + boxH);
        SqBox(dl, a, b, c, false);
        const float hy = y + 19;
        dl->AddText(g_fonts.bold, 21, ImVec2(x + 12, CapsY(g_fonts.bold, 21, hy)), U32(col::Text), i == 0 ? "GPU" : "CPU");
        char load[32] = "";
        const float pct = i == 0 ? s.gpuLoad : s.cpuLoad;
        if (i == 0 && s.gpuLoad >= 0 && s.gpuTempC >= 0)
            snprintf(load, sizeof(load), "%.0f%%  %.0f\xC2\xB0" "C", s.gpuLoad, s.gpuTempC);
        else if (pct >= 0)
            snprintf(load, sizeof(load), "%.0f%%", pct);
        const float lx = x + 12 + g_fonts.bold->CalcTextSizeA(21, FLT_MAX, 0.0f, "GPU").x + 8;
        dl->AddText(g_fonts.semibold, 18, ImVec2(lx, CapsY(g_fonts.semibold, 18, hy)), U32(i == 0 && s.gpuTempC >= 83 ? col::Warn : kSqLabel), load);
        snprintf(t, sizeof(t), "%.1f ms", ms);
        const float tw = g_fonts.bold->CalcTextSizeA(19, FLT_MAX, 0.0f, t).x;
        dl->AddText(g_fonts.bold, 19, ImVec2(b.x - 12 - tw, CapsY(g_fonts.bold, 19, hy)), U32(c), t);
        dl->PushClipRect(ImVec2(a.x + 3, a.y + 3), ImVec2(b.x - 3, b.y - 3), true);
        DrawFrameGraph(dl, ImVec2(x + 10, b.y - 3 - graphH), ImVec2(b.x - 10, b.y - 3), i == 0 ? s.gpuHistory : s.cpuHistory, budget);
        dl->PopClipRect();
    }
    y += boxH + 14;
    // VRAM        RAM           Dropped     Reprojected      (label over value, spread across)
    auto row = [&](float rowY, const char* const labels[4], const std::string values[4], const ImVec4 colors[4]) {
        if (!dl)
            return;
        float widths[4], total = 0;
        for (int i = 0; i < 4; ++i) {
            widths[i] = std::max(g_fonts.semibold->CalcTextSizeA(18, FLT_MAX, 0.0f, labels[i]).x, g_fonts.bold->CalcTextSizeA(21, FLT_MAX, 0.0f, values[i].c_str()).x);
            total += widths[i];
        }
        const float spacing = std::max(12.0f, (width - total) / 3);
        float x = p.x;
        for (int i = 0; i < 4; ++i) {
            const float cx = i == 3 ? p.x + width - widths[i] : x; // (the last ends at the right edge)
            dl->AddText(g_fonts.semibold, 18, ImVec2(cx, CapsY(g_fonts.semibold, 18, rowY + 9)), IM_COL32(154, 150, 181, 255), labels[i]);
            dl->AddText(g_fonts.bold, 21, ImVec2(cx, CapsY(g_fonts.bold, 21, rowY + 31)), U32(colors[i]), values[i].c_str());
            x += widths[i] + spacing;
        }
    };
    char a[48], b[48];
    if (s.vramTotalGb > 0)
        snprintf(a, sizeof(a), "%.1f / %.0f GB", s.vramUsedGb, std::round(s.vramTotalGb));
    else
        snprintf(a, sizeof(a), "-");
    snprintf(b, sizeof(b), "%.1f / %.0f GB", s.ramUsedGb, std::round(s.ramTotalGb));
    // Dropped = frames that never reached your eyes. Frames the game was late with aren't in it:
    // the headset re-shows (reprojects) the last one, so they count under Reprojected, the way
    // Steam Link shows them.
    const long long dropped = s.streamDropped >= 0 ? s.streamDropped : static_cast<long long>(s.steamvrDropped);
    {
        static const char* const labels[4] = { "VRAM", "RAM", "Dropped", "Reprojected" };
        snprintf(t, sizeof(t), "%.0f%%", s.reprojectedPct);
        const std::string values[4] = { a, b, std::to_string(dropped), t };
        const ImVec4 colors[4] = { s.vramTotalGb > 0 && s.vramUsedGb > s.vramTotalGb * 0.92f ? col::Warn : col::Text,
            s.ramTotalGb > 0 && s.ramUsedGb > s.ramTotalGb * 0.9f ? col::Warn : col::Text, dropped > 0 ? col::Warn : col::Text, col::Text };
        row(y, labels, values, colors);
    }
    y += 42;
    // ------------------------------------------------
    // Headset GPU   CPU   fps   Decode    (the headset's own load, while a newer Quest app streams)
    if (s.hsValid) {
        y += 12;
        if (dl)
            dl->AddRectFilled(ImVec2(p.x, y), ImVec2(p.x + width, y + 3), U32(kSqFill));
        y += 3 + 10;
        const float hz = s.hsHz > 0 ? s.hsHz : s.targetFps;
        char v[4][24];
        snprintf(v[0], sizeof(v[0]), s.hsGpuPct >= 0 ? "%.0f%%" : "-", s.hsGpuPct);
        snprintf(v[1], sizeof(v[1]), s.hsCpuPct >= 0 ? "%.0f%%" : "-", s.hsCpuPct);
        snprintf(v[2], sizeof(v[2]), "%.0f", s.hsFps);
        snprintf(v[3], sizeof(v[3]), s.hsDecodeMs >= 0 ? "%.1f ms" : "-", s.hsDecodeMs);
        static const char* const labels[4] = { "Headset GPU", "CPU", "fps", "Decode" };
        const std::string values[4] = { v[0], v[1], v[2], v[3] };
        // (GPU past ~60%: the Quest Pro's compositor starts showing a seam now and then, as on the Overview.)
        const ImVec4 colors[4] = { s.hsGpuPct >= 80 ? col::Bad : s.hsGpuPct >= 60 ? col::Warn : col::Text,
            s.hsCpuPct >= 90 ? col::Bad : s.hsCpuPct >= 75 ? col::Warn : col::Text,
            hz <= 0 || s.hsFps >= hz - 3 ? col::Good : s.hsFps >= hz * 0.75f ? col::Warn : col::Bad,
            s.hsDecodeMs >= 25 ? col::Bad : s.hsDecodeMs >= 15 ? col::Warn : col::Text };
        row(y, labels, values, colors);
        y += 42;
    }
    return y - p.y;
}

// A card's header: TITLE ............ info  [pop out / back to wrist] [close]
// Returns its height; records the buttons (window-relative) in `view`.
// The card's top row: its title in bold, a tag beside it, and square buttons at the right ([0] pop out / back to the
// wrist, or the soundboard's +; [1] close). Returns its height (kHeadH).
static float DrawCardHeader(Ui& ui, int kind, ImDrawList* dl, ImVec2 p, float width, ImVec2 origin)
{
    const float side = 40, r = side * 0.5f, gap = 10, titlePx = 28;
    std::string title = "Performance";
    if (kind == kCardMedia)
        title = "Now playing";
    if (kind == kCardSound)
        title = "Soundboard";
    if (kind == kCardFiles)
        title = ui.files.IsOpen() && !ui.files.Req().title.empty() ? ui.files.Req().title : "Files"; // what it's for ("Add a sound")
    if (kind == kCardPhoto)
        title = "Photo";
    if (kind == kCardAlerts)
        title = "Notifications";
    if (kind == kCardVoice)
        title = ui.voice.kind == discord::Voice::InCall && !ui.voice.channel.empty() ? ui.voice.channel : "Voice"; // the channel's name
    if (kind == kCardWindows)
        title = "Windows";
    if (kind == kCardButtons)
        title = ui.buttonsEdit ? "Favorites" : "Buttons";
    if (IsAddonCard(kind)) {
        const addons::Panel* panel = ui.addons ? ui.addons->PanelAt(kind - kCardAddon).panel : nullptr;
        title = panel ? panel->title : "";
    }
    Ui::CardView& view = ui.cards[kind];
    const bool floating = ui.wrist.cards[kind].floating;
    const float cy = p.y + r;
    float right = p.x + width; // what's beside the title stops here
    for (int i = 0; i < 2; ++i) {
        const ImVec2 c(p.x + width - r - (1 - i) * (side + gap), cy); // [0] pop/attach, [1] close (rightmost)
        if (i == 0 && (kind == kCardMedia || kind == kCardButtons || IsFreeCard(kind))) { // Now playing and Files only float, Buttons never does
            view.buttons[0] = ImVec4(0, 0, 0, 0);
            continue;
        }
        right = std::min(right, c.x - r - gap);
        view.buttons[i] = ImVec4(c.x - r - origin.x, c.y - r - origin.y, c.x + r - origin.x, c.y + r - origin.y);
        if (!dl)
            continue;
        const int eyeClose = kind == kCardVoice ? kVoiceClose : kind == kCardAlerts ? kListClose : -1; // (the cards the eyes can close)
        const bool eyed = i == 1 && eyeClose >= 0 && view.eyeOn && view.eyeHover == eyeClose;
        const bool hover = view.hover == i || eyed, pressed = view.press == i;
        SqButton(dl, ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), hover, pressed);
        if (eyed) // (looked at: like its buttons)
            dl->AddRect(ImVec2(c.x - r - 6, c.y - r - 6), ImVec2(c.x + r + 6, c.y + r + 6), U32(col::Good), kSqButtonR + 6, 0, 4.0f);
        const ImU32 ic = U32(col::Text);
        if (i == 1) { // close: x
            dl->AddLine(ImVec2(c.x - 7, c.y - 7), ImVec2(c.x + 7, c.y + 7), ic, 2.6f);
            dl->AddLine(ImVec2(c.x - 7, c.y + 7), ImVec2(c.x + 7, c.y - 7), ic, 2.6f);
        } else if (!floating) { // pop out: a frame with an arrow leaving it up and right
            dl->AddRect(ImVec2(c.x - 8, c.y - 3), ImVec2(c.x + 3, c.y + 8), ic, 2, 0, 2.2f);
            dl->AddLine(ImVec2(c.x - 1, c.y + 1), ImVec2(c.x + 8, c.y - 8), ic, 2.4f);
            dl->AddLine(ImVec2(c.x + 1, c.y - 8), ImVec2(c.x + 8, c.y - 8), ic, 2.4f);
            dl->AddLine(ImVec2(c.x + 8, c.y - 8), ImVec2(c.x + 8, c.y - 1), ic, 2.4f);
        } else { // back to the wrist: an arrow down into a bar
            dl->AddLine(ImVec2(c.x, c.y - 8), ImVec2(c.x, c.y + 3), ic, 2.4f);
            dl->AddLine(ImVec2(c.x - 5, c.y - 2), ImVec2(c.x, c.y + 3), ic, 2.4f);
            dl->AddLine(ImVec2(c.x + 5, c.y - 2), ImVec2(c.x, c.y + 3), ic, 2.4f);
            dl->AddLine(ImVec2(c.x - 8, c.y + 8), ImVec2(c.x + 8, c.y + 8), ic, 2.4f);
        }
    }
    if (kind == kCardSound) { // add sounds (+), left of the pop-out / back-to-watch button (2026-12-20, user: it had no way back to the watch)
        const ImVec2 c(right - r, cy);
        right = c.x - r - gap;
        view.media[kSoundAdd] = ImVec4(c.x - r - origin.x, c.y - r - origin.y, c.x + r - origin.x, c.y + r - origin.y);
        if (dl) {
            const bool hover = view.mediaHover[0] == kSoundAdd || view.mediaHover[1] == kSoundAdd;
            SqButton(dl, ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), hover, view.mediaPress == kSoundAdd);
            dl->AddLine(ImVec2(c.x - 8, c.y), ImVec2(c.x + 8, c.y), U32(col::Text), 2.6f);
            dl->AddLine(ImVec2(c.x, c.y - 8), ImVec2(c.x, c.y + 8), U32(col::Text), 2.6f);
        }
    }
    if (kind == kCardButtons) { // Favorites / Done, beside the x
        const bool edit = ui.buttonsEdit, hover = view.mediaHover[0] == 0 || view.mediaHover[1] == 0, pressed = view.mediaPress == 0;
        const char* label = edit ? "Done" : "Favorites";
        const float px = 20, tw = g_fonts.bold->CalcTextSizeA(px, FLT_MAX, 0.0f, label).x, icon = edit ? 0.0f : 28.0f;
        const ImVec2 b(right, cy + 18), a(b.x - tw - icon - 32, cy - 18);
        right = a.x - gap;
        if (dl) {
            SqButton(dl, a, b, hover, pressed, edit, 1.0f, kSqRadius);
            if (!edit)
                DrawStarIcon(dl, ImVec2(a.x + 26, cy), 10, U32(kSqYellow));
            dl->AddText(g_fonts.bold, px, ImVec2(a.x + 16 + icon, CapsY(g_fonts.bold, px, cy)), U32(edit ? col::Ink : col::Text), label);
            ui.buttonTiles.push_back({ ImVec4(a.x - origin.x, a.y - origin.y, b.x - origin.x, b.y - origin.y) }); // (the first: the header draws before the tiles)
        }
    }
    if (dl) {
        const std::string shown = Ellipsize(g_fonts.bold, titlePx, title, right - p.x);
        const float titleW = g_fonts.bold->CalcTextSizeA(titlePx, FLT_MAX, 0, shown.c_str()).x;
        dl->PushClipRect(ImVec2(p.x - 4, cy - 30), ImVec2(right, cy + 30), true);
        dl->AddText(g_fonts.bold, titlePx, ImVec2(p.x, CapsY(g_fonts.bold, titlePx, cy)), U32(col::Text), shown.c_str());
        const ImVec2 at(p.x + titleW + 16, cy);
        if (kind == kCardAlerts) {
            const int unread = ui.alerts ? ui.alerts->Unread() : 0;
            if (unread > 0)
                SqTag(dl, at, cy, std::to_string(unread) + " new", col::Accent);
            else
                dl->AddText(g_fonts.semibold, 20, ImVec2(at.x, CapsY(g_fonts.semibold, 20, cy)), U32(kSqLabel), "All caught up");
        }
        if (kind == kCardButtons && ui.buttonsEdit) { // while picking, how many
            const int n = dock::Starred(dock::Items(ui));
            const bool over = n >= dock::kSlots && media::SteadyNow() - ui.buttonsFullAt < 2.5; // (tried one more)
            // Tried one more: the tag says so with a little shake (0.35 s), like a "no".
            const float since = static_cast<float>(media::SteadyNow() - ui.buttonsFullAt);
            const float shake = over && since < 0.35f ? std::sin(since * 55.0f) * 7.0f * (1 - since / 0.35f) : 0.0f;
            if (over && since < 0.35f)
                g_cardAppearing[kCardButtons] = true;
            SqTag(dl, ImVec2(at.x + shake, at.y), cy, over ? "Take one off first" : std::to_string(n) + " of " + std::to_string(dock::kSlots), over ? col::Warn : kSqYellow);
        }
        if (kind == kCardPhoto && ui.photoView.list.size() > 1) // "3 of 12"
            SqTag(dl, at, cy, std::to_string(ui.photoView.index + 1) + " of " + std::to_string(ui.photoView.list.size()), kSqYellow);
        dl->PopClipRect();
    }
    return kHeadH;
}

// The soundboard card's body (sound2.png): 4 x 2 pads edged in each sound's color (the playing one filled with it; the
// one pointed at lifts; with more than 7 sounds the last pad turns the page), the playing sound's buttons and bar, then
// the volume bar, the "Hear it too" switch and Edit. Records its targets in view.media (kSound*, card pixels). Returns
// its height. (DrawSoundBody, below the icons it uses.)
void DrawTrashIcon(ImDrawList* dl, ImVec2 c, float s, ImU32 color)
{
    const float th = std::max(1.5f, s * 0.1f);
    dl->AddLine(ImVec2(c.x - 0.42f * s, c.y - 0.3f * s), ImVec2(c.x + 0.42f * s, c.y - 0.3f * s), color, th); // lid
    dl->AddLine(ImVec2(c.x - 0.13f * s, c.y - 0.44f * s), ImVec2(c.x + 0.13f * s, c.y - 0.44f * s), color, th); // handle
    const ImVec2 body[] = { { c.x - 0.31f * s, c.y - 0.18f * s }, { c.x - 0.24f * s, c.y + 0.46f * s },
        { c.x + 0.24f * s, c.y + 0.46f * s }, { c.x + 0.31f * s, c.y - 0.18f * s } };
    dl->AddPolyline(body, 4, color, ImDrawFlags_None, th);
    dl->AddLine(ImVec2(c.x - 0.08f * s, c.y - 0.06f * s), ImVec2(c.x - 0.07f * s, c.y + 0.32f * s), color, th * 0.8f);
    dl->AddLine(ImVec2(c.x + 0.08f * s, c.y - 0.06f * s), ImVec2(c.x + 0.07f * s, c.y + 0.32f * s), color, th * 0.8f);
}

void DrawScissorsIcon(ImDrawList* dl, ImVec2 c, float s, ImU32 color)
{
    const float th = std::max(1.5f, s * 0.1f), r = 0.15f * s;
    const ImVec2 l(c.x - 0.22f * s, c.y + 0.3f * s), rr(c.x + 0.22f * s, c.y + 0.3f * s); // finger loops
    dl->AddCircle(l, r, color, 16, th);
    dl->AddCircle(rr, r, color, 16, th);
    dl->AddLine(ImVec2(l.x + r * 0.6f, l.y - r * 0.8f), ImVec2(c.x + 0.24f * s, c.y - 0.48f * s), color, th); // blades, crossing
    dl->AddLine(ImVec2(rr.x - r * 0.6f, rr.y - r * 0.8f), ImVec2(c.x - 0.24f * s, c.y - 0.48f * s), color, th);
}

static float DrawSoundBody(Ui& ui, ImDrawList* dl, ImVec2 p, float width, Ui::CardView& view, ImVec2 origin)
{
    // Each sound's color (SoundInfo::color), the mockup's palette in the order the dots had: lime, coral, periwinkle, amber, pink, sky.
    static const ImVec4 kPad[] = { col::Good, ImVec4(1.0f, 0.478f, 0.349f, 1), col::Accent2, kSqYellow, col::Accent, ImVec4(0.439f, 0.831f, 1.0f, 1) };
    auto put = [&](int i, ImVec2 a, ImVec2 b) { view.media[i] = ImVec4(a.x - origin.x, a.y - origin.y, b.x - origin.x, b.y - origin.y); };
    auto lit = [&](int i) { return view.mediaHover[0] == i || view.mediaHover[1] == i; };
    const float gap = 12, padW = (width - 3 * gap) / 4, padH = 78;
    const sb::PlayState& st = ui.soundState;
    view.media[kSoundPageBack] = ImVec4(0, 0, 0, 0); // (set below when the sounds take more than one page)
    int lifted = -1; // the pad being pointed at: drawn last, so it lifts over its neighbours
    // Another page: the pads slide in a quarter of the width from the side you went to and fade up (0.2 s). Edit mode: the
    // trash badges grow in one after another (2026-12-20).
    static int pageWas = -1;
    static double pageAt = 0, editAt = 0;
    static float pageDir = 1;
    static bool editWas = false;
    if (pageWas >= 0 && ui.soundPage != pageWas) {
        pageAt = media::SteadyNow();
        const int last = SoundPages(ui) - 1; // (past the last page comes the first again: still "next")
        pageDir = (ui.soundPage > pageWas && !(pageWas == 0 && ui.soundPage == last && last > 1)) || (ui.soundPage == 0 && pageWas == last) ? 1.0f : -1.0f;
    }
    pageWas = ui.soundPage;
    if (ui.soundEdit && !editWas)
        editAt = media::SteadyNow();
    editWas = ui.soundEdit;
    const float pageE = EaseOut(pageAt, 0.2);
    bool badgesGrowing = false;
    const int padsFirst = dl ? dl->VtxBuffer.Size : 0;
    if (dl && pageE < 1)
        dl->PushClipRect(ImVec2(p.x - 14, p.y - 14), ImVec2(p.x + width + 14, p.y + 2 * padH + gap + 14), true);
    for (int pass = 0; pass < 2; ++pass)
    for (int i = 0; i < kSoundPads; ++i) {
        const ImVec2 a(p.x + (i % 4) * (padW + gap), p.y + (i / 4) * (padH + gap)), b(a.x + padW, a.y + padH);
        const int s = SoundPadIndex(ui, i);
        if (pass == 1 && i != lifted)
            continue;
        if (s == kPadNone) {
            view.media[i] = ImVec4(0, 0, 0, 0);
            continue;
        }
        if (s == kPadMore) { // the page pad: back on its left half, forward on its right, "1 / 3" between
            const float mid = (a.x + b.x) * 0.5f;
            put(kSoundPageBack, a, ImVec2(mid, b.y));
            put(i, ImVec2(mid, a.y), b);
            if (!dl || pass == 1)
                continue;
            const bool backLit = lit(kSoundPageBack) || view.mediaPress == kSoundPageBack, nextLit = lit(i) || view.mediaPress == i;
            dl->AddRectFilled(a, b, U32(kSqFill), kSqRadius);
            if (backLit || nextLit) // the half being pointed at
                dl->AddRectFilled(backLit ? a : ImVec2(mid, a.y), backLit ? ImVec2(mid, b.y) : b, U32(kSqHover), kSqRadius,
                    backLit ? ImDrawFlags_RoundCornersLeft : ImDrawFlags_RoundCornersRight);
            const float cy = (a.y + b.y) * 0.5f, arm = 8;
            const ImU32 backC = U32(backLit ? col::Good : col::Text), nextC = U32(nextLit ? col::Good : col::Text);
            const float bx = a.x + 20, nx = b.x - 20; // chevrons: < at the left, > at the right
            dl->AddLine(ImVec2(bx + arm * 0.5f, cy - arm), ImVec2(bx - arm * 0.5f, cy), backC, 3.2f);
            dl->AddLine(ImVec2(bx - arm * 0.5f, cy), ImVec2(bx + arm * 0.5f, cy + arm), backC, 3.2f);
            dl->AddLine(ImVec2(nx - arm * 0.5f, cy - arm), ImVec2(nx + arm * 0.5f, cy), nextC, 3.2f);
            dl->AddLine(ImVec2(nx + arm * 0.5f, cy), ImVec2(nx - arm * 0.5f, cy + arm), nextC, 3.2f);
            char page[16];
            snprintf(page, sizeof(page), "%d / %d", ui.soundPage % SoundPages(ui) + 1, SoundPages(ui));
            const ImVec2 ts = g_fonts.bold->CalcTextSizeA(18, FLT_MAX, 0, page);
            dl->AddText(g_fonts.bold, 18, ImVec2(mid - ts.x * 0.5f, CapsY(g_fonts.bold, 18, cy)), U32(col::Text), page);
            continue;
        }
        if (pass == 0)
            put(i, a, b);
        if (!dl)
            continue;
        const bool hover = lit(i), pressed = view.mediaPress == i;
        if (pass == 0 && hover && !pressed) { // (drawn in the second pass)
            lifted = i;
            continue;
        }
        const int first = dl->VtxBuffer.Size;
        const sb::SoundInfo& snd = ui.sounds[s];
        if (ui.soundEdit && snd.file == ui.soundAsk) { // removing: waiting for the second tap
            static std::string askWas; // (it pops when it turns red: 0.2 s)
            static double askAt = 0;
            if (askWas != ui.soundAsk) {
                askWas = ui.soundAsk;
                askAt = media::SteadyNow();
            }
            const float pop = EaseOut(askAt, 0.2);
            if (pop < 1)
                g_cardAppearing[kCardSound] = true;
            struct Pop { ImDrawList* dl; int first; ImVec2 c; float s; ~Pop() { for (int v = first; v < dl->VtxBuffer.Size; ++v) dl->VtxBuffer[v].pos = ImVec2(c.x + (dl->VtxBuffer[v].pos.x - c.x) * s, c.y + (dl->VtxBuffer[v].pos.y - c.y) * s); } };
            const Pop scaled{ dl, first, ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), 0.9f + 0.1f * pop + 0.06f * std::sin(3.14159f * pop) };
            SqBox(dl, a, b, kSqRed, true, hover);
            const float t1 = 23, t2 = 17;
            const ImVec2 s1 = g_fonts.bold->CalcTextSizeA(t1, FLT_MAX, 0, "Remove?");
            const ImVec2 s2 = g_fonts.semibold->CalcTextSizeA(t2, FLT_MAX, 0, "tap again");
            const float cy = (a.y + b.y) * 0.5f;
            dl->AddText(g_fonts.bold, t1, ImVec2((a.x + b.x - s1.x) * 0.5f, CapsY(g_fonts.bold, t1, cy - 10)), U32(col::Ink), "Remove?");
            dl->AddText(g_fonts.semibold, t2, ImVec2((a.x + b.x - s2.x) * 0.5f, CapsY(g_fonts.semibold, t2, cy + 15)), U32(col::Ink), "tap again");
            if (hover && !pressed)
                SqLift(dl, first, a, b);
            continue;
        }
        const bool playing = st.index == s;
        const ImVec4& c = snd.failed ? col::Dim : kPad[snd.color % 6];
        SqBox(dl, a, b, c, playing, hover && !pressed);
        const ImU32 ink = U32(playing ? col::Ink : snd.failed ? col::Dim : col::Text);
        // the name, up to two lines
        const float namePx = 20, nameW = padW - 22;
        dl->PushClipRect(ImVec2(a.x + 8, a.y + 4), ImVec2(b.x - 6, b.y - 24), true);
        dl->AddText(g_fonts.bold, namePx, ImVec2(a.x + 11, a.y + 6), ink, snd.name.c_str(), nullptr, nameW);
        dl->PopClipRect();
        char len[24];
        const int secs = static_cast<int>(std::ceil(snd.Length()));
        if (snd.failed)
            snprintf(len, sizeof(len), "can't play");
        else
            snprintf(len, sizeof(len), "%d:%02d", secs / 60, secs % 60);
        float lx = a.x + 11;
        const float ly = b.y - 15;
        if (playing) { // a small play triangle before it
            dl->AddTriangleFilled(ImVec2(lx, ly - 6), ImVec2(lx + 10, ly), ImVec2(lx, ly + 6), U32(col::Ink));
            lx += 15;
        }
        dl->AddText(playing ? g_fonts.bold : g_fonts.semibold, 17, ImVec2(lx, CapsY(g_fonts.semibold, 17, ly)), playing ? ink : U32(col::Text, 0.8f), len);
        if (ui.soundEdit) { // a trash badge over the bottom right corner
            const ImVec2 ta(b.x - 21, b.y - 21), tb(b.x + 8, b.y + 8), tc((ta.x + tb.x) * 0.5f, (ta.y + tb.y) * 0.5f);
            const float grow = editAt > 0 ? EaseOut(editAt + 0.025 * i, 0.18) : 1.0f;
            const bool waiting = media::SteadyNow() < editAt + 0.025 * i;
            badgesGrowing |= grow < 1 || waiting;
            if (!waiting) {
                const int badgeFirst = dl->VtxBuffer.Size;
                dl->AddRectFilled(ta, tb, U32(col::Ink), 8);
                dl->AddRect(ta, tb, U32(col::Warn), 8, 0, 2.5f);
                DrawTrashIcon(dl, ImVec2(tc.x, tc.y + 1), 17, U32(col::Warn));
                if (grow < 1)
                    for (int v = badgeFirst; v < dl->VtxBuffer.Size; ++v)
                        dl->VtxBuffer[v].pos = ImVec2(tc.x + (dl->VtxBuffer[v].pos.x - tc.x) * grow, tc.y + (dl->VtxBuffer[v].pos.y - tc.y) * grow);
            }
        }
        if (hover && !pressed)
            SqLift(dl, first, a, b);
    }
    if (dl && pageE < 1) {
        const float dx = pageDir * (1 - pageE) * width * 0.25f;
        for (int v = padsFirst; v < dl->VtxBuffer.Size; ++v)
            dl->VtxBuffer[v].pos.x += dx;
        ShiftFade(dl, padsFirst, 0, pageE);
        dl->PopClipRect();
    }
    g_cardAppearing[kCardSound] |= pageE < 1 || badgesGrowing;
    float y = p.y + 2 * padH + gap;
    if (ui.sounds.empty() && dl) {
        dl->AddText(g_fonts.semibold, 20, ImVec2(p.x + 4, p.y + 14), U32(kSqLabel), "No sounds yet. Press + to add some, or put MP3 or WAV files in");
        dl->AddText(g_fonts.bold, 20, ImVec2(p.x + 4, p.y + 42), U32(col::Text), "Documents\\FragmentsVR\\Sounds");
    }
    // [||] [] 0:12 ====o----- 1:30   the sound playing into the mic: play / pause, stop, and its bar (drag along it to move through it)
    {
        y += 12;
        const float rowH = 40, cy = y + rowH * 0.5f, clockPx = 19, btnD = 40, btnGap = 12;
        const bool playing = st.index >= 0 && st.index < static_cast<int>(ui.sounds.size());
        const float total = playing ? std::ceil(ui.sounds[st.index].Length()) : 0;
        const float f = std::clamp(ui.soundScrub >= 0 && playing ? ui.soundScrub : st.progress, 0.0f, 1.0f);
        auto clock = [](float sec) {
            const int t = static_cast<int>(std::max(0.0f, sec));
            char b[16];
            snprintf(b, sizeof(b), "%d:%02d", t / 60, t % 60);
            return std::string(b);
        };
        const float labelW = g_fonts.semibold->CalcTextSizeA(clockPx, FLT_MAX, 0, total >= 600 ? "00:00" : "0:00").x;
        const bool paused = playing && st.paused;
        const ImVec2 pa(p.x, y), sa(p.x + btnD + btnGap, y);
        const float clockX = sa.x + btnD + 14;
        const float x0 = clockX + labelW + 14, x1 = p.x + width - labelW - 14;
        if (playing) {
            put(kSoundPause, ImVec2(pa.x - 4, y - 4), ImVec2(pa.x + btnD + btnGap * 0.5f, y + rowH + 4));
            put(kSoundStop, ImVec2(sa.x - btnGap * 0.5f, y - 4), ImVec2(sa.x + btnD + 6, y + rowH + 4));
            put(kSoundSeek, ImVec2(x0 - 10, y - 4), ImVec2(x1 + 10, y + rowH + 4));
        } else {
            view.media[kSoundPause] = view.media[kSoundStop] = view.media[kSoundSeek] = ImVec4(0, 0, 0, 0);
        }
        if (dl) {
            const float a = playing ? 1.0f : 0.35f;
            for (int b = 0; b < 2; ++b) { // play / pause (lime while playing), stop
                const int target = b == 0 ? kSoundPause : kSoundStop;
                const ImVec2 at = b == 0 ? pa : sa;
                const bool hot = playing && (lit(target) || view.mediaPress == target), go = b == 0 && playing && !paused;
                SqButton(dl, at, ImVec2(at.x + btnD, at.y + btnD), hot, playing && view.mediaPress == target, go, a);
                const ImVec2 c(at.x + btnD * 0.5f, at.y + btnD * 0.5f);
                const ImU32 ic = U32(go ? col::Ink : col::Text, a);
                if (b == 1) {
                    dl->AddRectFilled(ImVec2(c.x - 6.5f, c.y - 6.5f), ImVec2(c.x + 6.5f, c.y + 6.5f), ic, 2);
                } else if (playing && !paused) { // pause bars
                    dl->AddRectFilled(ImVec2(c.x - 7, c.y - 8), ImVec2(c.x - 2, c.y + 8), ic, 1.5f);
                    dl->AddRectFilled(ImVec2(c.x + 2, c.y - 8), ImVec2(c.x + 7, c.y + 8), ic, 1.5f);
                } else { // play
                    dl->AddTriangleFilled(ImVec2(c.x - 5, c.y - 9), ImVec2(c.x + 9, c.y), ImVec2(c.x - 5, c.y + 9), ic);
                }
            }
            const std::string done = clock(f * total), all = clock(total);
            dl->AddText(g_fonts.semibold, clockPx, ImVec2(clockX, CapsY(g_fonts.semibold, clockPx, cy)), U32(kSqLabel, a), playing ? done.c_str() : "0:00");
            const float tw = g_fonts.semibold->CalcTextSizeA(clockPx, FLT_MAX, 0, playing ? all.c_str() : "0:00").x;
            dl->AddText(g_fonts.semibold, clockPx, ImVec2(p.x + width - tw, CapsY(g_fonts.semibold, clockPx, cy)), U32(kSqLabel, a), playing ? all.c_str() : "0:00");
            const bool hover = playing && (lit(kSoundSeek) || ui.soundScrub >= 0);
            const float bh = hover ? 12.0f : 9.0f, fx = x0 + (x1 - x0) * (playing ? f : 0.0f);
            dl->AddRectFilled(ImVec2(x0, cy - bh * 0.5f), ImVec2(x1, cy + bh * 0.5f), U32(kSqFill, a), bh * 0.5f);
            if (playing) {
                const ImVec4 fill = paused ? col::Dim : col::Good;
                if (fx > x0 + 1)
                    dl->AddRectFilled(ImVec2(x0, cy - bh * 0.5f), ImVec2(fx, cy + bh * 0.5f), U32(fill), bh * 0.5f);
                dl->AddCircleFilled(ImVec2(fx, cy), hover ? 12.5f : 10.5f, U32(kSqWhite), 20);
                if (lit(kSoundSeek) && ui.soundScrub < 0) // where a trigger pull would jump to
                    for (int h = 0; h < 2; ++h)
                        if (view.mediaHover[h] == kSoundSeek && view.cursorOn[h]) {
                            const float hx = std::clamp(view.cursor[h].x + origin.x, x0, x1);
                            dl->AddCircle(ImVec2(hx, cy), 13.0f, U32(col::Good), 20, 2.5f);
                        }
            }
        }
        y += rowH;
    }
    // Volume ............ (o) Hear it too   [Edit]
    y += 5;
    const float rowH = 40, cy = y + rowH * 0.5f, labelPx = 19;
    const float swW = 50, swH = 28;
    // Edit / Done (removing sounds), at the right end.
    const char* editLabel = ui.soundEdit ? "Done" : "Edit";
    const float editPx = 20, editW = g_fonts.bold->CalcTextSizeA(editPx, FLT_MAX, 0, "Done").x + 36;
    const ImVec2 ea(p.x + width - editW, cy - 19), eb(p.x + width, cy + 19);
    if (ui.sounds.empty() && !ui.soundEdit)
        view.media[kSoundEdit] = ImVec4(0, 0, 0, 0);
    else {
        put(kSoundEdit, ImVec2(ea.x - 4, y), ImVec2(eb.x, y + rowH));
        if (dl) {
            const bool eh = lit(kSoundEdit);
            SqButton(dl, ea, eb, eh, view.mediaPress == kSoundEdit, ui.soundEdit, 1.0f, kSqRadius);
            const ImVec2 ts = g_fonts.bold->CalcTextSizeA(editPx, FLT_MAX, 0, editLabel);
            dl->AddText(g_fonts.bold, editPx, ImVec2((ea.x + eb.x - ts.x) * 0.5f, CapsY(g_fonts.bold, editPx, cy)), U32(ui.soundEdit ? col::Ink : col::Text), editLabel);
        }
    }
    const float hearW = g_fonts.semibold->CalcTextSizeA(labelPx, FLT_MAX, 0, "Hear it too").x;
    const float hearX = ea.x - 16 - hearW - 10 - swW;
    const float volW = g_fonts.semibold->CalcTextSizeA(labelPx, FLT_MAX, 0, "Volume").x;
    const float barX0 = p.x + volW + 18, barX1 = hearX - 26;
    const bool note = !ui.soundNote.empty() && media::SteadyNow() - ui.soundNoteAt < 4.0; // "Removed X" in place of the volume row
    if (note) {
        view.media[kSoundVolume] = view.media[kSoundHear] = ImVec4(0, 0, 0, 0);
        if (dl) {
            dl->PushClipRect(ImVec2(p.x, y), ImVec2(ea.x - 14, y + rowH), true);
            const float a = MessageFade(kCardSound, ui.soundNoteAt, 4.0); // (fades in rising 6 px, and out)
            dl->AddText(g_fonts.bold, labelPx, ImVec2(p.x + 2, CapsY(g_fonts.bold, labelPx, cy) + 6 * (1 - std::min(1.0f, static_cast<float>((media::SteadyNow() - ui.soundNoteAt) / 0.15)))), U32(col::Good, a), ui.soundNote.c_str());
            dl->PopClipRect();
        }
    } else {
        put(kSoundVolume, ImVec2(barX0 - 8, y), ImVec2(barX1 + 8, y + rowH));
        put(kSoundHear, ImVec2(hearX - 6, y), ImVec2(hearX + swW + 10 + hearW + 6, y + rowH));
    }
    const int volumeFirst = dl ? dl->VtxBuffer.Size : 0;
    if (dl && ui.board && !note) {
        const float vol = ui.soundVolumeDrag >= 0 ? ui.soundVolumeDrag : ui.board->Volume(); // (dragging: where the knob is)
        dl->AddText(g_fonts.semibold, labelPx, ImVec2(p.x, CapsY(g_fonts.semibold, labelPx, cy)), U32(kSqLabel), "Volume");
        const bool vh = lit(kSoundVolume) || ui.soundVolumeDrag >= 0;
        const float bh = vh ? 12.0f : 9.0f;
        dl->AddRectFilled(ImVec2(barX0, cy - bh * 0.5f), ImVec2(barX1, cy + bh * 0.5f), U32(kSqFill), bh * 0.5f);
        const float kx = barX0 + (barX1 - barX0) * vol;
        dl->AddRectFilled(ImVec2(barX0, cy - bh * 0.5f), ImVec2(kx, cy + bh * 0.5f), U32(col::Good), bh * 0.5f);
        dl->AddCircleFilled(ImVec2(kx, cy), vh ? 12.5f : 10.5f, U32(kSqWhite), 20);
        if (vh && ui.soundVolumeDrag < 0 && view.cursorOn[0] + view.cursorOn[1]) { // where pressing would set it
            for (int h = 0; h < 2; ++h)
                if (view.mediaHover[h] == kSoundVolume) {
                    const float px = std::clamp(view.cursor[h].x + origin.x, barX0, barX1);
                    dl->AddRectFilled(ImVec2(px - 1.5f, cy - 12), ImVec2(px + 1.5f, cy + 12), U32(col::Good, 0.8f));
                }
        }
        const bool hh = lit(kSoundHear);
        bool moving = false;
        const float on = Flip("sound.hear", ui.board->HearToo(), 0.14, moving); // (slides)
        g_cardAppearing[kCardSound] |= moving;
        const ImVec2 sa(hearX, cy - swH * 0.5f), sz(hearX + swW, cy + swH * 0.5f);
        dl->AddRectFilled(sa, sz, U32(Mix(kSqFill, col::Good, on)), swH * 0.5f);
        if (hh)
            dl->AddRect(ImVec2(sa.x - 3, sa.y - 3), ImVec2(sz.x + 3, sz.y + 3), U32(on > 0.5f ? kSqWhite : col::Good), swH * 0.5f + 3, 0, 2.5f);
        dl->AddCircleFilled(ImVec2(sa.x + swH * 0.5f + (swW - swH) * on, cy), swH * 0.5f - 3, U32(Mix(kSqLabel, col::Ink, on)), 20);
        dl->AddText(g_fonts.semibold, labelPx, ImVec2(sz.x + 10, CapsY(g_fonts.semibold, labelPx, cy)), U32(col::Text), "Hear it too");
    }
    if (dl && !note && ui.soundNoteAt > 0) // the note just went: the volume row fades back in (0.2 s)
        if (const double age = media::SteadyNow() - ui.soundNoteAt; age >= 4.0 && age < 4.2) {
            ShiftFade(dl, volumeFirst, 0, static_cast<float>((age - 4.0) / 0.2));
            g_cardAppearing[kCardSound] = true;
        }
    y += rowH;
    return y - p.y;
}

// One watch card: its own window off to the side (kCardY), rendered to its own texture and
// overlay (see RenderTo, RunOverlay). The card sits at the texture's bottom edge, so the
// overlay can be placed with that edge just above the watch.
// ---- The Files card (files.h): toolbar (back, forward, up, the path), Quick access and This PC
// down the left, the folder in columns, and the selected file with its buttons along the bottom.
// Records what can be pressed in ui.files.targets (card pixels).

static const ImVec4 kFilesWell(0.063f, 0.059f, 0.118f, 1.0f);   // #100f1e, the sunken boxes
static const ImVec4 kFilesRule(0.165f, 0.157f, 0.259f, 1.0f);   // #2a2842
static const ImVec4 kFilesSel(0.149f, 0.137f, 0.314f, 1.0f);    // #262350
static const ImVec4 kFilesHover(0.114f, 0.102f, 0.188f, 1.0f);  // #1d1a30

// The card's icons on a 24-unit grid centered on c.
static void DrawFileIcon(ImDrawList* dl, files::Icon icon, ImVec2 c, float s, ImU32 color)
{
    const float u = s / 24.0f;
    auto P = [&](float x, float y) { return ImVec2(c.x + (x - 12) * u, c.y + (y - 12) * u); };
    switch (icon) {
    case files::Icon::Folder:
        dl->AddRectFilled(P(2.5f, 4.5f), P(11, 9), color, 1.8f * u);
        dl->AddRectFilled(P(2.5f, 7), P(21.5f, 19.5f), color, 2.4f * u);
        break;
    case files::Icon::Grid:
        dl->AddRectFilled(P(2, 2), P(11, 11), color, 2.5f * u);
        dl->AddRectFilled(P(13, 2), P(22, 11), color, 2.5f * u);
        dl->AddRectFilled(P(2, 13), P(11, 22), color, 2.5f * u);
        dl->AddRectFilled(P(13, 13), P(22, 22), color, 2.5f * u);
        break;
    case files::Icon::Music:
    case files::Icon::Audio:
        dl->AddLine(P(9, 17), P(9, 5), color, 2.4f * u);
        dl->AddLine(P(9, 5.6f), P(20, 3.6f), color, 2.4f * u);
        dl->AddLine(P(20, 3), P(20, 15), color, 2.4f * u);
        dl->AddCircleFilled(P(6.5f, 17), 3.1f * u, color, 16);
        dl->AddCircleFilled(P(17.5f, 15), 3.1f * u, color, 16);
        break;
    case files::Icon::Drive:
        dl->AddRect(P(2.5f, 7), P(21.5f, 17), color, 2.5f * u, 0, 2.2f * u);
        dl->AddCircleFilled(P(17, 12), 1.6f * u, color, 12);
        break;
    case files::Icon::Video: // a rounded screen with a play triangle
    {
        dl->AddRectFilled(P(2, 5), P(22, 19), color, 4.5f * u);
        const unsigned lum = ((color >> IM_COL32_R_SHIFT) & 255) + ((color >> IM_COL32_G_SHIFT) & 255) + ((color >> IM_COL32_B_SHIFT) & 255);
        dl->AddTriangleFilled(P(10, 9), P(15.5f, 12), P(10, 15), lum > 300 ? IM_COL32(18, 6, 11, 255) : IM_COL32(216, 219, 240, 255)); // (dark on light, light on dark)
    }
        break;
    case files::Icon::Image: { // a photo: frame, sun and hills
        dl->AddRect(P(2.5f, 4.5f), P(21.5f, 19.5f), color, 2.5f * u, 0, 2.2f * u);
        dl->AddCircleFilled(P(8, 9.5f), 2.0f * u, color, 12);
        const ImVec2 hills[4] = { P(4, 18), P(10, 12), P(13.5f, 15), P(16.5f, 11.5f) };
        dl->AddPolyline(hills, 4, color, 0, 2.0f * u);
        dl->AddLine(P(16.5f, 11.5f), P(20.5f, 16.5f), color, 2.0f * u);
        break;
    }
    case files::Icon::File: {
        const ImVec2 pts[5] = { P(5, 2.5f), P(14, 2.5f), P(19, 7.5f), P(19, 21.5f), P(5, 21.5f) };
        dl->AddPolyline(pts, 5, color, ImDrawFlags_Closed, 2.2f * u);
        dl->AddLine(P(14, 2.5f), P(14, 7.5f), color, 2.0f * u);
        dl->AddLine(P(14, 7.5f), P(19, 7.5f), color, 2.0f * u);
        break;
    }
    }
}

static std::string FileDate(unsigned long long time)
{
    static const char* months[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    if (!time)
        return "";
    FILETIME utc{ static_cast<DWORD>(time), static_cast<DWORD>(time >> 32) }, local{};
    SYSTEMTIME t{}, now{};
    FileTimeToLocalFileTime(&utc, &local);
    FileTimeToSystemTime(&local, &t);
    GetLocalTime(&now);
    char out[32];
    if (t.wYear == now.wYear)
        snprintf(out, sizeof(out), "%s %d", months[(t.wMonth + 11) % 12], t.wDay);
    else
        snprintf(out, sizeof(out), "%s %d, %d", months[(t.wMonth + 11) % 12], t.wDay, t.wYear);
    return out;
}

// "Today, 3:42 PM", "Dec 7, 3:42 PM", "Dec 7, 2025".
static std::string FileDateTime(unsigned long long time)
{
    if (!time)
        return "";
    FILETIME utc{ static_cast<DWORD>(time), static_cast<DWORD>(time >> 32) }, local{};
    SYSTEMTIME t{}, now{};
    FileTimeToLocalFileTime(&utc, &local);
    FileTimeToSystemTime(&local, &t);
    GetLocalTime(&now);
    if (t.wYear != now.wYear)
        return FileDate(time);
    char clock[16];
    snprintf(clock, sizeof(clock), "%d:%02d %s", (t.wHour + 11) % 12 + 1, t.wMinute, t.wHour < 12 ? "AM" : "PM");
    if (t.wMonth == now.wMonth && t.wDay == now.wDay)
        return std::string("Today, ") + clock;
    return FileDate(time) + ", " + clock;
}

static std::string FileSize(unsigned long long size)
{
    char out[32];
    if (size < 1024ull * 1024ull)
        snprintf(out, sizeof(out), "%llu KB", (size + 1023) / 1024);
    else if (size < 1024ull * 1024ull * 1024ull)
        snprintf(out, sizeof(out), "%.1f MB", size / (1024.0 * 1024.0));
    else
        snprintf(out, sizeof(out), "%.1f GB", size / (1024.0 * 1024.0 * 1024.0));
    return out;
}

static float DrawFilesBody(Ui& ui, ImDrawList* dl, ImVec2 p, float width, float height, Ui::CardView& view, ImVec2 origin)
{
    if (!dl)
        return height;
    files::Browser& fb = ui.files;
    fb.targets.clear();
    if (!fb.IsOpen())
        return height;
    auto add = [&](ImVec2 a, ImVec2 b, files::Spot kind, int index) {
        fb.targets.push_back({ ImVec4(a.x - origin.x, a.y - origin.y, b.x - origin.x, b.y - origin.y), kind, index });
        if (kind == files::Spot::Row && index >= 0 && index < static_cast<int>(fb.Items().size()))
            fb.targets.back().path = fb.Items()[index].path; // (pressed by file, not by place in the list)
        return static_cast<int>(fb.targets.size()) - 1;
    };
    auto hot = [&](int t) { return t >= 0 && (view.mediaHover[0] == t || view.mediaHover[1] == t); };
    auto pressed = [&](int t) { return t >= 0 && view.mediaPress == t; };
    const float x0 = p.x, x1 = p.x + width, bottom = p.y + height;

    // ---- toolbar: back, forward, up, then the path (each part pressable) and refresh; for an
    // online source, back and its search box
    const float barY = p.y + 6, barH = 50, r = 25;
    const files::Source* source = fb.SourceShown() >= 0 ? &fb.Req().online[fb.SourceShown()] : nullptr;
    if (source) {
        const ImVec2 c(x0 + r, barY + r);
        const int t = add(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), files::Spot::Back, 0);
                SqButton(dl, ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), hot(t), pressed(t), false, 1.0f);
        const ImU32 ic = U32(hot(t) ? col::Good : col::Text);
        dl->AddLine(ImVec2(c.x + 9, c.y), ImVec2(c.x - 9, c.y), ic, 2.8f);
        dl->AddLine(ImVec2(c.x - 2, c.y - 7), ImVec2(c.x - 9, c.y), ic, 2.8f);
        dl->AddLine(ImVec2(c.x - 2, c.y + 7), ImVec2(c.x - 9, c.y), ic, 2.8f);
        const ImVec2 a(x0 + 2 * r + 12, barY), b(x1, barY + barH);
        const bool ready = !(source->setupButton && !source->setupButton().empty());
        // the Search pill at the right end, then the box (pressing it brings the keyboard)
        const float px = 19;
        const ImVec2 gs = g_fonts.bold->CalcTextSizeA(px, FLT_MAX, 0, "Search");
        const ImVec2 ga(b.x - 8 - gs.x - 36, barY + 7), gb(b.x - 8, barY + barH - 7);
        const int box = add(a, ImVec2(ga.x - 4, b.y), files::Spot::SearchBox, 0);
        dl->AddRectFilled(a, b, U32(kFilesWell), kSqRadius);
        if (fb.typing || hot(box))
            dl->AddRect(a, b, U32(fb.typing ? col::Accent2 : col::Pale), kSqRadius, 0, fb.typing ? 2.5f : 2.0f);
        const ImVec2 mc(a.x + 30, barY + barH * 0.5f); // magnifier
        dl->AddCircle(ImVec2(mc.x - 2, mc.y - 2), 7.5f, U32(col::Accent2), 20, 2.6f);
        dl->AddLine(ImVec2(mc.x + 3.5f, mc.y + 3.5f), ImVec2(mc.x + 9, mc.y + 9), U32(col::Accent2), 2.6f);
        const bool blink = std::fmod(ImGui::GetTime(), 1.0) < 0.6;
        keys::DrawField(dl, g_fonts.regular, 21, ImVec2(a.x + 52, barY), ImVec2(ga.x - 12 - (a.x + 52), barH), fb.query, fb.typing && blink,
            U32(col::Text), U32(col::Accent2), U32(col::Accent2, 0.35f), source->hint.c_str(), U32(col::Dim, 0.7f));
        if (ready && !fb.query.Text().empty()) {
            const int g = add(ga, gb, files::Spot::SearchGo, 0);
            dl->AddRectFilled(ga, gb, U32(col::Accent, pressed(g) ? 0.7f : 1.0f), (gb.y - ga.y) * 0.5f);
            if (hot(g))
                dl->AddRect(ImVec2(ga.x - 3, ga.y - 3), ImVec2(gb.x + 3, gb.y + 3), U32(col::Good), (gb.y - ga.y) * 0.5f + 3, 0, 2.5f);
            dl->AddText(g_fonts.bold, px, ImVec2(ga.x + 18, CapsY(g_fonts.bold, px, barY + barH * 0.5f)), U32(col::Ink), "Search");
        }
    } else {
        const bool can[3] = { fb.CanBack(), fb.CanForward(), fb.CanUp() };
        const files::Spot kinds[3] = { files::Spot::Back, files::Spot::Forward, files::Spot::Up };
        for (int i = 0; i < 3; ++i) {
            const ImVec2 c(x0 + r + i * (2 * r + 10), barY + r);
            const int t = can[i] ? add(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), kinds[i], 0) : -1;
            const float fade = can[i] ? 1.0f : 0.3f;
                        SqButton(dl, ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), hot(t), pressed(t), false, fade);
            const ImU32 ic = U32(hot(t) ? col::Good : col::Text, fade);
            const float s = 9;
            // an arrow pointing left (back), right (forward) or up
            const ImVec2 dir = i == 0 ? ImVec2(-1, 0) : i == 1 ? ImVec2(1, 0) : ImVec2(0, -1);
            const ImVec2 side(-dir.y, dir.x);
            const ImVec2 tip(c.x + dir.x * s, c.y + dir.y * s), tail(c.x - dir.x * s, c.y - dir.y * s);
            dl->AddLine(tail, tip, ic, 2.8f);
            dl->AddLine(ImVec2(tip.x - dir.x * 7 + side.x * 7, tip.y - dir.y * 7 + side.y * 7), tip, ic, 2.8f);
            dl->AddLine(ImVec2(tip.x - dir.x * 7 - side.x * 7, tip.y - dir.y * 7 - side.y * 7), tip, ic, 2.8f);
        }
        const float ax = x0 + 3 * (2 * r) + 2 * 10 + 12;
        const ImVec2 a(ax, barY), b(x1, barY + barH);
        dl->AddRectFilled(a, b, U32(kFilesWell), kSqRadius);
        // refresh, at the right end
        const ImVec2 rc(b.x - 30, barY + barH * 0.5f);
        const int rt = add(ImVec2(rc.x - 22, rc.y - 22), ImVec2(rc.x + 22, rc.y + 22), files::Spot::Refresh, 0);
        {
            const ImU32 ic = U32(hot(rt) ? col::Good : col::Dim);
            if (hot(rt) || pressed(rt))
                dl->AddCircleFilled(rc, 20, U32(col::Text, pressed(rt) ? 0.25f : 0.1f), 24);
            dl->PathArcTo(rc, 9, 0.3f, 5.6f, 20);
            dl->PathStroke(ic, ImDrawFlags_None, 2.4f);
            const ImVec2 e(rc.x + 9 * std::cos(5.6f), rc.y + 9 * std::sin(5.6f));
            dl->AddLine(e, ImVec2(e.x + 1, e.y - 6), ic, 2.4f);
            dl->AddLine(e, ImVec2(e.x - 6, e.y - 1), ic, 2.4f);
        }
        // the path: "This PC > Happy (C:) > Users > ..."; when it doesn't fit, the middle goes ("...")
        const std::vector<files::Browser::Crumb> crumbs = fb.Crumbs();
        const float px = 21, sepW = 24, padX = 10;
        std::vector<float> w(crumbs.size());
        for (size_t i = 0; i < crumbs.size(); ++i)
            w[i] = g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0, crumbs[i].label.c_str()).x + 2 * padX;
        const float room = (rc.x - 30) - (a.x + 12);
        size_t firstShown = 1; // crumbs[0] (This PC) always shows; then from firstShown on
        auto total = [&](size_t from) {
            float t = w[0] + (from > 1 ? sepW + 30 : 0);
            for (size_t i = from; i < crumbs.size(); ++i)
                t += sepW + w[i];
            return t;
        };
        while (firstShown + 1 < crumbs.size() && total(firstShown) > room)
            ++firstShown;
        float x = a.x + 12;
        const float cy = barY + barH * 0.5f;
        dl->PushClipRect(ImVec2(a.x, a.y), ImVec2(rc.x - 26, b.y), true);
        auto chevron = [&](float at) {
            dl->AddLine(ImVec2(at + sepW * 0.5f - 3, cy - 5), ImVec2(at + sepW * 0.5f + 2, cy), U32(col::Dim, 0.6f), 2.0f);
            dl->AddLine(ImVec2(at + sepW * 0.5f - 3, cy + 5), ImVec2(at + sepW * 0.5f + 2, cy), U32(col::Dim, 0.6f), 2.0f);
        };
        for (size_t i = 0; i < crumbs.size(); ++i) {
            if (i > 0 && i < firstShown)
                continue;
            if (i > 0) {
                chevron(x);
                x += sepW;
            }
            if (i == firstShown && firstShown > 1) { // "..." for the parts left out
                dl->AddText(g_fonts.semibold, px, ImVec2(x + 4, cy - px * 0.62f), U32(col::Dim), "\xE2\x80\xA6");
                x += 30;
                chevron(x - sepW);
            }
            const bool last = i + 1 == crumbs.size();
            const int t = add(ImVec2(x, cy - 18), ImVec2(x + w[i], cy + 18), files::Spot::Crumb, static_cast<int>(i));
            if (hot(t) || pressed(t))
                dl->AddRectFilled(ImVec2(x, cy - 18), ImVec2(x + w[i], cy + 18), U32(col::Text, pressed(t) ? 0.22f : 0.1f), 18);
            dl->AddText(g_fonts.semibold, px, ImVec2(x + padX, cy - px * 0.62f), U32(last ? col::Text : hot(t) ? col::Good : col::Dim),
                crumbs[i].label.c_str());
            x += w[i];
        }
        dl->PopClipRect();
    }

    // ---- the boxes: places (left), the folder (right), the selected file (bottom)
    const float footH = 78, boxTop = barY + barH + 14, boxBottom = bottom - footH - 12;
    const float sideW = 236, mainX = x0 + sideW + 14;
    auto well = [&](ImVec2 a, ImVec2 b) {
        dl->AddRectFilled(a, b, U32(kFilesWell), kSqRadius);
    };
    well(ImVec2(x0, boxTop), ImVec2(x0 + sideW, boxBottom));
    well(ImVec2(mainX, boxTop), ImVec2(x1, boxBottom));

    // places
    {
        const std::vector<files::Place> quick = fb.QuickPlaces(), drives = fb.Drives();
        const int current = fb.CurrentPlace();
        float y = boxTop + 12;
        const float rowH = 42, lx = x0 + 8, rx = x0 + sideW - 8;
        dl->PushClipRect(ImVec2(x0, boxTop), ImVec2(x0 + sideW, boxBottom - 6), true);
        auto heading = [&](const char* text) {
            dl->AddText(g_fonts.bold, 18, ImVec2(lx + 12, y - 2), U32(col::Accent), text);
            y += 25;
        };
        auto place = [&](const files::Place& pl, int index) {
            const ImVec2 a(lx, y), b(rx, y + rowH);
            const bool isSource = index < 0; // (online sources: -1 - their index)
            const bool sel = isSource ? fb.SourceShown() == -1 - index : index == current;
            const int t = y + rowH <= boxBottom - 6 ? add(a, b, isSource ? files::Spot::Source : files::Spot::Place, isSource ? -1 - index : index) : -1;
            if (sel)
                dl->AddRectFilled(a, b, U32(col::Accent2), kSqRadius);
            else if (hot(t) || pressed(t))
                dl->AddRectFilled(a, b, U32(col::Text, pressed(t) ? 0.2f : 0.08f), kSqRadius);
            const ImU32 tc = U32(sel ? col::Ink : col::Text);
            const ImU32 iconColor = sel ? U32(col::Ink) : pl.icon == files::Icon::Grid || pl.icon == files::Icon::Video ? U32(col::Accent) : pl.icon == files::Icon::Drive ? U32(col::Dim) : U32(col::Accent2);
            DrawFileIcon(dl, pl.icon, ImVec2(a.x + 24, y + rowH * 0.5f), 26, iconColor);
            const float labelX = a.x + 48;
            float labelRight = b.x - 12;
            if (!pl.badge.empty()) {
                const ImVec2 bs = g_fonts.bold->CalcTextSizeA(17, FLT_MAX, 0, pl.badge.c_str());
                dl->AddText(g_fonts.bold, 17, ImVec2(b.x - 14 - bs.x, y + (rowH - bs.y) * 0.5f), U32(sel ? col::Ink : col::Good), pl.badge.c_str());
                labelRight -= bs.x + 10;
            }
            dl->PushClipRect(ImVec2(labelX, y), ImVec2(labelRight, y + rowH), true);
            dl->AddText(sel ? g_fonts.semibold : g_fonts.regular, 21, ImVec2(labelX, y + (rowH - 21 * 1.25f) * 0.5f), tc, pl.label.c_str());
            dl->PopClipRect();
            y += rowH;
        };
        heading("Quick access");
        for (size_t i = 0; i < quick.size(); ++i)
            place(quick[i], static_cast<int>(i));
        const std::vector<files::Source>& online = fb.Req().online;
        if (!online.empty()) {
            y += 8;
            heading("Online");
            for (size_t i = 0; i < online.size(); ++i)
                place({ online[i].label, {}, online[i].icon, "" }, -1 - static_cast<int>(i));
        }
        y += 8;
        heading("This PC");
        for (size_t i = 0; i < drives.size(); ++i)
            place(drives[i], static_cast<int>(quick.size() + i));
        dl->PopClipRect();
    }

    // an online source: its results (thumbnail, title, channel, length), or what it needs first
    if (source) {
        const float lx = mainX + 10, rx = x1 - 10;
        const float colLen = 84, colChan = 210, gap = 14;
        const float lenX = rx - 12 - colLen, chanX = lenX - gap - colChan;
        const float headY = boxTop + 6, headH = 38, hp = 17;
        const float listTop = headY + headH + 2, listBottom = boxBottom - 8, listH = listBottom - listTop, rowH = 76;
        const std::string setupLabel = source->setupButton ? source->setupButton() : std::string();
        auto centered = [&](const std::string& text, float y, ImFont* font, float px, const ImVec4& color) { // wrapped, in the middle
            const float wrap = rx - lx - 80;
            const ImVec2 ts = font->CalcTextSizeA(px, FLT_MAX, wrap, text.c_str());
            dl->AddText(font, px, ImVec2((lx + rx - ts.x) * 0.5f, y), U32(color), text.c_str(), nullptr, wrap);
            return ts.y;
        };
        if (!setupLabel.empty()) {
            const std::string note = source->setupNote ? source->setupNote() : std::string();
            const float busy = source->setupBusy ? source->setupBusy() : -1.0f;
            float y = boxTop + 70;
            DrawFileIcon(dl, source->icon, ImVec2((lx + rx) * 0.5f, y + 20), 64, U32(col::Accent));
            y += 80;
            y += centered(note, y, g_fonts.regular, 21, col::Text) + 30;
            const float px = 23;
            const std::string shown = busy >= 0 ? "Downloading\xE2\x80\xA6 " + std::to_string(static_cast<int>(busy * 100)) + "%" : setupLabel;
            const ImVec2 ts = g_fonts.bold->CalcTextSizeA(px, FLT_MAX, 0, shown.c_str());
            const float bw = ts.x + 56, bh = 56, cx = (lx + rx) * 0.5f;
            const ImVec2 a(cx - bw * 0.5f, y), b(cx + bw * 0.5f, y + bh);
            const int t = busy < 0 ? add(a, b, files::Spot::Setup, 0) : -1;
            if (!pressed(t))
                dl->AddRectFilled(ImVec2(a.x + 4, a.y + 4), ImVec2(b.x + 4, b.y + 4), U32(col::Accent2, busy >= 0 ? 0.4f : 1.0f), kSqRadius);
            dl->AddRectFilled(a, b, U32(col::Accent, busy >= 0 ? 0.5f : 1.0f), kSqRadius);
            if (busy >= 0)
                dl->AddRectFilled(a, ImVec2(a.x + bw * busy, b.y), U32(col::Accent), kSqRadius);
            if (hot(t))
                dl->AddRect(ImVec2(a.x - 3, a.y - 3), ImVec2(b.x + 3, b.y + 3), U32(col::Good), kSqRadius + 3, 0, 3.0f);
            dl->AddText(g_fonts.bold, px, ImVec2(a.x + 28, CapsY(g_fonts.bold, px, y + bh * 0.5f)), U32(col::Ink), shown.c_str());
            fb.scrollMax = 0;
        } else {
            dl->AddText(g_fonts.semibold, hp, ImVec2(lx + 12, headY + (headH - hp * 1.25f) * 0.5f), U32(col::Text), "Video");
            dl->AddText(g_fonts.regular, hp, ImVec2(chanX, headY + (headH - hp * 1.25f) * 0.5f), U32(col::Dim), "Channel");
            dl->AddText(g_fonts.regular, hp, ImVec2(lenX, headY + (headH - hp * 1.25f) * 0.5f), U32(col::Dim), "Length");
            dl->AddLine(ImVec2(lx, headY + headH), ImVec2(rx, headY + headH), U32(kFilesRule), 2.0f);
            const std::vector<files::Result>& results = fb.Results();
            const bool busy = source->busy && source->busy();
            fb.scrollMax = std::max(0.0f, results.size() * rowH - listH);
            fb.scroll = std::clamp(fb.scroll, 0.0f, fb.scrollMax);
            if (results.empty()) {
                const std::string note = source->note ? source->note() : std::string();
                const char* text = busy ? "Searching\xE2\x80\xA6" : !note.empty() ? note.c_str() : "Point at the search box above and type what you're looking for.";
                dl->AddText(g_fonts.regular, 20, ImVec2(lx + 12, listTop + 18), U32(col::Dim), text);
                if (busy) {
                    const float a0 = static_cast<float>(ImGui::GetTime()) * 6.0f;
                    const ImVec2 c(lx + 12 + g_fonts.regular->CalcTextSizeA(20, FLT_MAX, 0, text).x + 22, listTop + 30);
                    dl->PathArcTo(c, 9, a0, a0 + 4.2f, 20);
                    dl->PathStroke(U32(col::Accent2), ImDrawFlags_None, 3.0f);
                }
            }
            dl->PushClipRect(ImVec2(lx, listTop), ImVec2(rx, listBottom), true);
            const int first = static_cast<int>(fb.scroll / rowH);
            for (int i = std::max(0, first); i < static_cast<int>(results.size()); ++i) {
                const float y = listTop + i * rowH - fb.scroll;
                if (y > listBottom)
                    break;
                const files::Result& res = results[i];
                const ImVec2 a(lx, y), b(rx, y + rowH);
                const int t = add(ImVec2(a.x, std::max(a.y, listTop)), ImVec2(b.x, std::min(b.y, listBottom)), files::Spot::Result, i);
                const bool sel = i == fb.SelectedResult();
                if (sel) {
                    SqBox(dl, ImVec2(a.x, a.y + 2), ImVec2(b.x - 4, b.y - 4), col::Good, false);
                } else {
                    if (hot(t) || pressed(t))
                        dl->AddRectFilled(ImVec2(a.x, a.y + 1), ImVec2(b.x, b.y - 1), U32(pressed(t) ? kFilesSel : kFilesHover), kSqRadius);
                    if (i + 1 != fb.SelectedResult())
                        dl->AddLine(ImVec2(a.x + 4, b.y), ImVec2(b.x - 4, b.y), U32(kFilesRule), 1.5f);
                }
                const float cy = y + rowH * 0.5f;
                // thumbnail with its length in the corner
                const float tw = 100, th = 56;
                const ImVec2 ta(a.x + 12, cy - th * 0.5f), tb(ta.x + tw, ta.y + th);
                if (const ImTextureID tex = ThumbTexture(res.thumb))
                    dl->AddImageRounded(tex, ta, tb, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, 10);
                else
                    dl->AddRectFilled(ta, tb, U32(kFilesHover), 10);
                char len[24] = "";
                if (res.seconds > 0) {
                    const int sec = static_cast<int>(res.seconds + 0.5f);
                    if (sec >= 3600)
                        snprintf(len, sizeof(len), "%d:%02d:%02d", sec / 3600, sec / 60 % 60, sec % 60);
                    else
                        snprintf(len, sizeof(len), "%d:%02d", sec / 60, sec % 60);
                    const ImVec2 ls = g_fonts.semibold->CalcTextSizeA(13, FLT_MAX, 0, len);
                    dl->AddRectFilled(ImVec2(tb.x - ls.x - 10, tb.y - ls.y - 5), ImVec2(tb.x - 3, tb.y - 3), IM_COL32(0, 0, 0, 200), 5);
                    dl->AddText(g_fonts.semibold, 13, ImVec2(tb.x - ls.x - 6, tb.y - ls.y - 4), U32(col::Text), len);
                }
                const float nx = tb.x + 16;
                const std::string status = source->status ? source->status(res) : std::string();
                dl->PushClipRect(ImVec2(nx, y), ImVec2(chanX - 16, y + rowH), true);
                dl->AddText(g_fonts.regular, 21, ImVec2(nx, status.empty() ? cy - 21 * 0.63f : cy - 27), U32(col::Text), res.title.c_str());
                if (!status.empty())
                    dl->AddText(g_fonts.regular, 16, ImVec2(nx, cy + 2), U32(col::Good), status.c_str());
                dl->PopClipRect();
                dl->PushClipRect(ImVec2(chanX, y), ImVec2(lenX - 8, y + rowH), true);
                dl->AddText(g_fonts.regular, 18, ImVec2(chanX, cy - 18 * 0.63f), U32(col::Dim), res.channel.c_str());
                dl->PopClipRect();
                dl->AddText(g_fonts.regular, 18, ImVec2(lenX, cy - 18 * 0.63f), U32(col::Dim), len);
            }
            dl->PopClipRect();
            if (fb.scrollMax > 0) {
                const float trackX = x1 - 7, full = listH + fb.scrollMax;
                const float thumb = std::max(30.0f, listH * listH / full);
                const float thumbY = listTop + (listH - thumb) * (fb.scroll / fb.scrollMax);
                dl->AddRectFilled(ImVec2(trackX - 3, thumbY), ImVec2(trackX + 3, thumbY + thumb), U32(col::Accent2, 0.55f), 3.0f);
            }
        }
    }
    // pictures: a grid of thumbnails, newest first (pressing one opens it)
    const bool gallery = !source && fb.Req().gallery;
    if (gallery) {
        const float lx = mainX + 12, rx = x1 - 18, top = boxTop + 12, listBottom = boxBottom - 8, listH = listBottom - top;
        const int cols = 4;
        const float gap = 14, tileW = (rx - lx - gap * (cols - 1)) / cols, picH = tileW * 9.0f / 16.0f, labelH = 34, tileH = picH + labelH;
        const float stepY = tileH + gap;
        const std::vector<files::Item>& items = fb.Items();
        const int rows = (static_cast<int>(items.size()) + cols - 1) / cols;
        fb.scrollMax = std::max(0.0f, rows * stepY - gap - listH);
        fb.scroll = std::clamp(fb.scroll, 0.0f, fb.scrollMax);
        fb.listRect = ImVec4(mainX - origin.x, top - origin.y, x1 - origin.x, listBottom - origin.y);
        fb.itemRects.resize(items.size());
        for (size_t i = 0; i < items.size(); ++i) { // (for the selection rectangle: unscrolled)
            const float ax = lx + (i % cols) * (tileW + gap) - origin.x, ay = top + (i / cols) * stepY - origin.y;
            fb.itemRects[i] = ImVec4(ax, ay, ax + tileW, ay + tileH);
        }
        if (items.empty())
            dl->AddText(g_fonts.regular, 20, ImVec2(lx + 4, top + 12), U32(col::Dim), fb.Dir().empty() ? "No drives found" : "No pictures in this folder yet.");
        dl->PushClipRect(ImVec2(mainX, top - 6), ImVec2(x1, listBottom), true);
        for (int i = std::max(0, static_cast<int>(fb.scroll / stepY) * cols); i < static_cast<int>(items.size()); ++i) {
            const float y = top + (i / cols) * stepY - fb.scroll;
            if (y > listBottom)
                break;
            const files::Item& it = items[i];
            const ImVec2 a(lx + (i % cols) * (tileW + gap), y), b(a.x + tileW, y + tileH), pb(b.x, y + picH);
            const int t = add(ImVec2(a.x, std::max(a.y, top)), ImVec2(b.x, std::min(b.y, listBottom)), files::Spot::Row, i);
            const bool sel = i == fb.Selected() || fb.Marked(i), h = hot(t) && !fb.Dragging(), pr = pressed(t);
            if (h || pr || sel)
                dl->AddRectFilled(ImVec2(a.x - 5, a.y - 5), ImVec2(b.x + 5, b.y + 2), U32(pr || sel ? kFilesSel : kFilesHover), kSqRadius + 4);
            if (it.folder) {
                dl->AddRectFilled(a, pb, U32(kFilesHover), 12);
                DrawFileIcon(dl, it.icon, ImVec2((a.x + b.x) * 0.5f, y + picH * 0.5f), 56, U32(it.icon == files::Icon::Drive ? col::Dim : col::Accent2));
            } else if (const ImTextureID tex = ThumbTexture("file:" + std::string(reinterpret_cast<const char*>(it.path.u8string().c_str())))) {
                dl->AddImageRounded(tex, a, pb, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, 12);
            } else {
                dl->AddRectFilled(a, pb, U32(kFilesHover), 12);
                DrawFileIcon(dl, files::Icon::Image, ImVec2((a.x + b.x) * 0.5f, y + picH * 0.5f), 40, U32(col::Dim));
            }
            if (sel)
                dl->AddRect(ImVec2(a.x - 3, a.y - 3), ImVec2(pb.x + 3, pb.y + 3), U32(col::Good), kSqRadius + 2, 0, 3.0f);
            else if (h)
                dl->AddRect(ImVec2(a.x - 3, a.y - 3), ImVec2(pb.x + 3, pb.y + 3), U32(kSqWhite), kSqRadius + 2, 0, 3.0f);
            const std::string label = it.folder ? it.name : FileDateTime(it.time);
            dl->PushClipRect(ImVec2(a.x, pb.y), ImVec2(b.x, b.y), true);
            dl->AddText(it.folder ? g_fonts.semibold : g_fonts.regular, 18, ImVec2(a.x + 4, pb.y + 7), U32(it.folder || sel ? col::Text : col::Dim), label.c_str());
            dl->PopClipRect();
        }
        dl->PopClipRect();
        if (fb.scrollMax > 0) {
            const float trackX = x1 - 7, full = listH + fb.scrollMax;
            const float thumb = std::max(30.0f, listH * listH / full);
            const float thumbY = top + (listH - thumb) * (fb.scroll / fb.scrollMax);
            dl->AddRectFilled(ImVec2(trackX - 3, thumbY), ImVec2(trackX + 3, thumbY + thumb), U32(col::Accent2, 0.55f), 3.0f);
        }
    }
    // the folder, in columns
    if (!source && !gallery) {
        const float lx = mainX + 10, rx = x1 - 10;
        const float colSize = 104, colType = 180, colDate = 140, gap = 14;
        const float sizeX = rx - 12 - colSize, typeX = sizeX - gap - colType, dateX = typeX - gap - colDate;
        const float headY = boxTop + 6, headH = 38;
        const float hp = 17;
        dl->AddText(g_fonts.semibold, hp, ImVec2(lx + 12, headY + (headH - hp * 1.25f) * 0.5f), U32(col::Text), "Name");
        dl->AddText(g_fonts.regular, hp, ImVec2(dateX, headY + (headH - hp * 1.25f) * 0.5f), U32(col::Dim), "Date modified");
        dl->AddText(g_fonts.regular, hp, ImVec2(typeX, headY + (headH - hp * 1.25f) * 0.5f), U32(col::Dim), "Type");
        dl->AddText(g_fonts.regular, hp, ImVec2(sizeX, headY + (headH - hp * 1.25f) * 0.5f), U32(col::Dim), "Size");
        dl->AddLine(ImVec2(lx, headY + headH), ImVec2(rx, headY + headH), U32(kFilesRule), 2.0f);
        const float listTop = headY + headH + 2, listBottom = boxBottom - 8, listH = listBottom - listTop, rowH = 54;
        const std::vector<files::Item>& items = fb.Items();
        fb.scrollMax = std::max(0.0f, items.size() * rowH - listH);
        fb.scroll = std::clamp(fb.scroll, 0.0f, fb.scrollMax);
        fb.listRect = ImVec4(lx - origin.x, listTop - origin.y, rx - origin.x, listBottom - origin.y);
        fb.itemRects.resize(items.size());
        for (size_t i = 0; i < items.size(); ++i) // (for the selection rectangle: unscrolled)
            fb.itemRects[i] = ImVec4(lx - origin.x, listTop + i * rowH - origin.y, rx - origin.x, listTop + (i + 1) * rowH - origin.y);
        if (items.empty()) {
            const char* empty = fb.Dir().empty() ? "No drives found" : fb.Req().types.empty() ? "This folder is empty." : "Nothing here you can pick: no folders and no files of the right kind.";
            dl->AddText(g_fonts.regular, 20, ImVec2(lx + 12, listTop + 18), U32(col::Dim), empty);
        }
        dl->PushClipRect(ImVec2(lx, listTop), ImVec2(rx, listBottom), true);
        const int first = static_cast<int>(fb.scroll / rowH);
        for (int i = std::max(0, first); i < static_cast<int>(items.size()); ++i) {
            const float y = listTop + i * rowH - fb.scroll;
            if (y > listBottom)
                break;
            const files::Item& it = items[i];
            const ImVec2 a(lx, y), b(rx, y + rowH);
            const int t = add(ImVec2(a.x, std::max(a.y, listTop)), ImVec2(b.x, std::min(b.y, listBottom)), files::Spot::Row, i);
            const bool sel = i == fb.Selected() || fb.Marked(i);
            if (sel) {
                SqBox(dl, ImVec2(a.x, a.y + 2), ImVec2(b.x - 4, b.y - 4), col::Good, false);
            } else {
                if (hot(t) || pressed(t))
                    dl->AddRectFilled(ImVec2(a.x, a.y + 1), ImVec2(b.x, b.y - 1), U32(pressed(t) ? kFilesSel : kFilesHover), kSqRadius);
                if (i + 1 != fb.Selected() && !fb.Marked(i + 1))
                    dl->AddLine(ImVec2(a.x + 4, b.y), ImVec2(b.x - 4, b.y), U32(kFilesRule), 1.5f);
            }
            const float cy = y + rowH * 0.5f;
            const ImU32 iconColor = it.folder ? U32(it.icon == files::Icon::Drive ? col::Dim : col::Accent2) : sel ? U32(col::Good) : U32(col::Pale);
            DrawFileIcon(dl, it.icon, ImVec2(a.x + 26, cy), 28, iconColor);
            const float nx = a.x + 54;
            // (like Explorer: no extension, the Type column says what it is)
            const std::string shownName = it.folder ? it.name : it.path.stem().u8string().empty() ? it.name : std::string(reinterpret_cast<const char*>(it.path.stem().u8string().c_str()));
            const std::string tag = !it.folder && fb.Req().tag ? fb.Req().tag(it.path) : std::string();
            dl->PushClipRect(ImVec2(nx, y), ImVec2(dateX - 16, y + rowH), true);
            dl->AddText(g_fonts.regular, 21, ImVec2(nx, cy - 21 * 0.63f), U32(col::Text), shownName.c_str());
            if (!tag.empty()) {
                const float tx = nx + g_fonts.regular->CalcTextSizeA(21, FLT_MAX, 0, shownName.c_str()).x + 14;
                const ImVec2 t0(tx, cy);
                const ImVec2 tick[3] = { ImVec2(t0.x, t0.y), ImVec2(t0.x + 5, t0.y + 5), ImVec2(t0.x + 13, t0.y - 6) };
                dl->AddPolyline(tick, 3, U32(col::Good), ImDrawFlags_None, 2.6f);
                dl->AddText(g_fonts.bold, 17, ImVec2(tx + 19, cy - 17 * 0.65f), U32(col::Good), tag.c_str());
            }
            dl->PopClipRect();
            const std::string date = FileDate(it.time), size = it.folder ? std::string() : FileSize(it.size);
            dl->AddText(g_fonts.regular, 18, ImVec2(dateX, cy - 18 * 0.63f), U32(col::Dim), date.c_str());
            dl->PushClipRect(ImVec2(typeX, y), ImVec2(sizeX - 8, y + rowH), true);
            dl->AddText(g_fonts.regular, 18, ImVec2(typeX, cy - 18 * 0.63f), U32(col::Dim), it.type.c_str());
            dl->PopClipRect();
            dl->AddText(g_fonts.regular, 18, ImVec2(sizeX, cy - 18 * 0.63f), U32(col::Dim), size.c_str());
        }
        dl->PopClipRect();
        if (fb.scrollMax > 0) { // a thin scroll bar down the right edge
            const float trackX = x1 - 7, full = listH + fb.scrollMax;
            const float thumb = std::max(30.0f, listH * listH / full);
            const float thumbY = listTop + (listH - thumb) * (fb.scroll / fb.scrollMax);
            dl->AddRectFilled(ImVec2(trackX - 3, thumbY), ImVec2(trackX + 3, thumbY + thumb), U32(col::Accent2, 0.55f), 3.0f);
        }
    }

    // the selection rectangle being dragged
    if (fb.Dragging()) {
        const ImVec4 dr = fb.DragRect();
        if (dr.z > dr.x && dr.w > dr.y) {
            const ImVec2 a(origin.x + dr.x, origin.y + dr.y), b(origin.x + dr.z, origin.y + dr.w);
            dl->AddRectFilled(a, b, U32(col::Accent2, 0.18f), 6);
            dl->AddRect(a, b, U32(col::Accent2), 6, 0, 2.5f);
        }
    }

    // ---- the selected file (or result): play / stop, its name, and the main button
    {
        const float fy = boxBottom + 12, cy = fy + footH * 0.5f;
        const files::Item* sel = source ? nullptr : fb.SelectedItem();
        const files::Result* res = source ? fb.SelectedResultItem() : nullptr;
        const files::Request& req = fb.Req();
        const bool any = sel || res;
        const bool canPreview = sel ? static_cast<bool>(req.preview) : res ? static_cast<bool>(source->preview) : false;
        const float state = sel && req.previewState ? req.previewState(sel->path) : res && source->previewState ? source->previewState(*res) : -1.0f;
        float textX = x0;
        if (any && canPreview) {
            const float pr = 28;
            const ImVec2 c(x0 + pr, cy);
            const int t = add(ImVec2(c.x - pr, c.y - pr), ImVec2(c.x + pr, c.y + pr), files::Spot::Preview, 0);
            SqButton(dl, ImVec2(c.x - pr, c.y - pr), ImVec2(c.x + pr, c.y + pr), hot(t), pressed(t), state >= 0 || state == -2, 1.0f);
            if (state == -2) { // getting it ready: a turning arc
                const float a0 = static_cast<float>(ImGui::GetTime()) * 6.0f;
                dl->PathArcTo(c, pr + 5, a0, a0 + 1.6f, 16);
                dl->PathStroke(U32(col::Good), ImDrawFlags_None, 3.0f);
            }
            if (state >= 0 || state == -2) {
                dl->AddRectFilled(ImVec2(c.x - 8, c.y - 8), ImVec2(c.x + 8, c.y + 8), U32(col::Ink), 3); // (on the lime button)
                if (state >= 0) {
                    dl->PathArcTo(c, pr + 5, -1.5708f, -1.5708f + 6.2832f * state, 40);
                    dl->PathStroke(U32(col::Good), ImDrawFlags_None, 3.0f);
                }
            } else {
                dl->AddTriangleFilled(ImVec2(c.x - 6, c.y - 10), ImVec2(c.x + 11, c.y), ImVec2(c.x - 6, c.y + 10), U32(col::Text));
            }
            textX = c.x + pr + 18;
        }
        // the main button, at the right
        float textRight = x1;
        const std::filesystem::path pick = fb.PickPath();
        const std::string label = !pick.empty() && req.action ? req.action(pick) : res && source->action ? source->action(*res) : std::string();
        if (!label.empty()) {
            const bool armed = sel && fb.Armed(sel->path), danger = sel && req.confirm && req.confirm(sel->path);
            const bool busyLabel = label.size() > 3 && label.compare(label.size() - 3, 3, "\xE2\x80\xA6") == 0; // "Saving..." can't be pressed
            const std::string shown = armed ? "Press again: " + label : label;
            const float px = 23;
            const ImVec2 ts = g_fonts.bold->CalcTextSizeA(px, FLT_MAX, 0, shown.c_str());
            const float bw = ts.x + 52, bh = 54;
            const ImVec2 a(x1 - 6 - bw, cy - bh * 0.5f), b(x1 - 6, cy + bh * 0.5f);
            const int t = busyLabel ? -1 : add(a, b, files::Spot::Action, 0);
            const bool h = hot(t), pr = pressed(t);
            const ImVec2 off = pr ? ImVec2(2, 2) : ImVec2(0, 0);
            if (danger && !armed) {
                dl->AddRect(ImVec2(a.x + off.x, a.y + off.y), ImVec2(b.x + off.x, b.y + off.y), U32(col::Warn), kSqRadius, 0, h ? 3.5f : 2.5f);
                dl->AddText(g_fonts.bold, px, ImVec2(a.x + 26 + off.x, CapsY(g_fonts.bold, px, cy) + off.y), U32(col::Warn), shown.c_str());
            } else {
                const ImVec4 fill = armed ? col::Warn : col::Accent;
                const float fade = busyLabel ? 0.55f : 1.0f;
                if (!pr)
                    dl->AddRectFilled(ImVec2(a.x + 4, a.y + 4), ImVec2(b.x + 4, b.y + 4), U32(col::Accent2, fade), kSqRadius);
                dl->AddRectFilled(ImVec2(a.x + off.x, a.y + off.y), ImVec2(b.x + off.x, b.y + off.y), U32(fill, fade), kSqRadius);
                if (h)
                    dl->AddRect(ImVec2(a.x - 3, a.y - 3), ImVec2(b.x + 3, b.y + 3), U32(col::Good), kSqRadius + 3, 0, 3.0f);
                dl->AddText(g_fonts.bold, px, ImVec2(a.x + 26 + off.x, CapsY(g_fonts.bold, px, cy) + off.y), U32(col::Ink), shown.c_str());
            }
            textRight = a.x - 20;
        }
        // the name and details, or a hint / note
        const std::string message = fb.Message();
        dl->PushClipRect(ImVec2(textX, fy), ImVec2(textRight, fy + footH), true);
        if (any) {
            std::string name, line;
            if (sel) {
                name = sel->name;
                line = FileSize(sel->size) + "  \xC2\xB7  " + sel->type;
            } else {
                name = res->title;
                if (res->seconds > 0) {
                    const int sec = static_cast<int>(res->seconds + 0.5f);
                    char len[24];
                    snprintf(len, sizeof(len), sec >= 3600 ? "%d:%02d:%02d" : "%d:%02d", sec >= 3600 ? sec / 3600 : sec / 60, sec >= 3600 ? sec / 60 % 60 : sec % 60, sec % 60);
                    line = std::string(len) + "  \xC2\xB7  ";
                }
                line += res->channel;
            }
            if (state >= 0)
                line += "  \xC2\xB7  playing for you";
            else if (state == -2)
                line += "  \xC2\xB7  getting it ready\xE2\x80\xA6";
            dl->AddText(g_fonts.bold, 23, ImVec2(textX, cy - 29), U32(col::Text), name.c_str());
            dl->AddText(g_fonts.regular, 18, ImVec2(textX, cy + 3), U32(message.empty() ? col::Dim : col::Good), message.empty() ? line.c_str() : message.c_str());
        } else if (source) {
            char count[64] = "";
            if (!fb.Results().empty())
                snprintf(count, sizeof(count), "%d result%s", static_cast<int>(fb.Results().size()), fb.Results().size() == 1 ? "" : "s");
            dl->AddText(g_fonts.semibold, 21, ImVec2(textX, cy - 27), U32(col::Text), count[0] ? count : source->label.c_str());
            dl->AddText(g_fonts.regular, 18, ImVec2(textX, cy + 3), U32(message.empty() ? col::Dim : col::Good),
                !message.empty() ? message.c_str() : source->setupButton && !source->setupButton().empty() ? "Needs a one-time download first"
                    : fb.Results().empty() ? "Point at the search box to type" : "Point at a result and pull the trigger to choose it");
        } else {
            int folders = 0, filesN = 0;
            for (const files::Item& it : fb.Items())
                (it.folder ? folders : filesN) += 1;
            char count[96];
            const int marked = fb.MarkedCount();
            if (marked > 1)
                snprintf(count, sizeof(count), "%d %s selected", marked, gallery ? "pictures" : "files");
            else if (gallery)
                snprintf(count, sizeof(count), "%d picture%s", filesN, filesN == 1 ? "" : "s");
            else
                snprintf(count, sizeof(count), "%d folder%s  \xC2\xB7  %d file%s", folders, folders == 1 ? "" : "s", filesN, filesN == 1 ? "" : "s");
            dl->AddText(g_fonts.semibold, 21, ImVec2(textX, cy - 27), U32(marked > 1 ? col::Good : col::Text), count);
            dl->AddText(g_fonts.regular, 18, ImVec2(textX, cy + 3), U32(message.empty() ? col::Dim : col::Good),
                !message.empty() ? message.c_str()
                : marked > 1 ? "Click the right thumbstick to copy or delete them"
                : gallery ? "Pull the trigger on a picture to open it, or drag to select several"
                : req.folders ? "Open the folder you want, then press the button"
                          : "Pull the trigger on a file to choose it, or drag to select several");
        }
        dl->PopClipRect();
    }

    // ---- the menu (right thumbstick click): on top of everything, where it was opened; it grows from that corner
    static bool menuWas = false;
    static double menuAt = 0;
    if (fb.MenuOpen() && !menuWas)
        menuAt = media::SteadyNow();
    menuWas = fb.MenuOpen();
    if (fb.MenuOpen()) {
        const int menuFirst = dl->VtxBuffer.Size;
        const std::vector<files::MenuItem> items = fb.MenuItems();
        const float px = 21, itemH = 50, pad = 8, w = 290;
        const float h = pad * 2 + itemH * items.size();
        ImVec2 a(origin.x + fb.MenuAt().x + 6, origin.y + fb.MenuAt().y + 6);
        a.x = std::clamp(a.x, x0, x1 - w); // (kept on the card)
        a.y = std::clamp(a.y, p.y, bottom - h);
        const ImVec2 b(a.x + w, a.y + h);
        dl->AddRectFilled(ImVec2(a.x + 5, a.y + 5), ImVec2(b.x + 5, b.y + 5), U32(col::Accent2, 0.8f), kSqRadius); // the sticker shadow
        dl->AddRectFilled(a, b, U32(kFilesWell), kSqRadius);
        dl->AddRect(a, b, U32(col::Pale), kSqRadius, 0, 2.0f);
        for (size_t i = 0; i < items.size(); ++i) {
            const ImVec2 ia(a.x + pad, a.y + pad + i * itemH), ib(b.x - pad, ia.y + itemH);
            const int t = add(ia, ib, files::Spot::Menu, static_cast<int>(i));
            const bool hv = hot(t), pr = pressed(t);
            const bool armed = items[i].danger && items[i].label.rfind("Press again", 0) == 0;
            if (armed)
                dl->AddRectFilled(ia, ib, U32(col::Warn), 11);
            else if (hv || pr)
                dl->AddRectFilled(ia, ib, U32(pr ? kFilesSel : kFilesHover), 11);
            if (hv)
                dl->AddRect(ia, ib, U32(armed ? col::Text : col::Good), 11, 0, 2.5f);
            const ImU32 tc = U32(armed ? col::Ink : items[i].danger ? col::Warn : col::Text);
            dl->AddText(armed ? g_fonts.bold : g_fonts.semibold, px, ImVec2(ia.x + 18, ia.y + (itemH - px * 1.25f) * 0.5f), tc, items[i].label.c_str());
        }
        if (const float e = EaseOut(menuAt, 0.12f); e < 1) {
            const float s = 0.9f + 0.1f * e;
            for (int i = menuFirst; i < dl->VtxBuffer.Size; ++i) {
                ImDrawVert& v = dl->VtxBuffer[i];
                v.pos = ImVec2(a.x + (v.pos.x - a.x) * s, a.y + (v.pos.y - a.y) * s);
            }
            ShiftFade(dl, menuFirst, 0, e);
            g_cardAppearing[kCardFiles] = true;
        }
    }
    return height;
}

// The keyboard card's body: the shortcut row (select all, cut, copy, paste, undo, redo, and its
// close button), then the keys (keys::Layout, the 65% ANSI layout). Records its targets in
// ui.keyboard.targets (card pixels). Latched Shift / Ctrl / Alt / Win and Caps Lock show lit.
// Where to draw a one-line label so its capital letters sit in the middle of a box (the line's
// own height includes room under the baseline, which leaves text looking off center).
static float PillTextY(float px, float boxY, float boxH, float lineH)
{
    if (ImFontBaked* baked = g_fonts.semibold->GetFontBaked(px))
        if (const ImFontGlyph* cap = baked->FindGlyph('H'))
            return boxY + boxH * 0.5f - (cap->Y0 + cap->Y1) * 0.5f;
    return boxY + (boxH - lineH) * 0.5f;
}

static float DrawKeysBody(Ui& ui, ImDrawList* dl, ImVec2 p, float width, float height, Ui::CardView& view, ImVec2 origin)
{
    if (!dl)
        return height;
    keys::Keyboard& kb = ui.keyboard;
    kb.targets.clear();
    auto add = [&](ImVec2 a, ImVec2 b, int row, int col) {
        kb.targets.push_back({ ImVec4(a.x - origin.x, a.y - origin.y, b.x - origin.x, b.y - origin.y), row, col });
        return static_cast<int>(kb.targets.size()) - 1;
    };
    auto hot = [&](int t) { return t >= 0 && (view.mediaHover[0] == t || view.mediaHover[1] == t); };
    auto pressed = [&](int t) { return t >= 0 && view.mediaPress == t; };

    // ---- shortcuts, then the close button at the right
    const float rowY = p.y, pillH = 50;
    float x = p.x;
    for (int i = 0; i < keys::kShortcuts - 1; ++i) {
        const char* label = keys::ShortcutLabel(static_cast<keys::Shortcut>(i));
        const float px = 21;
        const ImVec2 ts = g_fonts.bold->CalcTextSizeA(px, FLT_MAX, 0, label);
        const ImVec2 a(x, rowY), b(x + ts.x + 40, rowY + pillH);
        const int t = add(a, b, -1, i);
        SqButton(dl, a, b, hot(t), pressed(t), false, 1.0f, kSqRadius); // (keys1.png: square text buttons)
        dl->AddText(g_fonts.bold, px, ImVec2(a.x + 20, PillTextY(px, rowY, pillH, ts.y)), U32(col::Text), label); // (centered on the text's own height, like the keys)
        x = b.x + 10;
    }
    {
        const float r = pillH * 0.5f;
        const ImVec2 c(p.x + width - r, rowY + r);
        const int t = add(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), -1, static_cast<int>(keys::Shortcut::Close));
        SqButton(dl, ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), hot(t), pressed(t), false, 1.0f, kSqRadius);
        const ImU32 ic = U32(col::Text);
        dl->AddLine(ImVec2(c.x - 7, c.y - 7), ImVec2(c.x + 7, c.y + 7), ic, 2.8f);
        dl->AddLine(ImVec2(c.x - 7, c.y + 7), ImVec2(c.x + 7, c.y - 7), ic, 2.8f);
    }

    // ---- the keys
    const auto& rows = keys::Layout();
    const float keyH = 66, gap = 8, top = rowY + pillH + 14;
    const bool upper = kb.shift != kb.caps;
    // keys1.png: letters dark with a thin edge, the other keys filled, held ones lime, Enter pink; the one pointed at white
    // with a periwinkle shadow.
    static const ImVec4 kKeyEdge(0.227f, 0.200f, 0.353f, 1.0f); // #3a335a
    for (int r = 0; r < static_cast<int>(rows.size()); ++r) {
        float units = 0;
        for (const keys::Key& k : rows[r])
            units += k.units;
        const float unit = (width - gap * (rows[r].size() - 1)) / units;
        float kx = p.x;
        const float ky = top + r * (keyH + gap);
        for (int c = 0; c < static_cast<int>(rows[r].size()); ++c) {
            const keys::Key& k = rows[r][c];
            const float kw = unit * k.units;
            const ImVec2 a(kx, ky), b(kx + kw, ky + keyH);
            kx += kw + gap;
            const int t = add(a, b, r, c);
            const bool isChar = k.kind == keys::Kind::Char;
            const bool lit = (k.kind == keys::Kind::Shift && kb.shift) || (k.kind == keys::Kind::Ctrl && kb.ctrl) || (k.kind == keys::Kind::Alt && kb.alt) ||
                (k.kind == keys::Kind::Win && kb.win) || (k.kind == keys::Kind::Caps && kb.caps);
            const bool enter = k.kind == keys::Kind::Enter;
            const bool down = pressed(t);
            const bool plain = isChar || k.kind == keys::Kind::Space, pointed = hot(t) && !lit && !enter;
            const ImVec4 fill = lit ? col::Good : enter ? col::Accent : pointed || down ? kSqWhite : plain ? kSqWell : kSqFill;
            if (pointed && !down)
                dl->AddRectFilled(ImVec2(a.x + 4, a.y + 4), ImVec2(b.x + 4, b.y + 4), U32(col::Accent2), kSqRadius);
            else if ((lit || enter) && hot(t))
                dl->AddRect(ImVec2(a.x - 3, a.y - 3), ImVec2(b.x + 3, b.y + 3), U32(kSqWhite), kSqRadius + 3, 0, 2.5f);
            dl->AddRectFilled(a, b, U32(fill, (enter || lit) && down ? 0.75f : 1.0f), kSqRadius);
            if (plain && !pointed && !down && !lit)
                dl->AddRect(a, b, U32(kKeyEdge), kSqRadius, 0, 2.0f);
            const ImU32 ink = U32(enter || lit || down || pointed ? col::Ink : col::Text);
            std::string label = k.label;
            if (isChar && upper && label.size() == 1 && label[0] >= 'a' && label[0] <= 'z')
                label[0] = static_cast<char>(label[0] - 'a' + 'A');
            const float px = isChar ? 27.0f : k.label[0] && static_cast<unsigned char>(k.label[0]) >= 0x80 ? 30.0f : enter ? 26.0f : 24.0f;
            ImFont* font = g_fonts.bold;
            const bool arrow = k.kind == keys::Kind::Up || k.kind == keys::Kind::Down || k.kind == keys::Kind::Left || k.kind == keys::Kind::Right;
            if (arrow) { // drawn, bold (the font's arrows are thin)
                const ImVec2 mid((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
                const ImVec2 dir = k.kind == keys::Kind::Up ? ImVec2(0, -1) : k.kind == keys::Kind::Down ? ImVec2(0, 1) : k.kind == keys::Kind::Left ? ImVec2(-1, 0) : ImVec2(1, 0);
                const ImVec2 side(-dir.y, dir.x);
                const float len = 12, head = 8;
                const ImVec2 tip(mid.x + dir.x * len, mid.y + dir.y * len), tail(mid.x - dir.x * len, mid.y - dir.y * len);
                dl->AddLine(tail, tip, ink, 3.2f);
                dl->AddLine(ImVec2(tip.x - dir.x * head + side.x * head, tip.y - dir.y * head + side.y * head), tip, ink, 3.2f);
                dl->AddLine(ImVec2(tip.x - dir.x * head - side.x * head, tip.y - dir.y * head - side.y * head), tip, ink, 3.2f);
            } else {
                const ImVec2 ts = font->CalcTextSizeA(px, FLT_MAX, 0, label.c_str());
                dl->AddText(font, px, ImVec2((a.x + b.x - ts.x) * 0.5f, (a.y + b.y - ts.y) * 0.5f + (k.shifted[0] ? 3.0f : 0.0f)), ink, label.c_str());
            }
            if (k.shifted[0]) // the Shift character, in the corner (bright while Shift is on)
                dl->AddText(g_fonts.semibold, 16, ImVec2(a.x + 10, a.y + 5), U32(down || pointed ? col::Ink : kb.shift ? col::Good : kSqLabel, down || pointed ? 0.7f : 1.0f), k.shifted);
        }
    }
    return height;
}

// A card showing an animated GIF: redrawn when its next frame is due (ThumbTexture picks the frame
// from the same clock), not every loop: most GIFs change 10-25 times a second.
static void RedrawForGif(int kind, const media::Picture* pp)
{
    if (!pp || pp->frames.empty() || pp->totalMs <= 0)
        return;
    int at = static_cast<int>(std::fmod(media::SteadyNow() * 1000.0, static_cast<double>(pp->totalMs))), fr = 0;
    while (fr + 1 < static_cast<int>(pp->delaysMs.size()) && at >= pp->delaysMs[fr])
        at -= pp->delaysMs[fr++];
    const int left = fr < static_cast<int>(pp->delaysMs.size()) ? pp->delaysMs[fr] - at : 0;
    const double due = media::SteadyNow() + std::clamp(left, 10, 200) / 1000.0;
    if (g_cardRedrawAt[kind] <= 0 || due < g_cardRedrawAt[kind])
        g_cardRedrawAt[kind] = due;
}

// The photo card: one picture from the Files card's grid, as big as fits, with previous / next
// at its sides and, under it, when it was taken, its size, Delete (to the Recycle Bin, after a
// second press) and Copy to clipboard. Records its targets in view.media (kPhoto*, card pixels).
static float DrawPhotoBody(Ui& ui, ImDrawList* dl, ImVec2 p, float width, float height, Ui::CardView& view, ImVec2 origin)
{
    std::fill(std::begin(view.media), std::end(view.media), ImVec4(0, 0, 0, 0));
    if (!dl)
        return height;
    const Ui::PhotoView& pv = ui.photoView;
    const std::filesystem::path* path = pv.Current();
    const int count = static_cast<int>(pv.list.size());
    auto add = [&](int t, ImVec2 a, ImVec2 b) { view.media[t] = ImVec4(a.x - origin.x, a.y - origin.y, b.x - origin.x, b.y - origin.y); };
    auto hot = [&](int t) { return view.mediaHover[0] == t || view.mediaHover[1] == t; };
    auto pressed = [&](int t) { return view.mediaPress == t; };
    const float x0 = p.x, x1 = p.x + width, footH = 78, picBottom = p.y + height - footH - 12;
    dl->AddRectFilled(ImVec2(x0, p.y), ImVec2(x1, picBottom), U32(kFilesWell), kSqRadius);

    // the picture (its thumbnail until the whole one is ready)
    const float r = 34, side = 2 * r + 20;
    const ImVec2 room0(x0 + side, p.y + 10), room1(x1 - side, picBottom - 10);
    // Whether it's there, when it was saved and its size: looked up once a second, not on every build (it was 3 file
    // system calls a build).
    struct FileFacts { std::filesystem::path path; double at = -1; bool exists = false, stampOk = false, sizeOk = false; unsigned long long stamp = 0, bytes = 0; };
    static FileFacts facts;
    if (path && (facts.path != *path || media::SteadyNow() - facts.at > 1.0)) {
        std::error_code fe;
        facts = { *path, media::SteadyNow() };
        facts.exists = std::filesystem::exists(*path, fe);
        if (facts.exists) {
            const auto stamp = std::filesystem::last_write_time(*path, fe);
            if ((facts.stampOk = !fe)) // (MSVC: the file clock counts like a FILETIME)
                facts.stamp = static_cast<unsigned long long>(stamp.time_since_epoch().count());
            facts.bytes = std::filesystem::file_size(*path, fe);
            facts.sizeOk = !fe;
        }
    }
    const bool exists = path && facts.exists;
    const media::Picture* big = nullptr;
    int srcW = 0, srcH = 0;
    if (exists) {
        const std::string utf8(reinterpret_cast<const char*>(path->u8string().c_str()));
        ImTextureID tex = ThumbTexture("big:" + utf8, &big);
        float aspect = big ? static_cast<float>(big->width) / big->height : 16.0f / 9.0f;
        if (big) {
            srcW = big->sourceWidth;
            srcH = big->sourceHeight;
            RedrawForGif(kCardPhoto, big);
        } else {
            tex = ThumbTexture("file:" + utf8);
        }
        const float rw = room1.x - room0.x, rh = room1.y - room0.y;
        // While its caption is typed: the white bar on top, as it'll be (caption.cpp draws the same layout).
        caption::Layout bar;
        auto impactW = [](const std::string& s, float size) { return g_fonts.impact->CalcTextSizeA(size, FLT_MAX, 0, s.c_str()).x; };
        const std::string& words = pv.words.Text();
        float unit = 0; // the bar's height, in picture widths
        if (pv.captioning) {
            bar = caption::LayOut(words, 1000, impactW);
            unit = bar.barH / 1000;
        }
        const float w = std::min(rw, rh / (1 / aspect + unit)), h = w / aspect, barH = w * unit;
        const ImVec2 a(room0.x + (rw - w) * 0.5f, room0.y + (rh - h - barH) * 0.5f + barH), b(a.x + w, a.y + h);
        if (pv.captioning) {
            dl->AddRectFilled(ImVec2(a.x, a.y - barH), ImVec2(b.x, a.y), IM_COL32_WHITE, 10, ImDrawFlags_RoundCornersTop);
            const float k = w / 1000, size = bar.px * k;
            if (words.empty()) {
                const char* hint = "Type your caption";
                dl->AddText(g_fonts.impact, size, ImVec2(a.x + (w - impactW(hint, size)) * 0.5f, a.y - barH + bar.Top(0) * k + size * 0.09f), IM_COL32(26, 26, 26, 90), hint);
            }
            int caretLine = 0;
            for (int i = 0; i < static_cast<int>(bar.lines.size()); ++i)
                if (bar.lines[i].from <= pv.words.Caret())
                    caretLine = i;
            for (int i = 0; i < static_cast<int>(bar.lines.size()); ++i) {
                const caption::Layout::Line& l = bar.lines[i];
                const std::string line = words.substr(l.from, l.to - l.from);
                const float lx = a.x + (w - impactW(line, size)) * 0.5f, ly = a.y - barH + bar.Top(i) * k;
                auto xAt = [&](int at) { return lx + impactW(words.substr(l.from, std::clamp(at, l.from, l.to) - l.from), size); };
                if (pv.words.HasSelection() && pv.words.SelStart() < l.to && pv.words.SelEnd() > l.from)
                    dl->AddRectFilled(ImVec2(xAt(pv.words.SelStart()), ly), ImVec2(xAt(pv.words.SelEnd()), ly + bar.lineH * k), IM_COL32(150, 160, 255, 150), 4);
                dl->AddText(g_fonts.impact, size, ImVec2(lx, ly + size * 0.09f), IM_COL32(26, 26, 26, 255), line.c_str());
                if (i == caretLine && pv.caretOn && !words.empty())
                    dl->AddRectFilled(ImVec2(xAt(pv.words.Caret()) + 1, ly + 2), ImVec2(xAt(pv.words.Caret()) + 4, ly + bar.lineH * k - 2), U32(col::Accent));
            }
        }
        // Another picture: it slides in 40 px from the side you went to and fades up; the full picture fades in over the
        // preview, instead of popping (2026-12-20).
        static std::filesystem::path shownPath;
        static int shownIndex = 0;
        static double switchAt = 0, bigAt = 0;
        static float dir = 1;
        static bool hadBig = false;
        if (*path != shownPath) {
            if (!shownPath.empty()) {
                switchAt = media::SteadyNow();
                dir = pv.index >= shownIndex ? 1.0f : -1.0f;
            }
            shownPath = *path;
            shownIndex = pv.index;
            hadBig = big != nullptr;
            bigAt = 0;
        }
        if (big && !hadBig) {
            hadBig = true;
            bigAt = media::SteadyNow();
        }
        const bool still = pv.cropping || pv.captioning; // (being edited: it holds still)
        const float switchE = still ? 1.0f : EaseOut(switchAt, 0.18), bigE = EaseOut(bigAt, 0.15);
        g_cardAppearing[kCardPhoto] |= switchE < 1 || bigE < 1;
        const ImVec2 slide(dir * 40 * (1 - switchE), 0);
        const int shade = static_cast<int>((big ? 150 + 105 * bigE : 150) * switchE);
        if (tex)
            dl->AddImageRounded(tex, ImVec2(a.x + slide.x, a.y), ImVec2(b.x + slide.x, b.y), ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, shade), pv.cropping ? 0.0f : 10.0f, pv.captioning ? ImDrawFlags_RoundCornersBottom : 0);
        else
            DrawFileIcon(dl, files::Icon::Image, ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), 60, U32(col::Dim));
        ui.photoView.picture = ImVec4(a.x - origin.x, a.y - origin.y, b.x - origin.x, b.y - origin.y);
        if (pv.cropping) { // what goes is dimmed; the frame's edges and corners are dragged (overlay.cpp, CropGrab)
            const caption::Part& c = pv.part;
            const ImVec2 k0(a.x + c.x0 * w, a.y + c.y0 * h), k1(a.x + c.x1 * w, a.y + c.y1 * h);
            const ImU32 dim = IM_COL32(8, 6, 16, 175);
            dl->AddRectFilled(a, ImVec2(b.x, k0.y), dim);
            dl->AddRectFilled(ImVec2(a.x, k1.y), b, dim);
            dl->AddRectFilled(ImVec2(a.x, k0.y), ImVec2(k0.x, k1.y), dim);
            dl->AddRectFilled(ImVec2(k1.x, k0.y), ImVec2(b.x, k1.y), dim);
            const int grab = pv.cropGrab[0] | pv.cropGrab[1];
            for (int i = 1; i < 3; ++i) { // thirds
                const ImU32 thin = IM_COL32(255, 255, 255, grab ? 110 : 60);
                dl->AddLine(ImVec2(k0.x + (k1.x - k0.x) * i / 3, k0.y), ImVec2(k0.x + (k1.x - k0.x) * i / 3, k1.y), thin, 1.5f);
                dl->AddLine(ImVec2(k0.x, k0.y + (k1.y - k0.y) * i / 3), ImVec2(k1.x, k0.y + (k1.y - k0.y) * i / 3), thin, 1.5f);
            }
            const ImU32 plain = IM_COL32_WHITE, lit = U32(col::Good);
            dl->AddRect(k0, k1, grab & 16 ? lit : plain, 0, 0, 3.0f);
            const float mx = (k0.x + k1.x) * 0.5f, my = (k0.y + k1.y) * 0.5f;
            const float len = std::min({ 34.0f, (k1.x - k0.x) * 0.3f, (k1.y - k0.y) * 0.3f }), t = 5;
            auto grip = [&](float x0b, float y0b, float x1b, float y1b, bool on) { dl->AddRectFilled(ImVec2(x0b - t, y0b - t), ImVec2(x1b + t, y1b + t), on ? lit : plain, 4); };
            for (int hand = 0; hand < 2; ++hand) // (the edge a laser is on, all along)
                for (int e = 1; e <= 8; e <<= 1)
                    if (pv.cropGrab[hand] & e)
                        dl->AddLine(ImVec2(e == 2 ? k1.x : k0.x, e == 8 ? k1.y : k0.y), ImVec2(e == 1 ? k0.x : k1.x, e == 4 ? k0.y : k1.y), lit, 5.0f);
            for (int i = 0; i < 4; ++i) { // corners
                const int want = (i & 1 ? 2 : 1) | (i & 2 ? 8 : 4);
                const bool on = pv.cropGrab[0] == want || pv.cropGrab[1] == want;
                const float cx = i & 1 ? k1.x : k0.x, cyy = i & 2 ? k1.y : k0.y, sx = i & 1 ? -len : len, sy = i & 2 ? -len : len;
                grip(std::min(cx, cx + sx), cyy, std::max(cx, cx + sx), cyy, on);
                grip(cx, std::min(cyy, cyy + sy), cx, std::max(cyy, cyy + sy), on);
            }
            const float half = len * 0.5f; // the edges' middles
            grip(mx - half, k0.y, mx + half, k0.y, grab & 4);
            grip(mx - half, k1.y, mx + half, k1.y, grab & 8);
            grip(k0.x, my - half, k0.x, my + half, grab & 1);
            grip(k1.x, my - half, k1.x, my + half, grab & 2);
            add(kPhotoCropArea, ImVec2(a.x - 34, a.y - 34), ImVec2(b.x + 34, b.y + 34));
            srcW = static_cast<int>(std::lround(c.x1 * srcW)) - static_cast<int>(std::lround(c.x0 * srcW)); // (its size as it'll be)
            srcH = static_cast<int>(std::lround(c.y1 * srcH)) - static_cast<int>(std::lround(c.y0 * srcH));
        }
    } else {
        const char* gone = path ? "This picture isn't there any more." : "No picture open.";
        const ImVec2 ts = g_fonts.regular->CalcTextSizeA(22, FLT_MAX, 0, gone);
        dl->AddText(g_fonts.regular, 22, ImVec2((x0 + x1 - ts.x) * 0.5f, (p.y + picBottom - ts.y) * 0.5f), U32(col::Dim), gone);
    }

    // previous / next: tall square buttons at the sides (cards2.png: taller, so they're easier to hit)
    const bool editing = pv.captioning || pv.cropping;
    for (int i = 0; i < 2; ++i) {
        const int t = i == 0 ? kPhotoPrev : kPhotoNext;
        const bool can = !editing && (i == 0 ? pv.index > 0 : pv.index + 1 < count);
        const ImVec2 c(i == 0 ? x0 + 10 + r : x1 - 10 - r, (p.y + picBottom) * 0.5f);
        const ImVec2 ba(c.x - r + 2, c.y - 64), bb(c.x + r - 2, c.y + 64);
        if (can)
            add(t, ImVec2(ba.x - 8, ba.y - 8), ImVec2(bb.x + 8, bb.y + 8));
        SqButton(dl, ba, bb, can && hot(t), can && pressed(t), false, can ? 1.0f : 0.3f);
        const ImU32 ic = U32(can && hot(t) ? col::Good : col::Text, can ? 1.0f : 0.3f);
        const float d = i == 0 ? -1.0f : 1.0f;
        dl->AddLine(ImVec2(c.x - 5 * d, c.y - 12), ImVec2(c.x + 7 * d, c.y), ic, 3.2f);
        dl->AddLine(ImVec2(c.x + 7 * d, c.y), ImVec2(c.x - 5 * d, c.y + 12), ic, 3.2f);
    }

    // the footer: Copy to clipboard (right), Delete (left of it), the picture's details
    const float fy = picBottom + 12, cy = fy + footH * 0.5f, bh = 54, px = 23;
    float right = x1 - 6;
    if (exists) {
        const char* main = pv.captioning ? "Add caption" : pv.cropping ? "Crop it" : "Copy to clipboard"; // (editing: that, and Cancel)
        const int mainT = pv.captioning ? kPhotoCaption : pv.cropping ? kPhotoCrop : kPhotoCopy;
        const ImVec2 cs = g_fonts.bold->CalcTextSizeA(px, FLT_MAX, 0, main);
        const ImVec2 a(right - cs.x - 52, cy - bh * 0.5f), b(right, cy + bh * 0.5f);
        add(mainT, a, b);
        const bool h = hot(mainT), pr = pressed(mainT);
        const ImVec2 off = pr ? ImVec2(2, 2) : ImVec2(0, 0);
        if (!pr)
            dl->AddRectFilled(ImVec2(a.x + 4, a.y + 4), ImVec2(b.x + 4, b.y + 4), U32(col::Accent2), kSqRadius);
        dl->AddRectFilled(ImVec2(a.x + off.x, a.y + off.y), ImVec2(b.x + off.x, b.y + off.y), U32(col::Accent), kSqRadius);
        if (h)
            dl->AddRect(ImVec2(a.x - 3, a.y - 3), ImVec2(b.x + 3, b.y + 3), U32(col::Good), kSqRadius + 3, 0, 3.0f);
        dl->AddText(g_fonts.bold, px, ImVec2(a.x + 26 + off.x, CapsY(g_fonts.bold, px, cy) + off.y), U32(col::Ink), main);
        right = a.x - 18;

        // an outlined button, left of the last one
        auto quiet = [&](int t, const char* label) {
            const ImVec2 ls = g_fonts.bold->CalcTextSizeA(px, FLT_MAX, 0, label);
            const ImVec2 qa(right - ls.x - 52, cy - bh * 0.5f), qb(right, cy + bh * 0.5f);
            add(t, qa, qb);
            SqButton(dl, qa, qb, hot(t), pressed(t), false, 1.0f, kSqRadius);
            dl->AddText(g_fonts.bold, px, ImVec2(qa.x + 26, CapsY(g_fonts.bold, px, cy)), U32(col::Text), label);
            right = qa.x - 18;
        };
        if (editing) {
            quiet(kPhotoCancel, "Cancel");
        } else {
            quiet(kPhotoCaption, "Caption");
            quiet(kPhotoCrop, "Crop");
        }
    }
    if (exists && !editing) {
        const bool armed = pv.deleteArmedUntil > media::SteadyNow();
        const char* del = armed ? "Press again to delete" : "Delete";
        const ImVec2 ds = g_fonts.bold->CalcTextSizeA(px, FLT_MAX, 0, del);
        const ImVec2 da(right - ds.x - 52 - 30, cy - bh * 0.5f), db(right, cy + bh * 0.5f);
        add(kPhotoDelete, da, db);
        const bool dh = hot(kPhotoDelete), dp = pressed(kPhotoDelete);
        const ImVec2 doff = dp ? ImVec2(2, 2) : ImVec2(0, 0);
        if (armed) {
            dl->AddRectFilled(ImVec2(da.x + doff.x, da.y + doff.y), ImVec2(db.x + doff.x, db.y + doff.y), U32(col::Warn), kSqRadius);
            if (dh)
                dl->AddRect(ImVec2(da.x - 3, da.y - 3), ImVec2(db.x + 3, db.y + 3), U32(kSqWhite), kSqRadius + 3, 0, 3.0f);
        } else {
            SqButton(dl, da, db, dh, dp, false, 1.0f, kSqRadius);
        }
        const ImU32 dc = U32(armed ? col::Ink : col::Warn);
        DrawTrashIcon(dl, ImVec2(da.x + 34 + doff.x, cy + doff.y), 24, dc);
        dl->AddText(g_fonts.bold, px, ImVec2(da.x + 56 + doff.x, CapsY(g_fonts.bold, px, cy) + doff.y), dc, del);
        right = da.x - 20;
    }
    if (path) {
        std::string when, line;
        if (exists) {
            if (facts.stampOk)
                when = FileDateTime(facts.stamp);
            if (srcW > 0) {
                char dims[48];
                snprintf(dims, sizeof(dims), "%d \xC3\x97 %d  \xC2\xB7  ", srcW, srcH);
                line = dims;
            }
            if (facts.sizeOk)
                line += FileSize(facts.bytes) + "  \xC2\xB7  ";
        }
        line += std::string(reinterpret_cast<const char*>(path->filename().u8string().c_str()));
        const bool showMessage = !pv.message.empty() && media::SteadyNow() - pv.messageAt < 3.0;
        dl->PushClipRect(ImVec2(x0, fy), ImVec2(right, fy + footH), true);
        dl->AddText(g_fonts.bold, 23, ImVec2(x0 + 6, cy - 29), U32(col::Text), when.empty() ? "Photo" : when.c_str());
        const float fade = showMessage ? MessageFade(kCardPhoto, pv.messageAt, 3.0) : 1.0f; // (the message fades in and out)
        dl->AddText(g_fonts.regular, 18, ImVec2(x0 + 6, cy + 3), U32(showMessage ? col::Good : kSqLabel, fade), showMessage ? pv.message.c_str() : line.c_str());
        dl->PopClipRect();
    }
    return height;
}

// ---------------------------------------------------------------- notifications in VR
// (alerts.h) The pop-up in front of you (kCardPopup) and the list card (kCardAlerts, the watch's bell).

static ImVec4 AlertTint(const alerts::Alert& a)
{
    if (a.tone == alerts::Tone::Problem)
        return col::Warn;
    return a.source == alerts::Source::Windows ? col::Accent2 : a.source == alerts::Source::Apps ? col::Good : col::Pale;
}

// The app's tile: its first letter on the source's color (round: the chip's).
static void DrawAlertTile(ImDrawList* dl, ImVec2 a, float s, const alerts::Alert& al, float alpha, bool round, float radius, ImDrawFlags corners)
{
    // (radius: a square's corners, default s * 0.24; corners: which are rounded, so a tile can fill a row's left end)
    const float rr = radius >= 0 ? radius : s * 0.24f;
    if (!al.icon.empty()) // the sender's avatar (Discord), once it's loaded
        if (const ImTextureID tex = ThumbTexture("icon:" + al.icon)) {
            dl->AddImageRounded(tex, a, ImVec2(a.x + s, a.y + s), ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, static_cast<int>(255 * alpha)),
                round ? s * 0.5f : rr, round ? ImDrawFlags_RoundCornersAll : corners);
            return;
        }
    const ImVec4 tint = AlertTint(al);
    if (round)
        dl->AddCircleFilled(ImVec2(a.x + s * 0.5f, a.y + s * 0.5f), s * 0.5f, U32(tint, alpha), 40);
    else
        dl->AddRectFilled(a, ImVec2(a.x + s, a.y + s), U32(tint, alpha), rr, corners);
    std::string letter = "?";
    if (!al.app.empty()) {
        size_t n = 1;
        while (n < al.app.size() && (static_cast<unsigned char>(al.app[n]) & 0xC0) == 0x80)
            ++n;
        letter = al.app.substr(0, n);
        if (n == 1)
            letter[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(letter[0])));
    }
    const float px = s * 0.5f;
    const ImVec2 ts = g_fonts.bold->CalcTextSizeA(px, FLT_MAX, 0, letter.c_str());
    dl->AddText(g_fonts.bold, px, ImVec2(a.x + (s - ts.x) * 0.5f, a.y + (s - ts.y) * 0.5f), U32(col::Ink, alpha), letter.c_str());
}

// The countdown: a faint full ring, and the time left as a periwinkle arc from the top, clockwise.
static void DrawCountdownRing(ImDrawList* dl, ImVec2 c, float r, float left, float alpha)
{
    // Square now (cards2.png): a faint rounded square, and the time left as a periwinkle edge around it, from the top
    // middle, clockwise.
    const ImVec2 a(c.x - r, c.y - r), b(c.x + r, c.y + r);
    const float radius = r * 0.36f;
    dl->AddRect(a, b, U32(col::Text, 0.16f * alpha), radius, 0, 4.0f);
    if (left <= 0.002f)
        return;
    dl->PathRect(a, b, radius); // (its points, clockwise from the top left corner's arc)
    std::vector<ImVec2> pts(dl->_Path.begin(), dl->_Path.end());
    dl->PathClear();
    if (pts.size() < 4)
        return;
    std::vector<float> run(pts.size() + 1, 0.0f); // the distance along the edge to each point (back to the first at the end)
    for (size_t i = 0; i < pts.size(); ++i) {
        const ImVec2 d(pts[(i + 1) % pts.size()].x - pts[i].x, pts[(i + 1) % pts.size()].y - pts[i].y);
        run[i + 1] = run[i] + std::sqrt(d.x * d.x + d.y * d.y);
    }
    const float total = run.back();
    auto at = [&](float s) { // the point s along the edge, starting at the top middle
        s = std::fmod(s + (c.x - (a.x + radius)) + radius * kPi * 0.5f, total);
        size_t i = 0;
        while (i + 1 < run.size() - 1 && run[i + 1] < s)
            ++i;
        const float t = (s - run[i]) / std::max(0.001f, run[i + 1] - run[i]);
        const ImVec2 p0 = pts[i], p1 = pts[(i + 1) % pts.size()];
        return ImVec2(p0.x + (p1.x - p0.x) * t, p0.y + (p1.y - p0.y) * t);
    };
    const float len = total * std::min(1.0f, left);
    const int steps = std::max(2, static_cast<int>(len / 3));
    for (int i = 0; i <= steps; ++i)
        dl->PathLineTo(at(len * i / steps));
    dl->PathStroke(U32(col::Accent2, alpha), 0, 4.0f);
}

// A pill button: inked outline (lime while pointed at), its label in the middle.
static void DrawPillButton(ImDrawList* dl, ImVec2 a, ImVec2 b, const std::string& text, bool hover, bool pressed, float alpha, float px = 25) // (square now: cards2.png)
{
    SqButton(dl, a, b, hover, pressed, false, alpha, kSqRadius);
    const ImVec2 ts = g_fonts.bold->CalcTextSizeA(px, FLT_MAX, 0, text.c_str());
    dl->AddText(g_fonts.bold, px, ImVec2((a.x + b.x - ts.x) * 0.5f, CapsY(g_fonts.bold, px, (a.y + b.y) * 0.5f)), U32(col::Text, alpha), text.c_str());
}

// An on / off switch like the panel's: lime with an ink knob when on.
static void DrawMiniSwitch(ImDrawList* dl, ImVec2 a, float on, bool hover) // (on: 0 off .. 1 on, sliding: Flip)
{
    const ImVec2 b(a.x + 66, a.y + 36);
    dl->AddRectFilled(a, b, U32(Mix(kSqFill, col::Good, on)), 18);
    if (hover)
        dl->AddRect(ImVec2(a.x - 3, a.y - 3), ImVec2(b.x + 3, b.y + 3), U32(on > 0.5f ? kSqWhite : col::Good), 21, 0, 2.5f);
    const ImVec2 knob(a.x + 18 + (b.x - a.x - 36) * on, a.y + 18);
    dl->AddCircleFilled(knob, 14, U32(Mix(kSqLabel, col::Ink, on)), 28);
}

// The pop-up: a chip low in your view (who it's from, the app, a countdown ring); pointed or
// looked at, it opens into the card (the message, Mute the app for an hour, Open the list,
// close with the ring around it). One overlay: the chip grows into the card inside it.
static void DrawPopupWindow(Ui& ui)
{
    constexpr int kind = kCardPopup;
    Ui::CardView& view = ui.cards[kind];
    view.list = nullptr;
    view.rect = view.buttons[0] = view.buttons[1] = ImVec4(0, 0, 0, 0);
    std::fill(std::begin(view.media), std::end(view.media), ImVec4(0, 0, 0, 0));
    const Ui::Popup& pop = ui.popup;
    const alerts::Alert* al = ui.alerts && pop.id ? ui.alerts->Find(pop.id) : nullptr;
    if (!ui.wrist.cards[kind].open || !al || pop.phase == Ui::Popup::None) {
        g_cardAppearing[kind] = false;
        return;
    }
    const ImVec2 origin(kCardX[kind], kCardY[kind]);
    const float W = static_cast<float>(CardW(kind)), H = static_cast<float>(CardH(kind));
    ImGui::SetNextWindowPos(origin);
    ImGui::SetNextWindowSize(ImVec2(W, H));
    ImGui::Begin("##card_popup", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNav);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    view.list = dl;
    const double age = media::SteadyNow() - pop.phaseAt;
    const bool hidden = ui.alerts->Get().hideText;
    const std::string title = al->title.empty() ? al->app : al->title;

    // The card's layout (measured first: the chip grows into it). Sizes: this card is ~0.62 mm a
    // pixel, 0.85 m away, so 24 px is about the smallest that reads comfortably.
    const float pad = 22, inner = 30, tile = 84, closeR = 28;
    const float cardL = origin.x + pad, cardR = origin.x + W - pad;
    // A link to a picture (a Discord image, a .png...): once it's open, the picture goes beside the text, left of
    // the close button, and the link leaves the text. It's only fetched then (2026-12-09, user).
    size_t linkAt = 0, linkLen = 0;
    const std::string link = hidden ? std::string() : alerts::ImageLink(al->body, &linkAt, &linkLen);
    const bool hasPic = !link.empty();
    // Under the text, as wide as the card allows (beside it, it was too small to see: 2026-12-10, user).
    const float textX = cardL + inner + tile + 26, textW = cardR - inner - (2 * closeR + 20) - textX;
    constexpr float picH = 480;
    const float picL = textX, picW = cardR - inner - picL;
    // (2026-12-10, user: the small ones were unreadable in VR; nothing under 28 px now)
    const float labelPx = 28, titlePx = 44, bodyPx = 32, btnPx = 29, lineH = bodyPx * 1.22f;
    std::string body = hidden ? "Message hidden" : al->body;
    if (hasPic) {
        body.erase(linkAt, linkLen);
        const size_t b0 = body.find_first_not_of(" \t\r\n"), b1 = body.find_last_not_of(" \t\r\n");
        body = b0 == std::string::npos ? std::string() : body.substr(b0, b1 - b0 + 1);
    }
    const float bodyFull = body.empty() ? 0.0f : g_fonts.regular->CalcTextSizeA(bodyPx, FLT_MAX, textW, body.c_str()).y;
    const float bodyH = std::min(bodyFull, 3 * lineH);
    const float btnH = 66;
    const float cardH = inner + std::max(labelPx + 10 + 52 + (bodyH > 0 ? 6 + bodyH : 0), tile) + (hasPic ? 18 + picH : 0.0f) + 24 + btnH + inner;
    const float midY = origin.y + H * 0.5f;
    const ImVec2 cardA(cardL, midY - cardH * 0.5f), cardB(cardR, midY + cardH * 0.5f);
    const float chipW = 600, chipH = 110;
    const ImVec2 chipA(origin.x + (W - chipW) * 0.5f, midY - chipH * 0.5f), chipB(chipA.x + chipW, chipA.y + chipH);

    // How far it has grown (0 chip .. 1 card), how visible it is, and how far it has dropped.
    auto easeOut = [](float t) { t = std::clamp(t, 0.0f, 1.0f); return 1 - (1 - t) * (1 - t) * (1 - t); };
    float grow = 0, alpha = 1, drop = 0, scale = 1;
    bool animating = false;
    if (pop.phase == Ui::Popup::Chip && pop.folded) { // folding back from the card
        const float t = static_cast<float>(age / 0.24);
        grow = 1 - easeOut(t);
        animating = t < 1;
    } else if (pop.phase == Ui::Popup::Chip) {
        const float t = static_cast<float>(age / 0.22);
        scale = 0.7f + 0.3f * easeOut(t);
        alpha = std::min(1.0f, t * 1.5f);
        animating = t < 1;
    } else if (pop.phase == Ui::Popup::Card) {
        const float t = static_cast<float>(age / 0.24);
        grow = easeOut(t);
        animating = t < 1;
    } else { // Leaving: sinks a little and fades
        const float t = std::min(1.0f, static_cast<float>(age / 0.3));
        grow = pop.opened ? 1.0f : 0.0f;
        alpha = 1 - t;
        drop = 36 * t * t;
        animating = true;
    }
    g_cardAppearing[kind] = animating; // (the overlay loop redraws every frame meanwhile)
    auto lerp = [](float a, float b, float t) { return a + (b - a) * t; };
    const float cx = (chipA.x + chipB.x) * 0.5f;
    ImVec2 a(lerp(chipA.x, cardA.x, grow), lerp(chipA.y, cardA.y, grow) + drop), b(lerp(chipB.x, cardB.x, grow), lerp(chipB.y, cardB.y, grow) + drop);
    if (scale < 1) {
        const float hw = (b.x - a.x) * 0.5f * scale, hh = (b.y - a.y) * 0.5f * scale, my = (a.y + b.y) * 0.5f;
        a = ImVec2(cx - hw, my - hh);
        b = ImVec2(cx + hw, my + hh);
    }
    const float radius = kCardRadius;
    dl->AddRectFilled(a, b, U32(kCardFill, alpha), radius);
    DrawTiled(dl, ui.texDots, a, b, 12.0f, U32(col::Pale, 0.09f * alpha), radius);
    InkRect(dl, a, b, radius, U32(col::Pale, alpha), 3.6f, 3);
    view.rect = ImVec4(a.x - origin.x, a.y - origin.y, b.x - origin.x, b.y - origin.y);

    if (grow < 0.5f) { // the chip: who it's from, the app, the ring
        const float f = alpha * (1 - grow * 2);
        if (scale >= 0.999f) {
            const float t = 74, my = (a.y + b.y) * 0.5f;
            const ImVec2 ta(a.x + 18, my - t * 0.5f);
            dl->AddRectFilled(ImVec2(ta.x + 4, ta.y + 4), ImVec2(ta.x + t + 4, ta.y + t + 4), U32(kSqWhite, f), kSqRadius);
            DrawAlertTile(dl, ta, t, *al, f, false, kSqRadius);
            const float tx = a.x + 18 + t + 20, tw = b.x - 84 - tx;
            const std::string name = Ellipsize(g_fonts.bold, 33, title, tw);
            dl->AddText(g_fonts.bold, 33, ImVec2(tx, my - 40), U32(col::Text, f), name.c_str());
            std::string sub = al->app;
            if (al->count > 1)
                sub += " \xC2\xB7 \xC3\x97" + std::to_string(al->count);
            sub += pop.eyes ? " \xC2\xB7 look to read" : " \xC2\xB7 point to read";
            sub = Ellipsize(g_fonts.regular, 28, sub, tw);
            dl->AddText(g_fonts.regular, 28, ImVec2(tx, my + 2), U32(col::Text, 0.75f * f), sub.c_str());
            DrawCountdownRing(dl, ImVec2(b.x - 48, my), 23, pop.ring, f);
        }
    } else { // the card
        const float f = alpha * (grow * 2 - 1);
        const float top = a.y + inner; // (still settling: follows the top edge)
        dl->PushClipRect(a, b, true); // (still growing: nothing past its edge)
        const ImVec2 ta(cardL + inner, top);
        dl->AddRectFilled(ImVec2(ta.x + 5, ta.y + 5), ImVec2(ta.x + tile + 5, ta.y + tile + 5), U32(kSqWhite, f), kSqRadius);
        DrawAlertTile(dl, ta, tile, *al, f, false, kSqRadius);
        // Discord  2 min · Windows     (the app in coral, then when and where from)
        const float ly = CapsY(g_fonts.bold, labelPx, top + labelPx * 0.55f);
        dl->AddText(g_fonts.bold, labelPx, ImVec2(textX, ly), IM_COL32(255, 122, 89, static_cast<int>(255 * f)), al->app.c_str());
        const float x = textX + g_fonts.bold->CalcTextSizeA(labelPx, FLT_MAX, 0, al->app.c_str()).x + 14;
        std::string meta = alerts::Ago(al->time, static_cast<int64_t>(std::time(nullptr)));
        meta += al->source == alerts::Source::Windows ? "  \xC2\xB7  Windows" : al->source == alerts::Source::Apps ? "" : "  \xC2\xB7  add-on";
        dl->AddText(g_fonts.semibold, 28, ImVec2(x, CapsY(g_fonts.semibold, 28, top + labelPx * 0.55f)), U32(kSqLabel, f), meta.c_str());
        // Sprinki  [x3]
        float y = top + labelPx + 10;
        const std::string count = al->count > 1 ? "\xC3\x97" + std::to_string(al->count) : std::string();
        const float countW = count.empty() ? 0.0f : g_fonts.bold->CalcTextSizeA(28, FLT_MAX, 0, count.c_str()).x + 24;
        const std::string head = Ellipsize(g_fonts.bold, titlePx, title, textW - (countW > 0 ? countW + 14 : 0));
        dl->AddText(g_fonts.bold, titlePx, ImVec2(textX, y - 4), U32(col::Text, f), head.c_str());
        if (!count.empty()) { // a coral badge: it came this many times
            const float bx = textX + g_fonts.bold->CalcTextSizeA(titlePx, FLT_MAX, 0, head.c_str()).x + 14, by = y + 6;
            dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + countW, by + 38), U32(col::Warn, f), 8);
            dl->AddText(g_fonts.bold, 28, ImVec2(bx + 12, by + 4), U32(col::Ink, f), count.c_str());
        }
        y += 52;
        if (bodyH > 0) {
            y += 6;
            dl->PushClipRect(ImVec2(textX - 2, y), ImVec2(textX + textW + 2, y + bodyH + 2), true);
            dl->AddText(g_fonts.regular, bodyPx, ImVec2(textX, y), U32(hidden ? col::Dim : col::Text, f), body.c_str(), nullptr, textW);
            dl->PopClipRect();
            y += bodyH;
        }
        if (hasPic) {
            y = std::max(y, top + tile) + 18;
            const ImVec2 b0(picL, y), b1(picL + std::min(picW, 640.0f), y + picH); // (the box while it loads)
            y += picH;
            const media::Picture* pp = nullptr;
            const std::string key = "web:" + link;
            const ImTextureID tex = ThumbTexture(key, &pp);
            if (tex && pp && pp->width > 0 && pp->height > 0) {
                const float s = std::min(picW / pp->width, picH / pp->height), w = pp->width * s, h = pp->height * s;
                const ImVec2 p0(b0.x, b0.y + (picH - h) * 0.5f); // (lined up with the text)
                dl->AddImageRounded(tex, p0, ImVec2(p0.x + w, p0.y + h), ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, static_cast<int>(255 * f)), 14);
                RedrawForGif(kind, pp);
            } else {
                dl->AddRectFilled(b0, b1, U32(col::Text, 0.05f * f), 14);
                const char* note = thumbs::Failed(key) ? "Picture didn't load" : "Loading picture...";
                const ImVec2 ns = g_fonts.regular->CalcTextSizeA(28, FLT_MAX, 0, note);
                dl->AddText(g_fonts.regular, 28, ImVec2((b0.x + b1.x - ns.x) * 0.5f, (b0.y + b1.y - ns.y) * 0.5f), U32(col::Dim, f), note);
            }
        }
        y += 24;
        // [Mute Discord for 1 hour] [Open the list]                    2 more waiting
        const bool live = pop.phase == Ui::Popup::Card && grow >= 0.999f;
        auto lit = [&](int t) { return view.mediaHover[0] == t || view.mediaHover[1] == t || view.eyeHover == t; };
        const std::string appShort = Ellipsize(g_fonts.semibold, btnPx, al->app, 220);
        const std::string muteText = "Mute " + appShort + " for 1 hour", listText = "Open the list";
        const float muteW = g_fonts.semibold->CalcTextSizeA(btnPx, FLT_MAX, 0, muteText.c_str()).x + 56;
        const float listW = g_fonts.semibold->CalcTextSizeA(btnPx, FLT_MAX, 0, listText.c_str()).x + 56;
        const ImVec2 m0(textX, y), m1(textX + muteW, y + btnH), l0(m1.x + 18, y), l1(m1.x + 18 + listW, y + btnH);
        DrawPillButton(dl, m0, m1, muteText, lit(kPopupMute), view.mediaPress == kPopupMute, f, btnPx);
        DrawPillButton(dl, l0, l1, listText, lit(kPopupList), view.mediaPress == kPopupList, f, btnPx);
        if (pop.more > 0) { // the ones waiting behind it, at the end of the button row
            const std::string more = std::to_string(pop.more) + " more waiting";
            const float mw = g_fonts.semibold->CalcTextSizeA(28, FLT_MAX, 0, more.c_str()).x;
            if (cardR - inner - mw > l1.x + 20)
                dl->AddText(g_fonts.semibold, 28, ImVec2(cardR - inner - mw, y + (btnH - 28 * 1.2f) * 0.5f), U32(col::Text, 0.8f * f), more.c_str());
        }
        // close, with the countdown ring around it
        const ImVec2 cc(cardR - inner - closeR, top + closeR - 4);
        const bool ch = lit(kPopupClose);
        SqButton(dl, ImVec2(cc.x - closeR + 4, cc.y - closeR + 4), ImVec2(cc.x + closeR - 4, cc.y + closeR - 4), ch, view.mediaPress == kPopupClose, false, f);
        if (!pop.eyes) // (eye mode: looking away folds it back into the chip, whose ring is the time left)
            DrawCountdownRing(dl, cc, closeR, pop.ring, f);
        dl->AddLine(ImVec2(cc.x - 8, cc.y - 8), ImVec2(cc.x + 8, cc.y + 8), U32(col::Text, f), 2.8f);
        dl->AddLine(ImVec2(cc.x - 8, cc.y + 8), ImVec2(cc.x + 8, cc.y - 8), U32(col::Text, f), 2.8f);
        if (live) {
            auto put = [&](int t, ImVec2 p0, ImVec2 p1) { view.media[t] = ImVec4(p0.x - origin.x, p0.y - origin.y, p1.x - origin.x, p1.y - origin.y); };
            put(kPopupMute, m0, m1);
            put(kPopupList, l0, l1);
            put(kPopupClose, ImVec2(cc.x - closeR, cc.y - closeR), ImVec2(cc.x + closeR, cc.y + closeR));
        }
        dl->PopClipRect();
    }
    // Eye mode: a faint ring where your eyes are (it never hides the text: no fill), only while on it.
    if (pop.eyes && view.eyeOn && pop.phase != Ui::Popup::Leaving) {
        const ImVec2 e(origin.x + view.eye.x, origin.y + view.eye.y);
        dl->AddCircle(e, 15, U32(col::Pale, 0.35f * alpha), 24, 2.0f);
        dl->AddCircleFilled(e, 3.5f, U32(col::Pale, 0.45f * alpha), 12);
    }
    ImGui::End();
}

// The list card's body (under its NOTIFICATIONS header): All / Windows / Apps tabs and Clear all,
// the newest notifications (as many as fit), a muted app with Unmute, and two switches.
// The voice card (kCardVoice): everyone in your Discord voice channel, a row each (avatar, a lime ring and lit row while
// they talk, their name, a coral badge when muted or deafened), then your own Mute and Deafen. Not in a call: why, and Connect when
// Discord said no.
static float DrawVoiceBody(Ui& ui, ImDrawList* dl, ImVec2 p, float width, float height, Ui::CardView& view, ImVec2 origin)
{
    if (!dl)
        return height;
    for (int t = 0; t < kVoiceTargets; ++t)
        view.media[t] = ImVec4(0, 0, 0, 0);
    auto put = [&](int t, ImVec2 a, ImVec2 b) { view.media[t] = ImVec4(a.x - origin.x, a.y - origin.y, b.x - origin.x, b.y - origin.y); };
    auto lit = [&](int t) { return view.mediaHover[0] == t || view.mediaHover[1] == t || (view.eyeOn && view.eyeHover == t); };
    // A square button (cards2.png), with a mic or headset before its word (icon: 0 none, 1 mic, 2 headset); filled when `on`.
    auto pill = [&](int t, ImVec2 a, ImVec2 b, const char* label, bool on, const ImVec4& tint, int icon = 0) {
        put(t, a, b);
        const bool hover = lit(t), pressed = view.mediaPress == t;
        if (on) {
            dl->AddRectFilled(a, b, U32(tint, pressed ? 0.75f : 1.0f), kSqRadius);
            if (hover)
                dl->AddRect(ImVec2(a.x - 3, a.y - 3), ImVec2(b.x + 3, b.y + 3), U32(kSqWhite), kSqRadius + 3, 0, 3.0f);
        } else {
            SqButton(dl, a, b, hover, pressed, false, 1.0f, kSqRadius);
        }
        const float px = 24, iconW = icon ? 34.0f : 0.0f;
        const ImVec2 ts = g_fonts.bold->CalcTextSizeA(px, FLT_MAX, 0, label);
        const float x = (a.x + b.x - ts.x - iconW) * 0.5f, cy = (a.y + b.y) * 0.5f;
        const ImU32 ink = U32(on ? col::Ink : col::Text);
        if (icon == 1)
            DrawMicIcon(dl, ImVec2(x + 11, cy), 22, ink, false, 0);
        else if (icon == 2)
            DrawHeadsetIcon(dl, ImVec2(x + 11, cy), 22, ink);
        dl->AddText(g_fonts.bold, px, ImVec2(x + iconW, CapsY(g_fonts.bold, px, cy)), ink, label);
    };
    const discord::Voice& v = ui.voice;
    if (v.kind != discord::Voice::InCall) {
        const char* why = v.kind == discord::Voice::NoApp ? "No Discord app set up yet" : v.text.empty() ? "Not connected" : v.text.c_str();
        const ImVec2 ts = g_fonts.semibold->CalcTextSizeA(30, FLT_MAX, 0, why);
        dl->AddText(g_fonts.semibold, 30, ImVec2(p.x + (width - ts.x) * 0.5f, p.y + height * 0.35f), U32(col::Dim), why);
        if (v.kind == discord::Voice::Denied || v.kind == discord::Voice::Failed) {
            const float bw = 260, bh = 64, x = p.x + (width - bw) * 0.5f, y = p.y + height * 0.35f + 70;
            pill(kVoiceConnect, ImVec2(x, y), ImVec2(x + bw, y + bh), "Connect", false, col::Good);
        }
        return height;
    }
    // Your own buttons along the bottom.
    const float bh = 60, by = p.y + height - bh, bw = (width - 14) * 0.5f;
    pill(kVoiceMute, ImVec2(p.x, by), ImVec2(p.x + bw, by + bh), v.selfMute || v.selfDeaf ? "Unmute" : "Mute", v.selfMute || v.selfDeaf, col::Warn, 1); // (deafened: it undeafens, as in Discord)
    pill(kVoiceDeaf, ImVec2(p.x + bw + 14, by), ImVec2(p.x + width, by + bh), v.selfDeaf ? "Undeafen" : "Deafen", v.selfDeaf, col::Warn, 2);
    // Everyone, one to a row (past what fits, "+N more"): a square of their color with their letter (or their picture),
    // then their name; whoever is talking lights up lime (cards2.png).
    // (This card is ~0.57 mm a pixel, ~0.7 m away: names at 26 px, a bit over the mockup's.)
    const float rowH = 76, rowGap = 10, s = rowH, namePx = 26;
    const int room = std::max(1, static_cast<int>((by - 20 - p.y + rowGap) / (rowH + rowGap)));
    const int n = static_cast<int>(v.members.size()), shown = n > room ? room - 1 : n;
    for (int i = 0; i < shown; ++i) {
        const discord::Member& m = v.members[i];
        const float ty = p.y + i * (rowH + rowGap);
        const ImVec2 r0(p.x, ty), r1(p.x + width, ty + rowH);
        bool moving = false; // (lights up and dims over 0.18 s instead of flashing at every pause between words)
        const float talk = Flip("voice." + m.id, m.speaking, 0.18, moving);
        g_cardAppearing[kCardVoice] |= moving;
        dl->AddRectFilled(r0, r1, U32(Mix(kSqWell, col::Good, talk)), kSqRadius);
        const ImVec2 sa(p.x, ty), sb(p.x + s, ty + rowH), c((sa.x + sb.x) * 0.5f, (sa.y + sb.y) * 0.5f);
        const ImTextureID tex = m.avatarUrl.empty() ? ImTextureID{} : ThumbTexture("web:" + m.avatarUrl);
        if (tex) {
            dl->AddImageRounded(tex, sa, sb, ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, 255), kSqRadius, ImDrawFlags_RoundCornersLeft);
        } else {
            dl->AddRectFilled(sa, sb, U32(FaceColor(i)), kSqRadius, ImDrawFlags_RoundCornersLeft);
            const std::string letter = m.name.empty() ? "?" : m.name.substr(0, 1);
            const ImVec2 ls = g_fonts.bold->CalcTextSizeA(30, FLT_MAX, 0, letter.c_str());
            dl->AddText(g_fonts.bold, 30, ImVec2(c.x - ls.x * 0.5f, CapsY(g_fonts.bold, 30, c.y)), U32(col::Ink), letter.c_str());
        }
        // Muted / deafened: a coral badge at the row's right end.
        float nameRight = r1.x - 16;
        const bool deaf = m.me ? v.Deafened() : m.deafened, muted = m.me ? v.Muted() : m.muted;
        if (muted || deaf) {
            const ImVec2 bc(r1.x - 16 - 22, c.y);
            dl->AddRectFilled(ImVec2(bc.x - 22, bc.y - 22), ImVec2(bc.x + 22, bc.y + 22), U32(col::Warn), 8);
            if (deaf)
                DrawHeadsetIcon(dl, bc, 24, U32(col::Ink), true, U32(col::Warn));
            else
                DrawMicIcon(dl, bc, 24, U32(col::Ink), true, U32(col::Warn));
            nameRight = bc.x - 34;
        }
        const float nx = sb.x + 18;
        const std::string name = Ellipsize(g_fonts.semibold, namePx, m.name + (m.me ? " (you)" : ""), nameRight - nx);
        dl->AddText(g_fonts.semibold, namePx, ImVec2(nx, CapsY(g_fonts.semibold, namePx, c.y)), U32(Mix(col::Text, col::Ink, talk)), name.c_str());
    }
    if (n > shown) {
        const float ty = p.y + shown * (rowH + rowGap);
        const std::string more = "+" + std::to_string(n - shown) + " more";
        dl->AddText(g_fonts.semibold, namePx, ImVec2(p.x + 24, ty + (rowH - namePx) * 0.5f - 2), U32(col::Dim), more.c_str());
    }
    if (n == 0) {
        const char* empty = "Nobody else here";
        const ImVec2 ts = g_fonts.semibold->CalcTextSizeA(28, FLT_MAX, 0, empty);
        dl->AddText(g_fonts.semibold, 28, ImVec2(p.x + (width - ts.x) * 0.5f, p.y + (by - p.y) * 0.4f), U32(col::Dim), empty);
    }
    // Opened by a look: a ring where your eyes are, like the notification pop-up's (no fill: it never hides anything).
    if (view.eyeOn) {
        const ImVec2 e(origin.x + view.eye.x, origin.y + view.eye.y);
        dl->AddCircle(e, 15, U32(col::Pale, 0.45f), 24, 2.0f);
        dl->AddCircleFilled(e, 3.5f, U32(col::Pale, 0.55f), 12);
    }
    return height;
}

static float DrawAlertsBody(Ui& ui, ImDrawList* dl, ImVec2 p, float width, float height, Ui::CardView& view, ImVec2 origin)
{
    // The notification list (cards1.png): square tabs and Clear all; a row per message with the app's color filling its
    // left edge; then a muted app and the two switches.
    if (!dl || !ui.alerts)
        return height;
    for (int t = 0; t < kListTargets; ++t)
        view.media[t] = ImVec4(0, 0, 0, 0);
    auto put = [&](int t, ImVec2 a, ImVec2 b) { view.media[t] = ImVec4(a.x - origin.x, a.y - origin.y, b.x - origin.x, b.y - origin.y); };
    auto lit = [&](int t) { return view.mediaHover[0] == t || view.mediaHover[1] == t || (view.eyeOn && view.eyeHover == t); };
    const alerts::Store& store = *ui.alerts;
    const alerts::Settings& set = store.Get();
    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    auto inTab = [&](const alerts::Alert& a) {
        return ui.alertsTab == 0 || (ui.alertsTab == 1 && a.source == alerts::Source::Windows) || (ui.alertsTab == 2 && a.source != alerts::Source::Windows);
    };
    int counts[3] = {};
    for (const alerts::Alert& a : store.List()) {
        ++counts[0];
        ++counts[a.source == alerts::Source::Windows ? 1 : 2];
    }
    // (This card is ~0.62 mm a pixel, 0.75 m away: nothing under ~21 px.)
    const float tabPx = 25, titlePx = 27, linePx = 23, smallPx = 22;
    const ImU32 grey = IM_COL32(154, 150, 181, 255); // #9a96b5

    // Tabs, and Clear all on the right, on one row.
    float y = p.y;
    {
        const char* names[3] = { "All", "Windows", "Apps" };
        const float h = 54;
        float x = p.x;
        for (int i = 0; i < 3; ++i) {
            const std::string n = std::to_string(counts[i]);
            const float tw = g_fonts.bold->CalcTextSizeA(tabPx, FLT_MAX, 0, names[i]).x;
            const float w = tw + 10 + g_fonts.bold->CalcTextSizeA(tabPx, FLT_MAX, 0, n.c_str()).x + 44;
            const ImVec2 a(x, y), b(x + w, y + h);
            const bool on = ui.alertsTab == i, hover = lit(kListTabs + i);
            SqButton(dl, a, b, hover, view.mediaPress == kListTabs + i, on, 1.0f, kSqRadius);
            const ImU32 ink = U32(on ? col::Ink : col::Text);
            const float mid = y + h * 0.5f;
            dl->AddText(g_fonts.bold, tabPx, ImVec2(a.x + 22, CapsY(g_fonts.bold, tabPx, mid)), ink, names[i]);
            dl->AddText(g_fonts.bold, tabPx, ImVec2(a.x + 22 + tw + 10, CapsY(g_fonts.bold, tabPx, mid)), U32(on ? col::Ink : col::Text, 0.65f), n.c_str());
            put(kListTabs + i, a, b);
            x = b.x + 10;
        }
        const char* clear = "Clear all";
        const float cw = g_fonts.bold->CalcTextSizeA(tabPx, FLT_MAX, 0, clear).x + 44;
        const ImVec2 c0(p.x + width - cw, y), c1(p.x + width, y + h);
        if (counts[0] > 0) {
            SqButton(dl, c0, c1, lit(kListClear), view.mediaPress == kListClear, false, 1.0f, kSqRadius);
            dl->AddText(g_fonts.bold, tabPx, ImVec2(c0.x + 22, CapsY(g_fonts.bold, tabPx, y + h * 0.5f)), U32(col::Text), clear);
            put(kListClear, c0, c1);
        }
        y += h + 16;
    }

    // The footer (at the bottom): a muted app, then the two switches.
    const float switchesH = 70;
    std::string mutedApp;
    int64_t mutedUntil = 0;
    for (const auto& [app, until] : set.mutedUntil)
        if (until > now) {
            mutedApp = app;
            mutedUntil = until;
            break;
        }
    const float mutedH = mutedApp.empty() ? 0.0f : 80.0f;
    const float moreH = 40;
    const float listBottom = p.y + height - switchesH - mutedH - 12;

    // The rows, newest first (unread ones with a pink dot): the app's color with its letter, who / app, the message;
    // on the right how long ago and, if it came more than once, x3 under it.
    const float rowH = 88, rowGap = 10;
    int shown = 0, left = 0;
    // A new tab fades the list in rising 8 px; a new message slides the rows down to make room and fades in at the top.
    static int lastTab = -1;
    static uint64_t lastTop = 0;
    static double tabAt = 0, newAt = 0;
    uint64_t top = 0;
    for (const alerts::Alert& a : store.List())
        if (inTab(a)) {
            top = a.id;
            break;
        }
    if (lastTab >= 0 && ui.alertsTab != lastTab)
        tabAt = media::SteadyNow();
    else if (lastTop != 0 && top != 0 && top != lastTop && store.Find(lastTop) != nullptr) // (a new one on top, the old still there)
        newAt = media::SteadyNow();
    lastTab = ui.alertsTab;
    lastTop = top;
    const float tabE = EaseOut(tabAt, 0.16), newE = EaseOut(newAt, 0.26);
    g_cardAppearing[kCardAlerts] |= tabE < 1 || newE < 1;
    dl->PushClipRect(ImVec2(p.x - 10, y - 2), ImVec2(p.x + width + 10, listBottom), true);
    const int rowsFirst = dl->VtxBuffer.Size;
    int firstRowEnd = -1;
    for (const alerts::Alert& a : store.List()) {
        if (!inTab(a))
            continue;
        if (shown == 1 && firstRowEnd < 0)
            firstRowEnd = dl->VtxBuffer.Size;
        if (left > 0 || y + rowH > listBottom - moreH) {
            ++left;
            continue;
        }
        const ImVec2 r0(p.x, y), r1(p.x + width, y + rowH);
        dl->AddRectFilled(r0, r1, U32(kSqWell), kSqRadius);
        DrawAlertTile(dl, r0, rowH, a, 1.0f, false, kSqRadius, ImDrawFlags_RoundCornersLeft);
        const float tx = p.x + rowH + 20;
        const std::string when = alerts::Ago(a.time, now);
        const float ww = g_fonts.semibold->CalcTextSizeA(smallPx, FLT_MAX, 0, when.c_str()).x;
        const float right = r1.x - 20, tw = right - tx - std::max(ww, 50.0f) - 20;
        const std::string who = a.title.empty() ? a.app : a.title;
        const std::string app = !a.title.empty() && a.app != a.title ? a.app : "";
        const float appW = app.empty() ? 0.0f : g_fonts.semibold->CalcTextSizeA(smallPx, FLT_MAX, 0, app.c_str()).x + 12;
        const std::string head = Ellipsize(g_fonts.bold, titlePx, who, std::max(80.0f, tw - appW - (a.read ? 0 : 24)));
        const float headW = g_fonts.bold->CalcTextSizeA(titlePx, FLT_MAX, 0, head.c_str()).x;
        const float headY = y + 30;
        dl->AddText(g_fonts.bold, titlePx, ImVec2(tx, CapsY(g_fonts.bold, titlePx, headY)), U32(col::Text), head.c_str());
        float hx = tx + headW + 12;
        if (!app.empty() && hx + appW < tx + tw + 30) {
            dl->AddText(g_fonts.semibold, smallPx, ImVec2(hx, CapsY(g_fonts.semibold, smallPx, headY + 1)), grey, app.c_str());
            hx += appW;
        }
        if (!a.read)
            dl->AddCircleFilled(ImVec2(hx + 6, headY), 6, U32(col::Accent), 14);
        const std::string line = set.hideText ? std::string("Message hidden") : a.body;
        dl->AddText(g_fonts.regular, linePx, ImVec2(tx, CapsY(g_fonts.regular, linePx, y + 62)), U32(set.hideText ? col::Track : kSqLabel), Ellipsize(g_fonts.regular, linePx, line, tw).c_str());
        dl->AddText(g_fonts.semibold, smallPx, ImVec2(right - ww, CapsY(g_fonts.semibold, smallPx, a.count > 1 ? y + 30 : y + rowH * 0.5f)), grey, when.c_str());
        if (a.count > 1) {
            const std::string n = "\xC3\x97" + std::to_string(a.count);
            const float nw = g_fonts.bold->CalcTextSizeA(smallPx, FLT_MAX, 0, n.c_str()).x;
            dl->AddText(g_fonts.bold, smallPx, ImVec2(right - nw, CapsY(g_fonts.bold, smallPx, y + 62)), U32(col::Warn), n.c_str());
        }
        y += rowH + rowGap;
        ++shown;
    }
    if (firstRowEnd < 0)
        firstRowEnd = dl->VtxBuffer.Size;
    if (newE < 1) { // the new one fades in where it is; the rows under it come down from a row higher
        const int end = dl->VtxBuffer.Size;
        for (int i = rowsFirst; i < firstRowEnd; ++i) {
            ImDrawVert& v = dl->VtxBuffer[i];
            v.col = (v.col & ~IM_COL32_A_MASK) | (static_cast<ImU32>(((v.col >> IM_COL32_A_SHIFT) & 0xFF) * newE) << IM_COL32_A_SHIFT);
        }
        for (int i = firstRowEnd; i < end; ++i)
            dl->VtxBuffer[i].pos.y -= (rowH + rowGap) * (1 - newE);
    }
    if (tabE < 1)
        ShiftFade(dl, rowsFirst, 8 * (1 - tabE), tabE);
    dl->PopClipRect();
    if (shown == 0) {
        const char* t = counts[0] == 0 ? "Nothing yet. What pops up on your desktop, and what apps send to VR, lands here." : "Nothing from these yet.";
        dl->AddText(g_fonts.regular, linePx, ImVec2(p.x + 4, y + 16), U32(kSqLabel), t, nullptr, width - 8);
    } else if (left > 0) {
        const std::string more = std::to_string(left) + (left == 1 ? " earlier one is" : " earlier ones are") + " on the panel";
        dl->AddText(g_fonts.regular, smallPx, ImVec2(p.x + 4, CapsY(g_fonts.regular, smallPx, y + 12)), grey, Ellipsize(g_fonts.regular, smallPx, more, width - 8).c_str());
    }

    // ---------------------------------------------------------------
    // Muted Slack until 18:15                                  [Unmute]
    float fy = p.y + height - switchesH - mutedH;
    if (!mutedApp.empty()) {
        dl->AddRectFilled(ImVec2(p.x, fy), ImVec2(p.x + width, fy + 3), U32(kSqFill));
        const float cy = fy + mutedH * 0.5f;
        const std::time_t tt = static_cast<std::time_t>(mutedUntil);
        std::tm tm{};
        localtime_s(&tm, &tt);
        char until[32];
        std::strftime(until, sizeof(until), "until %H:%M", &tm);
        const char* un = "Unmute";
        const float px = 24, uw = g_fonts.bold->CalcTextSizeA(px, FLT_MAX, 0, un).x + 44;
        float x = p.x + 4;
        dl->AddText(g_fonts.regular, px, ImVec2(x, CapsY(g_fonts.regular, px, cy)), U32(kSqLabel), "Muted");
        x += g_fonts.regular->CalcTextSizeA(px, FLT_MAX, 0, "Muted").x + 8;
        const std::string app = Ellipsize(g_fonts.bold, px, mutedApp, width - 420);
        dl->AddText(g_fonts.bold, px, ImVec2(x, CapsY(g_fonts.bold, px, cy)), U32(col::Text), app.c_str());
        x += g_fonts.bold->CalcTextSizeA(px, FLT_MAX, 0, app.c_str()).x + 8;
        dl->AddText(g_fonts.regular, px, ImVec2(x, CapsY(g_fonts.regular, px, cy)), U32(kSqLabel), until);
        const ImVec2 u0(p.x + width - uw, cy - 25), u1(p.x + width, cy + 25);
        SqButton(dl, u0, u1, lit(kListUnmute), view.mediaPress == kListUnmute, false, 1.0f, kSqRadius);
        dl->AddText(g_fonts.bold, px, ImVec2(u0.x + 22, CapsY(g_fonts.bold, px, cy)), U32(col::Text), un);
        put(kListUnmute, u0, u1);
        fy += mutedH;
    }
    // [o] Pop up in front of me      [o] Hide message text   (each with a line under it)
    const float half = width * 0.5f;
    const char* names[2] = { "Pop up in front of me", "Hide message text" };
    const char* subs[2] = { "Off: only in this list", "Shows who, not what" };
    const bool values[2] = { set.popup, set.hideText };
    for (int i = 0; i < 2; ++i) {
        const float cy = fy + switchesH * 0.5f;
        const ImVec2 s0(p.x + i * half, cy - 18);
        const int target = i == 0 ? kListPopup : kListHide;
        bool moving = false;
        DrawMiniSwitch(dl, s0, Flip(i == 0 ? "alerts.popup" : "alerts.hide", values[i], 0.14, moving), lit(target));
        g_cardAppearing[kCardAlerts] |= moving;
        dl->AddText(g_fonts.bold, 24, ImVec2(s0.x + 84, CapsY(g_fonts.bold, 24, cy - 14)), U32(col::Text), names[i]);
        dl->AddText(g_fonts.regular, 21, ImVec2(s0.x + 84, CapsY(g_fonts.regular, 21, cy + 16)), grey, Ellipsize(g_fonts.regular, 21, subs[i], half - 100).c_str());
        put(target, ImVec2(s0.x - 6, fy), ImVec2(s0.x + half - 20, fy + switchesH));
    }
    // Looked at: a ring where your eyes are, and one around the button they're on (a hover alone is faint on the tabs).
    if (view.eyeOn) {
        if (view.eyeHover >= 0 && view.eyeHover < kListTargets) {
            const ImVec4& r = view.media[view.eyeHover];
            if (r.z > r.x)
                dl->AddRect(ImVec2(origin.x + r.x - 4, origin.y + r.y - 4), ImVec2(origin.x + r.z + 4, origin.y + r.w + 4), U32(col::Good), kSqRadius + 4, 0, 4.0f);
        }
        const ImVec2 e(origin.x + view.eye.x, origin.y + view.eye.y);
        dl->AddCircle(e, 15, U32(col::Pale, 0.45f), 24, 2.0f);
        dl->AddCircleFilled(e, 3.5f, U32(col::Pale, 0.55f), 12);
    }
    return height;
}

// Who's talking in Discord (kCardTalk): a chip (headset, how many) for as long as you're in the call, then a pill
// per person down the card's right edge (it sits at the right of your
// view, so they hug the outside), the newest last. Lit (lime ring) while they
// talk; gray once they stop; kTalkGray seconds later it fades and slides out over kTalkFade.
static void DrawTalkWindow(Ui& ui)
{
    constexpr int kind = kCardTalk;
    Ui::CardView& view = ui.cards[kind];
    view.list = nullptr;
    view.rect = view.buttons[0] = view.buttons[1] = ImVec4(0, 0, 0, 0);
    if (!ui.wrist.cards[kind].open)
        return;
    const ImVec2 origin(kCardX[kind], kCardY[kind]);
    const float W = static_cast<float>(CardW(kind)), H = static_cast<float>(CardH(kind));
    ImGui::SetNextWindowPos(origin);
    ImGui::SetNextWindowSize(ImVec2(W, H));
    ImGui::Begin("##card_talk", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNav);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    view.list = dl;
    const double now = media::SteadyNow();
    // (0.2 m across 400 px at 0.92 m: 0.5 mm a pixel, names at 34 px.)
    const float rowH = 84, gap = 12, av = 68, namePx = 34;
    float y = origin.y + 8;
    ImVec2 lo(origin.x + W, origin.y + H), hi(origin.x, origin.y); // what's drawn (view.rect: where a look counts)
    auto grow = [&](ImVec2 a, ImVec2 b) {
        lo = ImVec2(std::min(lo.x, a.x), std::min(lo.y, a.y));
        hi = ImVec2(std::max(hi.x, b.x), std::max(hi.y, b.y));
    };
    { // The chip on top, there all through the call: a headset and how many are in it. Muted: a crossed-out mic
        // (coral) joins it; deafened: both crossed out, on solid coral.
        // Look at it (or the list) for a second: the Voice card opens here.
        const bool deaf = ui.voice.Deafened(), off = ui.voice.Muted();
        const std::string count = std::to_string(ui.voice.members.size());
        const float cw = g_fonts.bold->CalcTextSizeA(30, FLT_MAX, 0, count.c_str()).x, chipH = 60, micW = off ? 42.0f : 0.0f, chipW = 30 + micW + 34 + 12 + cw + 24;
        const ImVec2 p0(origin.x + W - 8 - chipW, y), p1(origin.x + W - 8, y + chipH);
        const ImVec4 tint = deaf ? col::Ink : col::Text;
        const ImU32 fill = deaf ? U32(col::Warn) : IM_COL32(20, 17, 48, 215);
        const float look = ui.talkLook; // looking at it: lime, filling from the left until the card opens (1 s)
        dl->AddRectFilled(p0, p1, fill, 14);
        if (look > 0) {
            dl->PushClipRect(p0, ImVec2(p0.x + (p1.x - p0.x) * look, p1.y), true);
            dl->AddRectFilled(p0, p1, U32(col::Good, 0.3f), 14);
            dl->PopClipRect();
            dl->AddRect(ImVec2(p0.x - 5, p0.y - 5), ImVec2(p1.x + 5, p1.y + 5), U32(col::Good), 19, 0, 4.0f);
        }
        dl->AddRect(p0, p1, U32(off ? col::Warn : col::Text, off ? 0.9f : 0.25f), 14, 0, off ? 3.5f : 2.5f);
        const ImU32 behind = deaf ? fill : IM_COL32(20, 17, 48, 255);
        if (off)
            DrawMicIcon(dl, ImVec2(p0.x + 30 + 14, y + chipH * 0.5f), 32, U32(deaf ? col::Ink : col::Warn), true, behind);
        DrawHeadsetIcon(dl, ImVec2(p0.x + 30 + micW + 17, y + chipH * 0.5f), 30, U32(tint), deaf, behind);
        dl->AddText(g_fonts.bold, 30, ImVec2(p0.x + 30 + micW + 34 + 12, y + (chipH - 30) * 0.5f - 2), U32(tint), count.c_str());
        grow(p0, p1);
        y += chipH + gap;
    }
    for (const Ui::TalkRow& r : ui.talk) {
        if (y + rowH > origin.y + H)
            break;
        const double t = r.speaking ? 0.0 : now - r.stoppedAt;
        const float a = t < kTalkGray ? 1.0f : std::clamp(1.0f - static_cast<float>((t - kTalkGray) / kTalkFade), 0.0f, 1.0f);
        const std::string name = Ellipsize(g_fonts.bold, namePx, r.name, W - 16 - av - 46);
        const float nw = g_fonts.bold->CalcTextSizeA(namePx, FLT_MAX, 0, name.c_str()).x;
        const float pillW = av + 16 + nw + 30;
        const float x = origin.x + W - 8 - pillW + 24 * (1 - a); // (fading: slides out to the right)
        const ImVec2 p0(x, y), p1(x + pillW, y + rowH);
        // (square, like the Voice card: talking is a lime row with dark text)
        const float rr = 14;
        if (r.speaking)
            dl->AddRectFilled(p0, p1, U32(col::Good, a), rr);
        else {
            dl->AddRectFilled(p0, p1, IM_COL32(13, 10, 24, static_cast<int>(220 * a)), rr);
            dl->AddRect(p0, p1, U32(col::Text, 0.14f * a), rr, 0, 2.5f);
        }
        const ImVec2 c(x + 8 + av * 0.5f, y + rowH * 0.5f);
        const ImU32 tint = r.speaking ? IM_COL32(255, 255, 255, static_cast<int>(255 * a)) : IM_COL32(120, 118, 135, static_cast<int>(255 * a));
        if (const ImTextureID tex = r.avatarUrl.empty() ? ImTextureID{} : ThumbTexture("web:" + r.avatarUrl)) {
            dl->AddImageRounded(tex, ImVec2(c.x - av * 0.5f, c.y - av * 0.5f), ImVec2(c.x + av * 0.5f, c.y + av * 0.5f), ImVec2(0, 0), ImVec2(1, 1), tint, kSqRadius);
        } else {
            dl->AddRectFilled(ImVec2(c.x - av * 0.5f, c.y - av * 0.5f), ImVec2(c.x + av * 0.5f, c.y + av * 0.5f), r.speaking ? U32(col::Accent, a) : U32(col::Dim, 0.6f * a), kSqRadius);
            const std::string letter = r.name.empty() ? "?" : r.name.substr(0, 1);
            const ImVec2 ls = g_fonts.bold->CalcTextSizeA(32, FLT_MAX, 0, letter.c_str());
            dl->AddText(g_fonts.bold, 32, ImVec2(c.x - ls.x * 0.5f, c.y - ls.y * 0.5f), U32(col::Ink, a), letter.c_str());
        }
        dl->AddText(g_fonts.bold, namePx, ImVec2(x + av + 22, y + (rowH - namePx) * 0.5f - 2), r.speaking ? U32(col::Ink, a) : U32(col::Dim, a), name.c_str());
        if (a > 0.5f)
            grow(p0, p1);
        y += rowH + gap;
    }
    view.rect = ImVec4(lo.x - origin.x, lo.y - origin.y, hi.x - origin.x, hi.y - origin.y);
    ImGui::End();
}

void DrawCardWindow(Ui& ui, int kind)
{
    if (kind == kCardTalk) {
        DrawTalkWindow(ui);
        return;
    }
    if (kind == kCardPopup) {
        DrawPopupWindow(ui);
        return;
    }
    Ui::CardView& view = ui.cards[kind];
    view.list = nullptr;
    view.rect = ImVec4(0, 0, 0, 0);
    static double openAt[kCardCount]; // when each card appeared (0: not open)
    if ((!ui.wrist.watch && !IsFreeCard(kind)) || (!ui.wrist.cards[kind].open && !CardClosing(kind))) { // (closing: drawn until its turn-off has played)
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
    ImGui::SetNextWindowSize(ImVec2(static_cast<float>(CardW(kind)), static_cast<float>(CardH(kind))));
    ImGui::Begin(kind == kCardStats ? "##card_stats" : kind == kCardMedia ? "##card_media" : kind == kCardSound ? "##card_sound" : kind == kCardFiles ? "##card_files" : kind == kCardWindows ? "##card_windows" : kind == kCardKeyboard ? "##card_keys" : kind == kCardPhoto ? "##card_photo" : kind == kCardAlerts ? "##card_alerts" : kind == kCardVoice ? "##card_voice" : kind == kCardTalk ? "##card_talk" : kind == kCardButtons ? "##card_buttons" : kind == kCardAddon ? "##card_addon" : kind == kCardAddon + 1 ? "##card_addon2" : "##card_addon3", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNav);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    view.list = dl;
    // pad: the texture's margin around the card; inside it, the mockups' padding: 24 at the sides, 18 on top, 20 below.
    const float pad = 26, inner = 24, innerTop = 18, innerBottom = 20, innerV = innerTop + innerBottom;
    const float W = static_cast<float>(CardW(kind)), H = static_cast<float>(CardH(kind));
    const float contentW = W - 2 * (pad + inner);
    const addons::Host::SlotPanel slotPanel = IsAddonCard(kind) && ui.addons ? ui.addons->PanelAt(kind - kCardAddon) : addons::Host::SlotPanel{};
    addons::Addon* addon = slotPanel.addon;
    const int slot = IsAddonCard(kind) ? kind - kCardAddon : 0;
    ImVec2 clip(-FLT_MAX, FLT_MAX); // the part of the body that shows, top and bottom (the Buttons card, scrolled)
    auto body = [&](ImDrawList* d, ImVec2 at) {
        if (kind == kCardStats)
            return DrawStats(ui, d, at, contentW);
        if (kind == kCardSound)
            return DrawSoundBody(ui, d, at, contentW, view, origin);
        if (kind == kCardButtons)
            return DrawButtonsBody(ui, d, at, contentW, origin, clip.x, clip.y);
        if (kind == kCardFiles) // fills the card (header: 2r + 10 = 44)
            return DrawFilesBody(ui, d, at, contentW, H - 2 * pad - innerV - kHeadH, view, origin);
        if (kind == kCardVoice) // fills the card (header: 44, like Files)
            return DrawVoiceBody(ui, d, at, contentW, H - 2 * pad - innerV - kHeadH, view, origin);
        if (kind == kCardAlerts) // fills the card (header: 44, like Files)
            return DrawAlertsBody(ui, d, at, contentW, H - 2 * pad - innerV - kHeadH, view, origin);
        if (kind == kCardWindows) // fills the card (header: 44, like Files)
            return DrawWindowsBody(ui, d, at, contentW, H - 2 * pad - innerV - kHeadH, view, origin);
        if (kind == kCardPhoto) // fills the card (header: 44, like Files)
            return DrawPhotoBody(ui, d, at, contentW, H - 2 * pad - innerV - kHeadH, view, origin);
        if (kind == kCardKeyboard) // fills the card (no header)
            return DrawKeysBody(ui, d, at, contentW, H - 2 * pad - innerV, view, origin);
        if (kind == kCardMedia) {
            if (!ui.watch.media.available) {
                std::fill(std::begin(view.media), std::end(view.media), ImVec4(0, 0, 0, 0));
                if (d)
                    d->AddText(g_fonts.regular, 24, at, U32(col::Dim), "Nothing is playing right now");
                return 40.0f;
            }
            MediaTargets t; // its own buttons and bar, pressed like the watch's
            t.rects = view.media;
            t.origin = origin;
            t.press = view.mediaPress;
            for (int h = 0; h < 2; ++h)
                if (view.mediaHover[h] >= 0 || (t.hover < 0 && view.cursorOn[h])) {
                    t.hover = view.mediaHover[h];
                    t.cursorOn = view.cursorOn[h];
                    t.cursor = view.cursor[h];
                }
            return DrawMediaBlock(ui, d, at, contentW, t);
        }
        if (!addon)
            return 0.0f;
        g_buttonSink = { &ui, kind, origin, nullptr }; // its buttons press like the wrist's
        const float h = DrawHudContent({ { addon, &slotPanel.panel->lines } }, d, at, contentW, 1.0f);
        g_buttonSink = ButtonSink();
        return h;
    };
    const float headH = kind == kCardKeyboard ? 0.0f : DrawCardHeader(ui, kind, nullptr, ImVec2(0, 0), contentW, ImVec2(0, 0));
    // The card can't be taller than its texture: an add-on panel with more lines than fit
    // scrolls (the stick, while you point at it).
    float bodyH = body(nullptr, ImVec2(0, 0)), scroll = 0;
    if (kind == kCardMedia) // (measured at 0,0: not where its buttons are)
        std::fill(std::begin(view.media), std::end(view.media), ImVec4(0, 0, 0, 0));
    float* const scrolled = IsAddonCard(kind) ? &ui.addonScroll[slot] : kind == kCardButtons ? &ui.buttonsScroll : nullptr;
    float& scrollMax = kind == kCardButtons ? ui.buttonsScrollMax : ui.addonScrollMax[slot];
    if (scrolled) {
        const float room = H - pad - innerV - headH - (kind == kCardButtons ? 4.0f : 0.0f);
        scrollMax = std::max(0.0f, bodyH - room);
        *scrolled = std::clamp(*scrolled, 0.0f, scrollMax);
        scroll = *scrolled;
        bodyH = std::min(bodyH, room);
    }
    const float h = headH + bodyH;
    // On the wrist it sits at the bottom edge (just above the watch); floating, in the
    // middle, so resizing (which scales around the middle) grows it in place.
    // (Flying back to the wrist it keeps the floating layout until it lands; see RunOverlay.)
    const bool floating = ui.wrist.cards[kind].floating || CardReturning(kind);
    const float bottom = floating ? origin.y + (H + h + innerV) * 0.5f : origin.y + H - pad, top = bottom - h - innerV;
    view.wristDrop = H * 0.5f - pad - (h + innerV) * 0.5f;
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
                kCardRadius + grow);
        }
    }
    // Popping off the watch and landing back on it: a comic explosion bursts out from behind it
    // (DrawExplosion): it pops out past full size, flickers between shapes, then shrinks away.
    const double popAge = media::SteadyNow() - g_cardPopAt[kind];
    const bool popBurst = g_cardPopAt[kind] > 0 && popAge >= 0 && popAge < kLandTime;
    if (CardLanding(kind) || popBurst) {
        const float s = static_cast<float>((popBurst ? popAge : media::SteadyNow() - g_cardReturnAt[kind] - kReturnTime) / kLandTime);
        float grow;
        if (s < 0.25f) { // pop (ease out with overshoot)
            const float u = s / 0.25f - 1, c1 = 2.6f;
            grow = 1 + (c1 + 1) * u * u * u + c1 * u * u;
        } else {
            grow = 1 + 0.25f * (s - 0.25f);
        }
        const float fade = s < 0.45f ? 1.0f : std::max(0.0f, 1 - (s - 0.45f) / 0.55f);
        const unsigned shape = static_cast<unsigned>(s * kLandTime / 0.045); // a new shape every ~4 frames
        DrawExplosion(dl, ImVec2(origin.x + W * 0.5f, midY), (W - 2 * pad) * 0.5f, (bottom - top) * 0.5f, grow * std::sqrt(fade), fade,
            0x9E3779B9u * (shape + 1) + static_cast<unsigned>(kind) * 7919u, ImVec2(origin.x + 4, origin.y + 4),
            ImVec2(origin.x + W - 4, origin.y + H - 4));
        // (the card is see-through: back it so the burst only shows around it)
        dl->AddRectFilled(ImVec2(origin.x + pad, top), ImVec2(origin.x + W - pad, bottom), IM_COL32(12, 11, 24, static_cast<int>(255 * fade)), kCardRadius);
    }
    DrawHudCard(dl, ImVec2(origin.x + pad, top), ImVec2(origin.x + W - pad, bottom), ui, kCardRadius);
    const int splitVertex = dl->VtxBuffer.Size, splitIndex = dl->IdxBuffer.Size; // the RGB split copies what is drawn from here on
    if (kind != kCardKeyboard)
        DrawCardHeader(ui, kind, dl, ImVec2(origin.x + pad + inner, top + innerTop), contentW, origin);
    else
        view.buttons[0] = view.buttons[1] = ImVec4(0, 0, 0, 0);
    const ImVec2 bodyAt(origin.x + pad + inner, top + innerTop + headH);
    if (scrolled && scrollMax > 0) {
        clip = ImVec2(bodyAt.y, bodyAt.y + bodyH);
        dl->PushClipRect(ImVec2(bodyAt.x - 3, bodyAt.y), ImVec2(bodyAt.x + contentW + 6, bodyAt.y + bodyH), true);
        body(dl, ImVec2(bodyAt.x, bodyAt.y - scroll));
        dl->PopClipRect();
        // A thin scroll bar down the card's right edge.
        const float trackX = origin.x + W - pad - 11, full = bodyH + scrollMax;
        const float thumb = std::max(24.0f, bodyH * bodyH / full);
        const float thumbY = bodyAt.y + (bodyH - thumb) * (scroll / scrollMax);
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
        const float widthM = ui.wrist.cards[kind].floating ? ui.wrist.cards[kind].width : WatchWidth(ui.wrist) * kStatsWidth / kHudWidth;
        const float fit = PointerFit(22, widthM / CardW(kind));
        const float ring = (22 - 12 * closeness) * fit;
        dl->PushClipRect(ImVec2(origin.x + view.rect.x, origin.y + view.rect.y), ImVec2(origin.x + view.rect.z, origin.y + view.rect.w), true);
        dl->AddCircleFilled(c, ring, U32(color, 0.10f + 0.15f * closeness), 32);
        dl->AddCircle(c, ring, U32(color, 0.45f + 0.5f * closeness), 32, std::max(1.5f, 3.0f * fit));
        dl->AddCircleFilled(c, (onButton ? 7.0f : 5.0f) * std::max(0.6f, fit), U32(onButton ? color : col::Text, 0.95f), 20);
        dl->PopClipRect(); // never past the card's edge
    }
    // Popped off the watch: a pale outline flashes and shrinks onto the card, a band of light
    // sweeps across it (and the explosion bursts out from behind it; see below the header).
    // (The overlay lifts it toward you meanwhile; see RunOverlay.)
    if (g_cardPopAt[kind] > 0) {
        const float s = static_cast<float>((media::SteadyNow() - g_cardPopAt[kind]) / kPopTime);
        if (s >= 0 && s < 1) {
            const ImVec2 a(origin.x + view.rect.x, origin.y + view.rect.y), b(origin.x + view.rect.z, origin.y + view.rect.w);
            const float fade = 1 - s;
            const float grow = 22.0f * fade * fade; // within the texture's 26 px margin
            dl->AddRect(ImVec2(a.x - grow, a.y - grow), ImVec2(b.x + grow, b.y + grow), U32(col::Pale, 0.9f * fade), kCardRadius + grow, 0, 4.0f);
            dl->AddRect(ImVec2(a.x - grow * 0.5f, a.y - grow * 0.5f), ImVec2(b.x + grow * 0.5f, b.y + grow * 0.5f), U32(col::Accent2, 0.5f * fade),
                kCardRadius + grow * 0.5f, 0, 2.0f);
            // The sweep: a slanted band of light crossing left to right in the first 70%.
            const float sw = std::min(1.0f, s / 0.7f);
            if (sw < 1) {
                const float bandW = 90, slant = (b.y - a.y) * 0.35f;
                const float x = a.x - bandW - slant + (b.x - a.x + 2 * bandW + 2 * slant) * sw;
                dl->PushClipRect(a, b, true);
                const ImU32 clear = U32(col::Text, 0.0f), lit = U32(col::Text, 0.3f * (1 - sw));
                // two halves, each fading out to its edge
                dl->AddRectFilledMultiColor(ImVec2(x, a.y), ImVec2(x + bandW * 0.5f, b.y), clear, lit, lit, clear);
                dl->AddRectFilledMultiColor(ImVec2(x + bandW * 0.5f, a.y), ImVec2(x + bandW, b.y), lit, clear, clear, lit);
                dl->PopClipRect();
            }
        }
    }
    // Sent back to the watch: while it flies there a band of light sweeps back across it (right
    // to left) and its edge brightens as it closes in; when it lands, an explosion bursts out
    // from behind it (drawn before the card), and a flash along its bottom edge.
    if (g_cardReturnAt[kind] > 0) {
        const double t = media::SteadyNow() - g_cardReturnAt[kind];
        const ImVec2 a(origin.x + view.rect.x, origin.y + view.rect.y), b(origin.x + view.rect.z, origin.y + view.rect.w);
        if (t >= 0 && t < kReturnTime) {
            const float s = static_cast<float>(t / kReturnTime);
            dl->AddRect(a, b, U32(col::Accent2, 0.15f + 0.6f * s * s), 30.0f, 0, 2.0f + 2.0f * s);
            const float bandW = 90, slant = (b.y - a.y) * 0.35f;
            const float x = b.x + slant - (b.x - a.x + 2 * bandW + 2 * slant) * s;
            dl->PushClipRect(a, b, true);
            const ImU32 clear = U32(col::Text, 0.0f), lit = U32(col::Text, 0.25f * (1 - s * 0.5f));
            dl->AddRectFilledMultiColor(ImVec2(x, a.y), ImVec2(x + bandW * 0.5f, b.y), clear, lit, lit, clear);
            dl->AddRectFilledMultiColor(ImVec2(x + bandW * 0.5f, a.y), ImVec2(x + bandW, b.y), lit, clear, clear, lit);
            dl->PopClipRect();
        } else if (t >= kReturnTime && t < kReturnTime + kLandTime) {
            const float s = static_cast<float>((t - kReturnTime) / kLandTime), fade = 1 - s;
            dl->AddRect(a, b, U32(col::Accent2, 0.75f * fade), 30.0f, 0, 4.0f);
            // the contact flash: a bright line along the bottom edge, glowing up into the card
            const float inset = 30.0f;
            dl->PushClipRect(a, b, true);
            dl->AddRectFilledMultiColor(ImVec2(a.x, b.y - 40), ImVec2(b.x, b.y), U32(col::Text, 0.0f), U32(col::Text, 0.0f),
                U32(col::Text, 0.3f * fade), U32(col::Text, 0.3f * fade));
            dl->PopClipRect();
            dl->AddLine(ImVec2(a.x + inset, b.y), ImVec2(b.x - inset, b.y), U32(col::Text, 0.9f * fade), 4.0f);
        }
    }
    // Closed: an old TV switching off. The picture folds toward its middle line, going white,
    // into a bright line; the line shrinks to a dot; the dot fades out.
    if (CardClosing(kind)) {
        const float s = static_cast<float>((media::SteadyNow() - g_cardCloseAt[kind]) / kCloseTime);
        const float cx = origin.x + W * 0.5f, half = (W - 2 * pad) * 0.5f;
        constexpr float kFold = 0.45f, kShrink = 0.75f;
        const ImU32 white = U32(col::Text), glow = ImGui::GetColorU32(ImVec4(0.78f, 0.9f, 0.98f, 0.45f));
        if (s < kFold) {
            const float u = s / kFold, k = std::max(0.012f, 1 - u * u); // folding faster and faster
            const float wide = 1 + 0.04f * u, w = 0.85f * u;
            for (int i = firstVertex; i < dl->VtxBuffer.Size; ++i) {
                ImDrawVert& v = dl->VtxBuffer[i];
                v.pos.x = cx + (v.pos.x - cx) * wide;
                v.pos.y = midY + (v.pos.y - midY) * k;
                const auto mix = [&](unsigned shift) {
                    const float c = static_cast<float>((v.col >> shift) & 255);
                    return static_cast<ImU32>(c + (255 - c) * w) << shift;
                };
                v.col = mix(IM_COL32_R_SHIFT) | mix(IM_COL32_G_SHIFT) | mix(IM_COL32_B_SHIFT) | (v.col & IM_COL32_A_MASK);
            }
            const float lineH = std::max(3.0f, (bottom - top) * k * 0.15f);
            dl->AddRectFilled(ImVec2(cx - half * wide, midY - lineH), ImVec2(cx + half * wide, midY + lineH), U32(col::Text, u * u), lineH);
        } else {
            for (int i = firstVertex; i < dl->VtxBuffer.Size; ++i)
                dl->VtxBuffer[i].col &= ~IM_COL32_A_MASK; // the picture is gone: only the line / dot below
            if (s < kShrink) {
                const float u = (s - kFold) / (kShrink - kFold), lh = half * 1.04f * std::max(0.012f, (1 - u) * (1 - u));
                dl->AddRectFilled(ImVec2(cx - lh - 10, midY - 14), ImVec2(cx + lh + 10, midY + 14), glow, 14.0f);
                dl->AddRectFilled(ImVec2(cx - lh, midY - 3), ImVec2(cx + lh, midY + 3), white, 3.0f);
            } else {
                const float u = (s - kShrink) / (1 - kShrink), fade = 1 - u;
                dl->AddCircleFilled(ImVec2(cx, midY), 6 + 16 * fade, ImGui::GetColorU32(ImVec4(0.78f, 0.9f, 0.98f, 0.45f * fade)), 32);
                dl->AddCircleFilled(ImVec2(cx, midY), 2 + 5 * fade, U32(col::Text, fade), 24);
            }
        }
    }
    ImGui::End();
}

} // namespace panel
