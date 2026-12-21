// The sky behind the watch's clock: it follows the time of day (fixed sunrise ~6:30, sunset ~18:30), over a city or hills.
// A few dozen triangles and no textures; it only changes when the watch is redrawn anyway.

#include "panel.h"

#include <chrono>

namespace panel {

namespace {

struct Phase
{
    float hour;
    ImVec4 top, low, far_, near_; // the sky's two ends, the land behind and in front
};

constexpr ImVec4 Rgb(uint32_t c) { return ImVec4(((c >> 16) & 255) / 255.0f, ((c >> 8) & 255) / 255.0f, (c & 255) / 255.0f, 1.0f); }

// The same colors as the mockup, held for a while and blended in between.
const Phase kNightP{ 0, Rgb(0x1b1f5e), Rgb(0x5a3f9c), Rgb(0x3a2f78), Rgb(0x1d1a44) };
const Phase kDawnP{ 0, Rgb(0xff9fb2), Rgb(0xffd79a), Rgb(0xc9688f), Rgb(0x7a3a6e) };
const Phase kDuskP{ 0, Rgb(0x4a2a7c), Rgb(0xff7a59), Rgb(0x7a2f6b), Rgb(0x3a1a4c) };

Phase DayPhase(bool hills) { return { 0, Rgb(0x58c4ff), Rgb(0xb4ecff), hills ? Rgb(0x6fcf8a) : Rgb(0x7f9fd0), hills ? Rgb(0x2f8f6a) : Rgb(0x5b7cb8) }; }

float Smooth(float v)
{
    v = std::clamp(v, 0.0f, 1.0f);
    return v * v * (3 - 2 * v);
}

ImVec4 Lerp(const ImVec4& a, const ImVec4& b, float t) { return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, 1.0f); }

Phase At(float hour, bool hills)
{
    const struct { float from, to; Phase a, b; } steps[] = {
        { 5.0f, 6.0f, kNightP, kDawnP }, { 7.0f, 8.5f, kDawnP, DayPhase(hills) }, { 16.5f, 18.0f, DayPhase(hills), kDuskP }, { 19.25f, 20.5f, kDuskP, kNightP } };
    Phase now = kNightP;
    for (const auto& s : steps)
        if (hour >= s.from) {
            const float t = Smooth((hour - s.from) / (s.to - s.from));
            now = { hour, Lerp(s.a.top, s.b.top, t), Lerp(s.a.low, s.b.low, t), Lerp(s.a.far_, s.b.far_, t), Lerp(s.a.near_, s.b.near_, t) };
        }
    return now;
}

constexpr float kPi = 3.14159265f;

float Luma(const ImVec4& c) { return 0.3f * c.x + 0.59f * c.y + 0.11f * c.z; }

// width, height above the strip's foot; every other one stands behind (the farther color)
constexpr int kCity[][2] = { { 20, 30 }, { 20, 16 }, { 32, 31 }, { 16, 14 }, { 32, 20 }, { 32, 14 }, { 26, 27 }, { 20, 18 }, { 26, 29 }, { 16, 13 }, { 32, 16 }, { 16, 27 }, { 20, 30 },
    { 32, 24 }, { 32, 30 }, { 20, 20 }, { 32, 16 }, { 26, 23 }, { 32, 26 }, { 20, 18 }, { 16, 30 }, { 32, 22 }, { 26, 31 }, { 26, 21 } };

void Cloud(ImDrawList* dl, ImVec2 p, float k, ImU32 color) // overlapping discs would show through each other: the caller keeps it opaque
{
    dl->AddCircleFilled(ImVec2(p.x + 10 * k, p.y + 10 * k), 9 * k, color, 18);
    dl->AddCircleFilled(ImVec2(p.x + 25 * k, p.y + 5 * k), 13 * k, color, 22);
    dl->AddCircleFilled(ImVec2(p.x + 40 * k, p.y + 9 * k), 10 * k, color, 18);
    dl->AddRectFilled(ImVec2(p.x + 2 * k, p.y + 8 * k), ImVec2(p.x + 51 * k, p.y + 19 * k), color, 6 * k);
}

// The femtanyl look (2026-12-20): the land is inked, printed off-register like a CRT, and now and then a volley of
// explosions goes off (lightning strikes on the hills). FVR_CHAOS_T=<seconds> holds the clock still, for pictures.
struct Rnd {
    uint32_t s;
    float operator()() { s = s * 1664525u + 1013904223u; return (s >> 8) / 16777216.0f; }
};
// A wobbly pen line: a few pieces, each a little off.
void Pen(ImDrawList* dl, ImVec2 p, ImVec2 q, ImU32 c, float t, Rnd& rnd)
{
    const int n = 3;
    ImVec2 from = p;
    for (int i = 1; i <= n; ++i) {
        const float f = i / static_cast<float>(n);
        const ImVec2 to = i == n ? q : ImVec2(p.x + (q.x - p.x) * f + (rnd() - 0.5f) * 1.6f, p.y + (q.y - p.y) * f + (rnd() - 0.5f) * 1.6f);
        dl->AddLine(from, to, c, t * (0.8f + 0.4f * rnd()));
        from = to;
    }
}
// A starburst like the cover art: one spiky shape printed three times inside itself, lime, coral, pale blue, every copy
// the same shape at a smaller size. Kites from the middle, so each piece is convex.
void Burst(ImDrawList* dl, ImVec2 c, float r, uint32_t seed, uint32_t frame, float turn, const ImVec4 (&colors)[3], ImU32 ink)
{
    constexpr int kSpikes = 13;
    Rnd shape{seed}, boil{seed * 31 + frame};
    ImVec2 in[kSpikes], out[kSpikes]; // at size 1
    for (int i = 0; i < kSpikes; ++i) {
        const float a0 = turn + (i + 0.25f * (shape() - 0.5f)) * 2 * kPi / kSpikes, a1 = turn + (i + 0.5f + 0.3f * (shape() - 0.5f)) * 2 * kPi / kSpikes;
        const float ri = 0.4f + 0.08f * shape() + 0.02f * boil(), ro = 0.62f + 0.38f * shape() + 0.04f * boil();
        in[i] = ImVec2(std::cos(a0) * ri, std::sin(a0) * ri);
        out[i] = ImVec2(std::cos(a1) * ro, std::sin(a1) * ro);
    }
    const ImDrawListFlags keep = dl->Flags;
    dl->Flags &= ~ImDrawListFlags_AntiAliasedFill; // (each kite's soft fringe would show as a seam)
    const float sizes[3] = { 1.0f, 0.74f, 0.46f };
    for (int l = 0; l < 3; ++l) {
        const float k = r * sizes[l];
        for (int i = 0; i < kSpikes; ++i) {
            dl->PathLineTo(c);
            dl->PathLineTo(ImVec2(c.x + in[i].x * k, c.y + in[i].y * k));
            dl->PathLineTo(ImVec2(c.x + out[i].x * k, c.y + out[i].y * k));
            dl->PathLineTo(ImVec2(c.x + in[(i + 1) % kSpikes].x * k, c.y + in[(i + 1) % kSpikes].y * k));
            dl->PathFillConvex(U32(colors[l]));
        }
    }
    dl->Flags = keep;
    ImVec2 edge[2 * kSpikes];
    for (int i = 0; i < kSpikes; ++i) {
        edge[2 * i] = ImVec2(c.x + in[i].x * r, c.y + in[i].y * r);
        edge[2 * i + 1] = ImVec2(c.x + out[i].x * r, c.y + out[i].y * r);
    }
    dl->AddPolyline(edge, 2 * kSpikes, ink, ImDrawFlags_Closed, std::max(1.5f, r * 0.035f));
}

float g_takeover = 0; // how far the sky has turned the explosions' colors (the clock's text follows it)

// An explosion, `f` of the way through (0..1): a flash, a burst that overshoots, a second one, speed lines, flying
// debris and smoke. `r` is its full size.
void Explode(ImDrawList* dl, ImVec2 c, float f, float r, uint32_t seed, uint32_t frame, const ImVec4 (&colors)[3], ImU32 ink,
    const ImVec4& debris, const ImVec4& smoke, ImVec2 a, ImVec2 b)
{
    Rnd rnd{seed * 7919u + 1};
    if (f > 0.32f) { // one cartoon smoke cloud rolls up out of it and thins away: puffs inked as one shape
        static constexpr float kPuffs[][3] = { { -0.5f, 0.1f, 0.36f }, { -0.15f, -0.2f, 0.45f }, { 0.25f, -0.1f, 0.42f }, { 0.55f, 0.15f, 0.32f },
            { 0.0f, 0.22f, 0.4f }, { -0.3f, -0.45f, 0.3f }, { 0.15f, -0.5f, 0.34f } };
        const float g = (f - 0.32f) / 0.68f;
        const float cs = r * 0.42f * (0.75f + 0.5f * g) * (1 - Smooth((g - 0.55f) / 0.45f));
        const ImVec2 cc(c.x, c.y - r * (0.15f + 0.45f * g));
        Rnd wob{seed + frame * 5};
        if (cs > 1) {
            float wobble[std::size(kPuffs)];
            for (float& v : wobble)
                v = 1 + 0.06f * (wob() - 0.5f);
            for (int pass = 0; pass < 2; ++pass) // ink a little bigger first, then the fill: only the outside edge stays inked
                for (size_t i = 0; i < std::size(kPuffs); ++i)
                    dl->AddCircleFilled(ImVec2(cc.x + kPuffs[i][0] * cs, cc.y + kPuffs[i][1] * cs), kPuffs[i][2] * cs * wobble[i] + (pass ? 0 : 2.4f),
                        pass ? U32(smoke) : ink, 18);
        }
    }
    // the burst: out past its size in two frames, a kick, then it holds and collapses
    float size = f < 0.1f ? 1.35f * f / 0.1f : f < 0.2f ? 1.35f - 0.35f * (f - 0.1f) / 0.1f : f < 0.38f ? 1.0f + 0.04f * (frame % 2) : 1.0f - Smooth((f - 0.38f) / 0.22f);
    if (size > 0.02f)
        Burst(dl, c, r * size, seed + 11, frame, 0.05f * frame, colors, ink);
    if (f > 0.04f && f < 0.35f) { // speed lines
        Rnd lines{seed + frame * 13};
        for (int i = 0; i < 18; ++i) {
            const float ang = i * 2 * kPi / 18 + lines() * 0.2f, r0 = r * (1.05f + 0.3f * f), r1 = r0 + r * (0.25f + 0.3f * lines());
            dl->AddLine(ImVec2(c.x + std::cos(ang) * r0, c.y + std::sin(ang) * r0), ImVec2(c.x + std::cos(ang) * r1, c.y + std::sin(ang) * r1), ink, 2.6f);
        }
    }
    if (f > 0.03f) { // debris, thrown up and falling back
        const float t = f * 1.0f;
        for (int i = 0; i < 14; ++i) {
            const float ang = -kPi * (0.1f + 0.8f * rnd()), speed = r * (2.0f + 2.6f * rnd()), spin = (rnd() - 0.5f) * 14, sz = r * (0.04f + 0.05f * rnd());
            const ImVec2 at(c.x + std::cos(ang) * speed * t, c.y + std::sin(ang) * speed * t + 0.5f * r * 14.0f * t * t);
            if (at.y > b.y + 10 || at.x < a.x - 10 || at.x > b.x + 10)
                continue;
            ImVec2 q[4];
            for (int j = 0; j < 4; ++j) {
                const float qa = spin * t + j * kPi / 2;
                q[j] = ImVec2(at.x + std::cos(qa) * sz, at.y + std::sin(qa) * sz * 0.7f);
            }
            dl->AddQuadFilled(q[0], q[1], q[2], q[3], U32(debris));
            dl->AddQuad(q[0], q[1], q[2], q[3], ink, 1.6f);
        }
    }
    if (f < 0.06f) // the flash
        dl->AddRectFilled(a, b, IM_COL32(255, 252, 235, 215));
}

double ChaosNow()
{
    static const char* held = std::getenv("FVR_CHAOS_T");
    if (held)
        return std::atof(held);
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Now and then something happens: one event per `period` seconds, at its own moment. Returns how far through it is
// (0..1), or -1 between events; `slot` says which event, to place it.
float Every(double now, double period, double length, uint64_t& slot)
{
    slot = static_cast<uint64_t>(now / period);
    Rnd rnd{static_cast<uint32_t>(slot * 2654435761u) + 7};
    const double start = slot * period + rnd() * (period - length);
    const double f = (now - start) / length;
    return f >= 0 && f < 1 ? static_cast<float>(f) : -1.0f;
}

} // namespace

SkyInk SkyInks(float hour)
{
    const Phase p = At(hour, false);
    if (g_takeover > 0.4f || Luma(Lerp(p.top, p.low, 0.45f)) > 0.56f) // a light sky (or one an explosion lit): dark text
        return { Rgb(0x14101f), Rgb(0x14101f), Rgb(0x8c1238) };
    const bool night = hour < 6 || hour > 20;
    return { Rgb(0xffffff), Rgb(0xe4e0f4), night ? Rgb(0xffb39c) : Rgb(0xffe0a8) };
}

void DrawSky(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius, float hour, bool hills, float bodyX, float fade)
{
    Phase p = At(hour, hills);
    const float w = b.x - a.x, h = b.y - a.y, k = w / 600.0f, u = h / 98.0f; // (made 600 x 98)
    const double now = ChaosNow();
    const uint32_t frame = static_cast<uint32_t>(g_inkFrame % kInkFrames);
    // Now and then a volley: three explosions in the city, three lightning strikes (each with an explosion where it lands)
    // on the hills, going off one after another, each in its own third of the sky so they never touch.
    constexpr int kBlasts = 3;
    constexpr double kStagger = 0.22;
    const double one = hills ? 1.2 : 0.95, volley = one + (kBlasts - 1) * kStagger;
    uint64_t slot = 0;
    const float event = Every(now, hills ? 8.0 : 7.0, volley, slot);
    const float boltPart = hills ? 0.22f : 0.0f; // (each strike's bolt comes first)
    struct Blast
    {
        float event = -1, blast = -1; // this one's own progress, and its explosion's
        ImVec2 at;
        float r = 0;
    } blasts[kBlasts];
    Rnd where{static_cast<uint32_t>(slot) * 747796405u + (hills ? 5u : 3u)};
    const int turn = static_cast<int>(slot % 6); // which third goes first
    static constexpr int kOrder[6][3] = { { 0, 1, 2 }, { 2, 0, 1 }, { 1, 2, 0 }, { 0, 2, 1 }, { 2, 1, 0 }, { 1, 0, 2 } };
    float shake = 0;
    for (int j = 0; j < kBlasts; ++j) {
        Blast& bl = blasts[j];
        const float third = static_cast<float>(kOrder[turn][j]);
        bl.at = ImVec2(a.x + (third + 0.3f + 0.4f * where()) / 3.0f * w, b.y - (hills ? 10 : 16 + 10 * where()) * u);
        bl.r = (hills ? 80 : 88 + 14 * where()) * u;
        if (event < 0)
            continue;
        const float e = static_cast<float>((event * volley - j * kStagger) / one);
        if (e < 0 || e >= 1)
            continue;
        bl.event = e;
        bl.blast = e >= boltPart ? (e - boltPart) / (1 - boltPart) : -1.0f;
        if (bl.blast >= 0 && bl.blast < 0.45f)
            shake = (frame % 2 ? 1.0f : -1.0f) * 7 * u * (1 - bl.blast / 0.45f);
    }
    const float sinceStart = event >= 0 ? static_cast<float>(event * volley - boltPart * one) : -1.0f; // seconds since the first explosion
    const ImVec4 boomColors[3] = { Rgb(0xa6e600), Rgb(0xff6a54), Rgb(0xb4cbe6) }; // lime, coral, pale blue, from the cover art
    g_takeover = 0;
    if (sinceStart >= 0) { // the sky turns the explosions' colors while they last
        const float left = static_cast<float>(volley - boltPart * one) - sinceStart; // seconds until the last one is over
        const float t = 0.9f * std::min(Smooth(sinceStart / 0.06f), Smooth((left - 0.12f) / 0.32f));
        g_takeover = t;
        p.top = Lerp(p.top, Rgb(0xff6a54), t);
        p.low = Lerp(p.low, Rgb(0xa6e600), t);
        p.far_ = Lerp(p.far_, Rgb(0xb4cbe6), t);
        p.near_ = Lerp(p.near_, Rgb(0x6f86a8), t);
    }
    const ImU32 inkC = U32(Rgb(0x0a0410), 1.0f);
    const int first = dl->VtxBuffer.Size;
    dl->AddRectFilled(a, b, IM_COL32_WHITE, radius, ImDrawFlags_RoundCornersTop);
    for (int i = first; i < dl->VtxBuffer.Size; ++i) { // the gradient (the edges' own alpha stays)
        ImDrawVert& v = dl->VtxBuffer[i];
        const float alpha = (v.col >> IM_COL32_A_SHIFT) / 255.0f;
        v.col = U32(Lerp(p.top, p.low, std::clamp((v.pos.y - a.y) / h, 0.0f, 1.0f)), alpha);
    }
    dl->PushClipRect(a, b, true);

    const float dark = hour < 12 ? 1 - Smooth((hour - 4.75f) / 1.0f) : Smooth((hour - 19.25f) / 1.0f);
    if (dark > 0) { // stars, where no text is
        static constexpr float kStars[][3] = { { 0.43f, 0.13f, 1.6f }, { 0.455f, 0.07f, 1.2f }, { 0.565f, 0.10f, 2.0f }, { 0.575f, 0.16f, 1.2f }, { 0.60f, 0.12f, 1.4f },
            { 0.655f, 0.16f, 1.5f }, { 0.685f, 0.21f, 1.3f }, { 0.70f, 0.13f, 1.8f }, { 0.755f, 0.08f, 1.2f }, { 0.79f, 0.17f, 1.5f }, { 0.84f, 0.20f, 1.9f }, { 0.895f, 0.10f, 1.3f },
            { 0.92f, 0.19f, 1.5f }, { 0.965f, 0.15f, 2.0f }, { 0.16f, 0.07f, 1.2f }, { 0.25f, 0.06f, 1.4f }, { 0.33f, 0.09f, 1.2f }, { 0.50f, 0.70f, 1.2f }, { 0.46f, 0.60f, 1.4f } };
        for (const auto& s : kStars)
            dl->AddCircleFilled(ImVec2(a.x + s[0] * w, a.y + s[1] * h), s[2] * u, U32(Rgb(0xf1eefc), dark * (s[2] > 1.4f ? 1.0f : 0.7f)), 8);
    }

    // The sun and the moon: up from behind the land, across from each other.
    const float high = a.y + 0.32f * h, down = b.y + 34 * u;
    auto riseAt = [&](float rise, float set) { // y of something up between these hours
        const float up = std::min(Smooth((hour - rise) / 2.0f), Smooth((set - hour) / 2.0f));
        return down + (high - down) * up;
    };
    if (hour > 5.4f && hour < 19.9f) {
        const ImVec2 c(bodyX, riseAt(5.4f, 19.9f));
        const float low = Smooth((c.y - high) / (0.5f * h));
        const ImVec4 sun = hour < 12 ? Lerp(Rgb(0xfff0a0), Rgb(0xfff3cf), low) : Lerp(Rgb(0xfff0a0), Rgb(0xffd07a), low);
        dl->AddCircleFilled(c, (25 + 5 * low) * u, U32(sun, 0.32f), 36);
        dl->AddCircleFilled(c, (17 + 5 * low) * u, U32(sun), 32);
        {
            Rnd rnd{33 + frame};
            for (int i = 0; i < 2; ++i)
                dl->AddCircle(ImVec2(c.x + (rnd() - 0.5f) * 2, c.y + (rnd() - 0.5f) * 2), (17 + 5 * low + i * 1.5f) * u, inkC, 20, 1.6f);
        }
    }
    const float moonHour = hour < 12 ? hour + 24 : hour;
    if (moonHour > 19.6f && moonHour < 30.2f) {
        const float up = std::min(Smooth((moonHour - 19.6f) / 1.4f), Smooth((30.2f - moonHour) / 1.4f));
        const ImVec2 c(bodyX, down + (high - down) * up);
        const ImVec2 bite(c.x + 7.5f * u, c.y - 5 * u);
        dl->AddCircleFilled(c, 17 * u, U32(Rgb(0xffe3a8)), 32);
        dl->AddCircleFilled(bite, 14.6f * u, U32(Lerp(p.top, p.low, std::clamp((bite.y - a.y) / h, 0.0f, 1.0f))), 30);
    }

    const float light = std::min(Smooth((hour - 5.5f) / 1.0f), 1 - Smooth((hour - 19.0f) / 1.0f));
    if (light > 0.02f) { // clouds, tinted toward the sky near sunset and as they fade
        const ImVec4 sky = Lerp(p.top, p.low, 0.12f);
        const float white = hour > 12 ? 1 - 0.75f * Smooth((hour - 16.5f) / 1.5f) : 0.75f + 0.25f * Smooth((hour - 7) / 1.5f);
        const ImVec4 c = Lerp(sky, hour > 16.5f ? Lerp(Rgb(0xffffff), Rgb(0xffb08a), Smooth((hour - 16.5f) / 1.5f)) : Rgb(0xffffff), white * light);
        Cloud(dl, ImVec2(std::max(bodyX + 46 * u, a.x + 0.62f * w), a.y + 7 * u), 0.66f * u, U32(c));
        Cloud(dl, ImVec2(a.x + 0.86f * w, a.y + 5 * u), 0.72f * u, U32(Lerp(sky, c, 0.8f)));
    }

    auto drawLand = [&](float shift, const ImU32* only, bool windows) {
        const float ox = a.x + shift;
        const ImU32 farC = only ? *only : U32(p.far_), nearC = only ? *only : U32(p.near_);
        if (hills) {
            auto ridge = [&](std::initializer_list<ImVec2> pts, ImU32 color) { // (strips down to the foot: no concave fill needed)
                const ImVec2* from = nullptr;
                for (const ImVec2& q : pts) {
                    if (from) {
                        const ImVec2 s[4] = { { ox + from->x * k, b.y - from->y * u }, { ox + q.x * k, b.y - q.y * u }, { ox + q.x * k, b.y }, { ox + from->x * k, b.y } };
                        dl->AddQuadFilled(s[0], s[1], s[2], s[3], color);
                    }
                    from = &q;
                }
            };
            const ImDrawListFlags flags = dl->Flags;
            dl->Flags &= ~ImDrawListFlags_AntiAliasedFill; // (neighboring strips would show a seam)
            ridge({ { 0, 24 }, { 46, 32 }, { 96, 22 }, { 160, 28 }, { 226, 18 }, { 270, 30 }, { 330, 20 }, { 400, 26 }, { 470, 16 }, { 540, 28 }, { 600, 20 } }, farC);
            ridge({ { 0, 10 }, { 70, 18 }, { 130, 8 }, { 220, 12 }, { 300, 6 }, { 380, 14 }, { 450, 6 }, { 530, 14 }, { 600, 8 } }, nearC);
            dl->Flags = flags;
        } else {
            const float lit = std::max(dark, Smooth((hour - 17.5f) / 1.0f) * (hour > 12 ? 1.0f : 0.0f));
            unsigned rng = 12345;
            float x = 0;
            for (size_t i = 0; i < std::size(kCity); ++i) {
                const float bw = static_cast<float>(kCity[i][0]), bh = static_cast<float>(kCity[i][1]) * u;
                dl->AddRectFilled(ImVec2(ox + x * k, b.y - bh), ImVec2(ox + (x + bw) * k + 0.6f, b.y), i % 2 ? nearC : farC);
                for (int wx = 0; wx < static_cast<int>((bw - 5) / 7); ++wx)
                    for (int wy = 0; wy < (kCity[i][1] - 6) / 8; ++wy) {
                        rng = rng * 1664525u + 1013904223u;
                        const unsigned r = rng >> 24; // each window comes on at its own moment
                        const float on = std::clamp(lit * 1.6f - r / 256.0f * 1.1f, 0.0f, 1.0f);
                        if (windows && r < 148 && on > 0)
                            dl->AddRectFilled(ImVec2(ox + (x + 4 + wx * 7) * k, b.y - bh + (5 + wy * 8) * u), ImVec2(ox + (x + 8 + wx * 7) * k, b.y - bh + (9.5f + wy * 8) * u), U32(Rgb(0xffd682), on));
                    }
                x += bw;
            }
        }
    };
    { // printed off-register: a pink copy left, a cyan one right
        const ImU32 pink = IM_COL32(255, 61, 127, 210), cyan = IM_COL32(80, 230, 255, 190);
        drawLand(shake - 6, &pink, false);
        drawLand(shake + 6, &cyan, false);
    }
    drawLand(shake, nullptr, true);
    { // pen over the land: outlines, hatching, wires
        Rnd rnd{55 + frame};
        if (hills) {
            const ImVec2 near_[] = { { 0, 10 }, { 70, 18 }, { 130, 8 }, { 220, 12 }, { 300, 6 }, { 380, 14 }, { 450, 6 }, { 530, 14 }, { 600, 8 } };
            const ImVec2 far_[] = { { 0, 24 }, { 46, 32 }, { 96, 22 }, { 160, 28 }, { 226, 18 }, { 270, 30 }, { 330, 20 }, { 400, 26 }, { 470, 16 }, { 540, 28 }, { 600, 20 } };
            for (const auto* line : { &far_[0], &near_[0] }) {
                const int n = line == far_ ? 11 : 9;
                for (int q = 1; q < n; ++q)
                    Pen(dl, ImVec2(a.x + line[q - 1].x * k, b.y - line[q - 1].y * u), ImVec2(a.x + line[q].x * k, b.y - line[q].y * u), inkC, 2.6f, rnd);
            }
            for (int q = 0; q < 46; ++q) { // grass scribbles
                const float x = a.x + w * rnd(), y = b.y - (2 + 7 * rnd()) * u;
                Pen(dl, ImVec2(x, y), ImVec2(x + 5 * k, y - 4 * u), inkC, 1.1f, rnd);
            }
        } else {
            float x = 0, prevTop = 0;
            for (size_t q = 0; q < std::size(kCity); ++q) {
                const float bw = static_cast<float>(kCity[q][0]), bh = static_cast<float>(kCity[q][1]) * u;
                const ImVec2 lo(a.x + x * k, b.y - bh), hi(a.x + (x + bw) * k, b.y + 2);
                Pen(dl, ImVec2(lo.x, hi.y), lo, inkC, 2.4f, rnd);
                Pen(dl, lo, ImVec2(hi.x, lo.y), inkC, 2.4f, rnd);
                Pen(dl, ImVec2(hi.x, lo.y), ImVec2(hi.x, hi.y), inkC, 2.4f, rnd);
                if (q % 2) { // hatching on the near ones
                    // (cut to the building by hand: a clip rect each would cost a draw call per building)
                    const float slope = 0.6f, rise = (hi.x - lo.x) * slope;
                    for (float hy = lo.y - rise; hy < hi.y; hy += 5) {
                        float x0 = lo.x, x1 = hi.x, y0 = hy, y1 = hy + rise;
                        if (y0 < lo.y) { x0 += (lo.y - y0) / slope; y0 = lo.y; }
                        if (y1 > hi.y) { x1 -= (y1 - hi.y) / slope; y1 = hi.y; }
                        if (x1 > x0)
                            dl->AddLine(ImVec2(x0, y0), ImVec2(x1, y1), U32(Rgb(0x0a0410), 0.55f), 1.3f);
                    }
                }
                if (rnd() < 0.3f) // an antenna
                    Pen(dl, ImVec2(lo.x + bw * k * 0.5f, lo.y), ImVec2(lo.x + bw * k * 0.5f + (rnd() - 0.5f) * 4, lo.y - (8 + 8 * rnd()) * u), inkC, 1.2f, rnd);
                if (q > 0 && rnd() < 0.45f) // a wire from the last roof
                    dl->AddBezierQuadratic(ImVec2(lo.x - 2, prevTop + 3), ImVec2(lo.x - bw * k * 0.3f, std::max(prevTop, lo.y) + 9 * u), ImVec2(lo.x + 3, lo.y + 3), inkC, 1.0f, 8);
                prevTop = lo.y;
                x += bw;
            }
        }
    }
    for (int j = 0; j < kBlasts; ++j) {
        const Blast& bl = blasts[j];
        if (hills && bl.event >= 0 && bl.event < boltPart + 0.15f) { // the bolt, from the top of the sky to where it lands
            Rnd jag{static_cast<uint32_t>(slot) * 97u + j * 31u + frame};
            ImVec2 pts[8];
            for (int i = 0; i < 8; ++i) {
                const float t = i / 7.0f;
                pts[i] = ImVec2(bl.at.x + (i == 0 || i == 7 ? 0 : (jag() - 0.5f) * 26 * k) + (1 - t) * 22 * k, a.y - 4 + (bl.at.y - a.y + 4) * t);
            }
            dl->AddPolyline(pts, 8, inkC, 0, 9.0f * u);
            dl->AddPolyline(pts, 8, U32(Rgb(0xfff3a0)), 0, 4.0f * u);
            if (bl.event < 0.06f)
                dl->AddRectFilled(a, b, IM_COL32(255, 255, 235, 120));
        }
        if (bl.blast >= 0)
            Explode(dl, ImVec2(bl.at.x + shake * 0.5f, bl.at.y), bl.blast, bl.r, static_cast<uint32_t>(slot) * 3 + j, frame, boomColors, inkC,
                Lerp(p.near_, Rgb(0x0a0410), 0.3f), Lerp(p.far_, Rgb(0x9a90b0), 0.5f), a, b);
    }
    { // a torn slice, scanlines, static
        Rnd rnd{13 + frame};
        const float band = a.y + h * (0.45f + 0.5f * rnd()), bandH = (8 + 8 * rnd()) * u;
        dl->PushClipRect(ImVec2(a.x, band), ImVec2(b.x, band + bandH), true); // a torn slice, shoved sideways
        drawLand((rnd() < 0.5f ? -1 : 1) * (8 + 14 * rnd()), nullptr, true);
        dl->AddRectFilled(ImVec2(a.x, band), ImVec2(b.x, band + bandH), IM_COL32(230, 220, 255, 40));
        dl->PopClipRect();
        for (float y = a.y; y < b.y; y += 3) // scanlines
            dl->AddRectFilled(ImVec2(a.x, y), ImVec2(b.x, y + 1.2f), IM_COL32(8, 2, 18, 85));
        for (int q = 0; q < 60; ++q) { // static
            const ImVec2 at(a.x + w * rnd(), a.y + h * rnd());
            dl->AddRectFilled(at, ImVec2(at.x + 1 + 2 * rnd(), at.y + 1), IM_COL32(255, 255, 255, static_cast<int>(60 + 120 * rnd())));
        }
    }
    dl->PopClipRect();

    if (fade <= 0)
        return;
    // Below the foot the land goes on and sinks into whatever is there, slowly at first (no line where the sky stops).
    const float foot = std::floor(b.y) - 1; // (over the land's last row: the sky showed through it as a hairline)
    auto sink = [&](float x0, float x1, const ImVec4& c) {
        constexpr int kSteps = 6;
        for (int i = 0; i < kSteps; ++i) {
            const float t0 = i / static_cast<float>(kSteps), t1 = (i + 1) / static_cast<float>(kSteps);
            const ImU32 c0 = U32(c, 1 - Smooth(t0)), c1 = U32(c, 1 - Smooth(t1));
            dl->AddRectFilledMultiColor(ImVec2(x0, foot + fade * t0), ImVec2(x1, foot + fade * t1), c0, c0, c1, c1);
        }
    };
    if (hills) {
        sink(a.x, b.x, p.near_);
    } else {
        float x = 0;
        for (size_t i = 0; i < std::size(kCity); ++i) {
            const float x0 = std::min(std::round(a.x + x * k), b.x);
            x += static_cast<float>(kCity[i][0]);
            sink(x0, i + 1 == std::size(kCity) ? b.x : std::min(std::round(a.x + x * k), b.x), i % 2 ? p.near_ : p.far_);
        }
    }
}

} // namespace panel
