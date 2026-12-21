#include "moves.h"

#include <algorithm>
#include <cmath>

namespace panel {

namespace {

constexpr float kSnap = 0.09f;      // meters: pulled this far, a button comes off
constexpr float kPressSlack = 0.03f; // a hand moves this much while it just presses
constexpr float kGive = 0.34f;      // how much of the hand's way it follows while it holds on
constexpr float kCatch = 0.11f;     // let go this near its place: the watch takes it back

void Point(const vr::HmdMatrix34_t& m, const float p[3], float out[3])
{
    for (int r = 0; r < 3; ++r)
        out[r] = m.m[r][0] * p[0] + m.m[r][1] * p[1] + m.m[r][2] * p[2] + m.m[r][3];
}

float Length(const float v[3]) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }

float Distance(const float a[3], const float b[3])
{
    const float d[3] = { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
    return Length(d);
}

// The button in the air faces you, upright, turned by `roll`.
// The springs are stepped 4 times a frame; a frame longer than this (a hitch) is taken as this long, or the stiffest
// one (the flight back, k 3600, c 94) would swing wider every step instead of settling.
constexpr float kMaxSpringDt = 0.04f;

vr::HmdMatrix34_t Facing(const float at[3], const WatchMoves::Frame& f, float roll)
{
    float z[3] = { f.overlay.m[0][2], f.overlay.m[1][2], f.overlay.m[2][2] };
    if (f.headValid) {
        float v[3] = { f.head.m[0][3] - at[0], f.head.m[1][3] - at[1], f.head.m[2][3] - at[2] };
        if (const float l = Length(v); l > 0.05f)
            for (int i = 0; i < 3; ++i)
                z[i] = v[i] / l;
    }
    float x[3] = { z[2], 0, -z[0] }; // up x z
    const float l = Length(x);
    if (l < 0.05f) { // (straight above or below you)
        for (int i = 0; i < 3; ++i)
            x[i] = f.head.m[i][0];
    } else {
        for (float& v : x)
            v /= l;
    }
    const float y[3] = { z[1] * x[2] - z[2] * x[1], z[2] * x[0] - z[0] * x[2], z[0] * x[1] - z[1] * x[0] };
    const float c = std::cos(roll), s = std::sin(roll);
    vr::HmdMatrix34_t m{};
    for (int r = 0; r < 3; ++r) {
        m.m[r][0] = x[r] * c + y[r] * s;
        m.m[r][1] = y[r] * c - x[r] * s;
        m.m[r][2] = z[r];
        m.m[r][3] = at[r];
    }
    return m;
}

// The watch's scale at a size (it's drawn the same; the overlay is a bit smaller or bigger).
float ZoomAt(float level)
{
    return level < 1 ? 0.875f + 0.125f * std::max(level, -0.2f) : 1 + 0.075f * std::min(level - 1, 1.2f);
}

} // namespace

void WatchMoves::Start(ID3D11Device* device, const Ui& ui)
{
    m_texture.Create(device, kPullWidth, kPullHeight);
    if (vr::VROverlay()) // (null while it's tried out without SteamVR: FVR_SHOT_MOVES)
        vr::VROverlay()->CreateOverlay("fragmentsvr.pull", "FragmentsVR watch button", &m_overlay);
    if (m_overlay != vr::k_ulOverlayHandleInvalid)
        vr::VROverlay()->SetOverlaySortOrder(m_overlay, 2); // (over the watch it comes off)
    g_watchZoom = ZoomAt(static_cast<float>(ui.wrist.watchSize));
}

void WatchMoves::Begin(Ui& ui, int target, Phase phase)
{
    m_phase = phase;
    m_target = target;
    m_since = media::SteadyNow();
    m_tick = 0;
    m_far = 0;
    const ImVec4& r = ui.watchButtons[target];
    if (r.z > r.x)
        ui.pull.size = ImVec2(r.z - r.x, r.w - r.y);
    ui.pull.target = target;
    ui.pull.phase = phase;
    ui.pull.stretch = 0;
    ui.pull.near_ = false;
}

bool WatchMoves::Grab(Ui& ui, const Frame& f, int hand, int target)
{
    if (Busy() || !f.watch || !f.hand[hand])
        return false;
    const float px = f.widthM / kHudWidth;
    if (target == kWatchCorner) {
        if (!f.aims[hand])
            return false;
        if (ui.watchPage) // (the sizes are for the song and the batteries: back to those)
            return ui.watchPage = Ui::PageNone, false;
        const ImVec4& card = ui.hudCards[0];
        m_hand = hand;
        m_stretching = ui.watchStretching = true;
        m_grabX = (f.u[hand] - card.z) * px;
        m_grabY = (f.v[hand] - card.w) * px;
        m_step = ui.wrist.watchSize;
        return true;
    }
    if (CardOfButton(target) < 0)
        return false;
    const ImVec4& r = ui.watchButtons[target];
    if (r.z <= r.x)
        return false;
    Begin(ui, target, Held);
    m_hand = hand;
    m_slot[0] = ((r.x + r.z) * 0.5f - kHudWidth * 0.5f) * px;
    m_slot[1] = (kHudHeight * 0.5f - (r.y + r.w) * 0.5f) * px;
    m_slot[2] = 0.002f;
    const float tip[3] = { f.tip[hand].m[0][3], f.tip[hand].m[1][3], f.tip[hand].m[2][3] };
    Point(Inverse(f.overlay), tip, m_from);
    return true;
}

void WatchMoves::TakeBack(Ui& ui, int target, const vr::HmdMatrix34_t& from)
{
    if (Busy())
        return;
    m_hand = -1;
    Begin(ui, target, Back);
    for (int i = 0; i < 3; ++i) {
        m_at[i] = from.m[i][3];
        m_vel[i] = 0;
    }
    m_roll = m_rollVel = 0;
}

// The corner follows the laser along the sizes; let go, it settles on the nearest one with a little wobble.
void WatchMoves::Stretch(Ui& ui, const Frame& f, Result& r)
{
    const float was = ui.watchLevel;
    if (m_stretching) {
        const int h = m_hand;
        if (!f.watch || !f.hand[h] || f.trigger[h] < 0.3f) {
            m_stretching = ui.watchStretching = false;
            m_hand = -1;
            r.save = r.redraw = true;
            r.buzz[h] = true;
            Log("watch: size %s", ui.wrist.watchSize == 0 ? "small" : ui.wrist.watchSize == 1 ? "medium" : "large");
        } else if (f.aims[h]) {
            // Where the corner should be, from the watch's middle; then the size whose corner is nearest to that.
            const float px = f.widthM / kHudWidth, base = px / g_watchZoom;
            const float x = (f.u[h] - kHudWidth * 0.5f) * px - m_grabX, y = (f.v[h] - kHudAnchorY) * px - m_grabY;
            const float half = ui.hudCards[0].z - kHudWidth * 0.5f;
            const float most = ui.watchEnds[2] - ui.watchEnds[1] > 5 ? 2.0f : 1.0f; // (nothing playing: no larger one)
            float best = 1e9f, level = was;
            for (float l = -0.08f; l <= most + 0.081f; l += 0.02f) {
                const int i = l < 1 ? 0 : 1;
                const float end = ui.watchEnds[i] + (ui.watchEnds[i + 1] - ui.watchEnds[i]) * (l - i), zoom = ZoomAt(l) * base;
                const float dx = half * zoom - x, dy = (end - kHudAnchorY) * zoom - y;
                if (const float d = dx * dx + dy * dy; d < best)
                    best = d, level = l;
            }
            ui.watchLevel += (level - ui.watchLevel) * std::min(1.0f, f.dt * 24);
            m_speed = 0;
            ui.wrist.watchSize = std::clamp(static_cast<int>(ui.watchLevel + 0.5f), 0, static_cast<int>(most));
            if (ui.wrist.watchSize != m_step) {
                m_step = ui.wrist.watchSize;
                r.buzz[h] = true;
            }
        }
    } else {
        const float to = static_cast<float>(ui.wrist.watchSize);
        if (std::fabs(ui.watchLevel - to) < 0.002f && std::fabs(m_speed) < 0.02f) {
            ui.watchLevel = to;
            m_speed = 0;
        } else {
            const float step = std::min(f.dt, kMaxSpringDt) / 4; // (a hitch slows the spring: a long step would fling it)
            for (int i = 0; i < 4; ++i) {
                m_speed += (520 * (to - ui.watchLevel) - 24 * m_speed) * step;
                ui.watchLevel += m_speed * step;
            }
        }
    }
    if (ui.watchLevel != was)
        r.redraw = true;
    if (const float zoom = ZoomAt(ui.watchLevel); zoom != g_watchZoom) {
        g_watchZoom = zoom;
        r.place = true;
        ++ui.wristVersion; // (the cards above it follow)
    }
}

void WatchMoves::Pull(Ui& ui, const Frame& f, Result& r)
{
    if (m_phase == None)
        return;
    const double now = media::SteadyNow();
    const int h = m_hand;
    auto kick = [&](float by, bool bump) {
        m_kick = by;
        m_bump = bump;
        m_kickAt = now;
    };
    auto finish = [&] {
        m_phase = None;
        m_hand = -1;
        ui.pull = {};
        r.redraw = true;
    };
    // Its place on the watch, wherever the watch is now.
    const ImVec4& b = ui.watchButtons[m_target];
    if (b.z > b.x) {
        const float px = f.widthM / kHudWidth;
        m_slot[0] = ((b.x + b.z) * 0.5f - kHudWidth * 0.5f) * px;
        m_slot[1] = (kHudHeight * 0.5f - (b.y + b.w) * 0.5f) * px;
    }
    float slot[3];
    Point(f.overlay, m_slot, slot);

    if (m_phase == Held) {
        if (!f.watch || !f.hand[h]) {
            m_lean = 0;
            finish();
            return;
        }
        const float tip[3] = { f.tip[h].m[0][3], f.tip[h].m[1][3], f.tip[h].m[2][3] };
        float p[3];
        Point(Inverse(f.overlay), tip, p);
        const float d[3] = { p[0] - m_from[0], p[1] - m_from[1], p[2] - m_from[2] };
        const float way = Length(d), k = std::min(1.0f, way / kSnap); // (the whole way counts toward pulling it off)
        m_far = std::max(m_far, way);
        m_lean = k;
        // How it looks while it holds on: it stretches and slides the way it's pulled, but never past the watch's outline
        // (2026-12-20, user: pulled down and under, the stretch went under the watch; it may go there once it's off). Below
        // the face counts as neither toward you nor along it.
        const float flat = std::sqrt(d[0] * d[0] + d[1] * d[1]), toward = std::max(0.0f, d[2]), seen = std::sqrt(flat * flat + toward * toward);
        const ImVec2 dir = flat > 0.001f ? ImVec2(d[0] / flat, -d[1] / flat) : d[2] < 0 ? ImVec2(0, 1) : ImVec2(1, 0); // (pixels: y down)
        const float flatShare = seen > 0.001f ? flat / seen : d[2] < 0 ? 1.0f : 0.0f;
        const float px = f.widthM / kHudWidth;
        const ImVec4& face = ui.watchFace;
        auto fits = [&](float t) { // the stretched button, t of the way, inside the outline? (as DrawPullWindow draws it)
            if (face.z <= face.x || b.z <= b.x)
                return true;
            const float kv = k * t, hw = (b.z - b.x) * 0.5f, hh = (b.w - b.y) * 0.5f;
            const float most = (kPullWidth * 0.5f - 10) / hw;
            const float along = std::min(1 + 0.55f * kv * flatShare, most), across = 1 - 0.16f * kv * flatShare, whole = 1 + 0.1f * kv * (1 - flatShare);
            const ImVec2 mid((b.x + b.z) * 0.5f + d[0] * kGive * t / px, (b.y + b.w) * 0.5f - d[1] * kGive * t / px);
            for (int i = 0; i < 4; ++i) {
                const float x = i & 1 ? hw : -hw, y = i & 2 ? hh : -hh;
                const float l = (x * dir.x + y * dir.y) * along * whole, s = (y * dir.x - x * dir.y) * across * whole;
                const float vx = mid.x + dir.x * l - dir.y * s, vy = mid.y + dir.y * l + dir.x * s;
                if (vx < face.x + 2 || vx > face.z - 2 || vy < face.y + 2 || vy > face.w - 2)
                    return false;
            }
            return true;
        };
        float t = 1;
        if (!fits(1)) {
            float lo = 0, hi = 1;
            for (int i = 0; i < 8; ++i)
                (fits((lo + hi) * 0.5f) ? lo : hi) = (lo + hi) * 0.5f;
            t = lo;
        }
        float at[3] = { m_slot[0] + d[0] * kGive * t, m_slot[1] + d[1] * kGive * t, std::max(0.002f, m_slot[2] + toward * kGive) };
        Point(f.overlay, at, m_at);
        ui.pull.stretch = k * t;
        ui.pull.dir = dir;
        ui.pull.flat = flatShare;
        if (const int tick = static_cast<int>(k * 4); tick != m_tick) { // it strains: a tick at each quarter
            if (tick > m_tick && tick < 4)
                r.buzz[h] = true;
            m_tick = tick;
        }
        if (f.trigger[h] < 0.3f) {
            if (m_far < kPressSlack) {
                r.press = m_target;
                m_lean = 0;
                finish();
                return;
            }
            kick(m_lean, false);
            m_lean = 0;
            m_phase = Back; // it held on: back into its place
            m_hand = -1;
            m_since = now;
            ui.pull.phase = Back;
            ui.pull.stretch = 0;
            for (float& v : m_vel)
                v = 0;
            m_roll = m_rollVel = 0;
        } else if (way >= kSnap) {
            Log("watch: pulled a button off (%d)", m_target);
            m_phase = Loose;
            m_since = now;
            ui.pull.phase = Loose;
            ui.pull.looseAt = now;
            ui.pull.stretch = 0;
            r.buzz[0] = r.buzz[1] = true;
            kick(1, false);
            m_lean = 0;
            for (float& v : m_vel)
                v = 0;
            m_roll = m_rollVel = 0;
        }
    }
    if (m_phase == Loose || m_phase == Back) {
        float goal[3] = { slot[0], slot[1], slot[2] };
        float k = 3600, c = 94;
        if (m_phase == Loose) {
            if (!f.hand[h]) {
                finish();
                return;
            }
            for (int i = 0; i < 3; ++i) // just ahead of the hand
                goal[i] = f.tip[h].m[i][3] - 0.06f * f.tip[h].m[i][2];
            k = 2080, c = 54;
        } else if (!f.watch) {
            finish();
            return;
        }
        const vr::HmdMatrix34_t face = Facing(m_at, f, 0);
        for (int step = 0; step < 4; ++step) { // on a spring, so it lags and swings
            const float dt = std::min(f.dt, kMaxSpringDt) / 4; // (past ~0.085 s the stiff spring blows up)
            for (int i = 0; i < 3; ++i) {
                m_vel[i] += (k * (goal[i] - m_at[i]) - c * m_vel[i]) * dt;
                m_at[i] += m_vel[i] * dt;
            }
            const float across = m_vel[0] * face.m[0][0] + m_vel[1] * face.m[1][0] + m_vel[2] * face.m[2][0];
            const float to = m_phase == Loose ? std::clamp(-across * 0.45f, -0.42f, 0.42f) : 0.0f;
            m_rollVel += (1040 * (to - m_roll) - 24 * m_rollVel) * dt;
            m_roll += m_rollVel * dt;
        }
        const float toSlot = f.watch ? Distance(m_at, slot) : 10.0f;
        if (m_phase == Loose) {
            const bool close = toSlot < kCatch && now - m_since > 0.25;
            if (close != ui.pull.near_) {
                ui.pull.near_ = close;
                r.redraw = true;
            }
            if (f.trigger[h] < 0.3f) {
                if (close) {
                    m_phase = Back;
                    m_since = now;
                    ui.pull.phase = Back;
                    m_hand = -1;
                } else {
                    r.open = CardOfButton(m_target);
                    r.openAt = Facing(m_at, f, 0);
                    r.buzz[h] = true;
                    ui.tileBack = m_target; // (it used to just be there again: 2026-12-20, user)
                    ui.tileBackAt = now;
                    finish();
                    return;
                }
            }
        } else if (toSlot < 0.008f || now - m_since > 0.6) {
            kick(1, true);
            r.buzz[0] = r.buzz[1] = true;
            finish();
            return;
        }
    }
    Place(f, m_phase == Held ? 0 : m_roll);
}

void WatchMoves::Place(const Frame& f, float roll)
{
    if (m_overlay == vr::k_ulOverlayHandleInvalid)
        return;
    m_widthM = f.widthM * kPullWidth / kHudWidth;
    vr::VROverlay()->SetOverlayWidthInMeters(m_overlay, m_widthM);
    if (m_phase == Held && f.wearer != vr::k_unTrackedDeviceIndexInvalid) { // still on the watch: rides that hand with it
        vr::HmdMatrix34_t world = f.overlay;
        for (int r = 0; r < 3; ++r)
            world.m[r][3] = m_at[r];
        const vr::HmdMatrix34_t rel = Mul(Inverse(f.wearerPose), world);
        vr::VROverlay()->SetOverlayTransformTrackedDeviceRelative(m_overlay, f.wearer, &rel);
        return;
    }
    const vr::HmdMatrix34_t world = Facing(m_at, f, roll);
    vr::VROverlay()->SetOverlayTransformAbsolute(m_overlay, vr::TrackingUniverseStanding, &world);
}

WatchMoves::Result WatchMoves::Update(Ui& ui, const Frame& f)
{
    Result r;
    const int slotWas = ui.pull.phase;
    Stretch(ui, f, r);
    Pull(ui, f, r);
    if (ui.pull.phase != slotWas)
        r.redraw = true;

    // The watch leans along while a button holds on, swings back when it lets go, and bumps when one comes home.
    float lean = m_lean;
    if (m_kick > 0) {
        const float t = static_cast<float>(media::SteadyNow() - m_kickAt), left = m_kick * std::exp(-6.8f * t);
        lean += m_bump ? -left * std::sin(26 * t) : left * std::cos(30 * t);
        if (left < 0.02f)
            m_kick = 0;
    }
    if (std::fabs(lean) > 0.001f) {
        // Around the watch's middle: that side comes up toward you, and it slides a little that way.
        const float px = f.widthM / kHudWidth, middle = (kHudHeight * 0.5f - kHudAnchorY) * px;
        const float x = m_slot[0], y = m_slot[1] - middle, reach = std::max(0.01f, std::sqrt(x * x + y * y));
        const float angle = 0.1f * lean, c = std::cos(angle), s = std::sin(angle), ax = y / reach, ay = -x / reach; // the axis, in its plane
        const vr::HmdMatrix34_t turn = { { { c + ax * ax * (1 - c), ax * ay * (1 - c), ay * s, 0 }, { ax * ay * (1 - c), c + ay * ay * (1 - c), -ax * s, 0 },
            { -ay * s, ax * s, c, 0.004f * lean } } };
        const vr::HmdMatrix34_t up = { { { 1, 0, 0, 0 }, { 0, 1, 0, middle }, { 0, 0, 1, 0 } } }, down = { { { 1, 0, 0, 0 }, { 0, 1, 0, -middle }, { 0, 0, 1, 0 } } };
        r.lean = Mul(Mul(up, turn), down);
        r.place = m_leant = true;
    } else if (m_leant) { // straight again
        m_leant = false;
        r.place = true;
    }
    return r;
}

void WatchMoves::Submit(const Ui& ui, float alpha)
{
    if (m_overlay == vr::k_ulOverlayHandleInvalid)
        return;
    if (!ui.pull.phase) {
        if (m_shown) {
            vr::VROverlay()->HideOverlay(m_overlay);
            m_shown = false;
        }
        return;
    }
    vr::Texture_t t{ m_texture.texture.Get(), vr::TextureType_DirectX, vr::ColorSpace_Auto };
    vr::VROverlay()->SetOverlayTexture(m_overlay, &t);
    vr::VROverlay()->SetOverlayAlpha(m_overlay, alpha);
    if (!m_shown) {
        vr::VROverlay()->ShowOverlay(m_overlay);
        m_shown = true;
    }
}

} // namespace panel
