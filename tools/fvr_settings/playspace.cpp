#include "playspace.h"

#include <openvr.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace playspace {

namespace {

constexpr float kPi = 3.14159265f;
constexpr float kDeg = kPi / 180.0f;

Mat Mul(const Mat& a, const Mat& b)
{
    Mat m;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c)
            m.m[r][c] = a.m[r][0] * b.m[0][c] + a.m[r][1] * b.m[1][c] + a.m[r][2] * b.m[2][c] + (c == 3 ? a.m[r][3] : 0.0f);
    }
    return m;
}

Mat Inv(const Mat& a)
{
    Mat m;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            m.m[r][c] = a.m[c][r];
    for (int r = 0; r < 3; ++r)
        m.m[r][3] = -(m.m[r][0] * a.m[0][3] + m.m[r][1] * a.m[1][3] + m.m[r][2] * a.m[2][3]);
    return m;
}

Mat Trans(float x, float y, float z)
{
    Mat m;
    m.m[0][3] = x;
    m.m[1][3] = y;
    m.m[2][3] = z;
    return m;
}

// Rotation by `angle` radians about the unit axis (Rodrigues).
Mat Rot(float ax, float ay, float az, float angle)
{
    const float c = std::cos(angle), s = std::sin(angle), t = 1 - c;
    Mat m;
    m.m[0][0] = t * ax * ax + c;
    m.m[0][1] = t * ax * ay - s * az;
    m.m[0][2] = t * ax * az + s * ay;
    m.m[1][0] = t * ax * ay + s * az;
    m.m[1][1] = t * ay * ay + c;
    m.m[1][2] = t * ay * az - s * ax;
    m.m[2][0] = t * ax * az - s * ay;
    m.m[2][1] = t * ay * az + s * ax;
    m.m[2][2] = t * az * az + c;
    return m;
}

// Rotate by R about the point p (all in the raw frame).
Mat About(const float p[3], const Mat& R)
{
    return Mul(Trans(p[0], p[1], p[2]), Mul(R, Trans(-p[0], -p[1], -p[2])));
}

// R = Ry(yaw) * Rx(pitch) * Rz(roll)
Mat FromOffset(const Offset& o)
{
    const Mat r = Mul(Rot(0, 1, 0, o.yaw * kDeg), Mul(Rot(1, 0, 0, o.pitch * kDeg), Rot(0, 0, 1, o.roll * kDeg)));
    Mat m = r;
    m.m[0][3] = o.x;
    m.m[1][3] = o.y;
    m.m[2][3] = o.z;
    return m;
}

Offset ToOffset(const Mat& m)
{
    Offset o;
    o.x = m.m[0][3];
    o.y = m.m[1][3];
    o.z = m.m[2][3];
    o.pitch = std::asin(std::clamp(-m.m[1][2], -1.0f, 1.0f)) / kDeg;
    o.yaw = std::atan2(m.m[0][2], m.m[2][2]) / kDeg;
    o.roll = std::atan2(m.m[1][0], m.m[1][1]) / kDeg;
    return o;
}

vr::HmdMatrix34_t ToVr(const Mat& a)
{
    vr::HmdMatrix34_t m;
    std::copy(&a.m[0][0], &a.m[0][0] + 12, &m.m[0][0]);
    return m;
}

Mat FromVr(const vr::HmdMatrix34_t& a)
{
    Mat m;
    std::copy(&a.m[0][0], &a.m[0][0] + 12, &m.m[0][0]);
    return m;
}

float Wrap(float a) // radians to -pi..pi
{
    while (a > kPi)
        a -= 2 * kPi;
    while (a < -kPi)
        a += 2 * kPi;
    return a;
}

bool BtnDown(int btn, int hand, const Input& in, float level = 0.6f)
{
    switch (btn) {
    case kStick: return (in.buttons[hand] & (1u << 4)) != 0;
    case kAX: return (in.buttons[hand] & 1u) != 0;
    case kBY: return (in.buttons[hand] & 4u) != 0;
    case kGrip: return in.grip[hand] > level;
    case kTrigger: return in.trigger[hand] > level;
    }
    return false;
}

} // namespace

float Settings::GravityValue() const
{
    static const float v[3] = { 1.6f, 9.8f, 274.0f };
    return gravityPreset >= 0 && gravityPreset < 3 ? v[gravityPreset] : gravityCustom;
}

// ---------------------------------------------------------------- saving

void Engine::Save() const
{
    if (m_ini.empty())
        return;
    std::ofstream f(m_ini);
    if (!f)
        return;
    f << "drag=" << s.drag << "\nrot=" << s.rot << "\nany=" << s.anyDirection << "\nlevel=" << s.levelFloor << "\nbuzz=" << s.buzz
      << "\nnodash=" << s.noDash << "\nkeep=" << s.keep << "\ngravity=" << s.gravity << "\nmomentum=" << s.momentum << "\nsnap=" << s.snap
      << "\ngpreset=" << s.gravityPreset << "\nspeed=" << s.speed << "\ngcustom=" << s.gravityCustom << "\n";
    for (int i = 0; i < kBindCount; ++i) {
        const Binding& b = s.bind[i];
        f << "bind" << i << "=" << b.set << " " << b.btn << " " << b.hand << " " << b.how << " " << b.mod << " " << b.time << "\n";
    }
    f << "base=";
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c)
            f << m_z0.m[r][c] << " ";
    f << "\n";
    for (const Spot& sp : spots)
        f << "spot=" << sp.name << "|" << sp.o.x << " " << sp.o.y << " " << sp.o.z << " " << sp.o.yaw << " " << sp.o.pitch << " " << sp.o.roll << "\n";
}

void Engine::Init(const std::filesystem::path& folder, bool live)
{
    m_live = live;
    m_ini = folder / "playspace.ini";
    bool haveBase = false;
    Mat base;
    std::ifstream f(m_ini);
    for (std::string line; std::getline(f, line);) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        std::istringstream in(v);
        auto b = [&](bool* x) { int t = 0; in >> t; *x = t != 0; };
        if (k == "drag") b(&s.drag);
        else if (k == "rot") b(&s.rot);
        else if (k == "any") b(&s.anyDirection);
        else if (k == "level") b(&s.levelFloor);
        else if (k == "buzz") b(&s.buzz);
        else if (k == "nodash") b(&s.noDash);
        else if (k == "keep") b(&s.keep);
        else if (k == "gravity") b(&s.gravity);
        else if (k == "momentum") b(&s.momentum);
        else if (k == "snap") in >> s.snap;
        else if (k == "gpreset") in >> s.gravityPreset;
        else if (k == "speed") in >> s.speed;
        else if (k == "gcustom") in >> s.gravityCustom;
        else if (k.rfind("bind", 0) == 0 && k.size() == 5 && k[4] >= '0' && k[4] < '0' + kBindCount) {
            Binding bd;
            int set = 0;
            in >> set >> bd.btn >> bd.hand >> bd.how >> bd.mod >> bd.time;
            if (in) {
                bd.set = set != 0;
                bd.btn = std::clamp(bd.btn, 0, kBtnCount - 1);
                bd.hand = std::clamp(bd.hand, 0, 2);
                bd.how = std::clamp(bd.how, 0, 2);
                bd.mod = std::clamp(bd.mod, 0, 2);
                bd.time = std::clamp(bd.time, 0.1f, 2.0f);
                s.bind[k[4] - '0'] = bd;
            }
        } else if (k == "base") {
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 4; ++c)
                    in >> base.m[r][c];
            haveBase = static_cast<bool>(in);
        } else if (k == "spot") {
            const size_t bar = v.find('|');
            if (bar != std::string::npos) {
                Spot sp;
                sp.name = v.substr(0, bar);
                std::istringstream o(v.substr(bar + 1));
                o >> sp.o.x >> sp.o.y >> sp.o.z >> sp.o.yaw >> sp.o.pitch >> sp.o.roll;
                if (o)
                    spots.push_back(sp);
            }
        }
    }
    s.speed = std::clamp(s.speed, 0.5f, 3.0f);
    s.snap = std::clamp(s.snap, 0, 3);
    if (!live) {
        m_haveZ = true; // screenshots
        return;
    }
    vr::IVRChaperoneSetup* setup = vr::VRChaperoneSetup();
    if (!setup)
        return;
    setup->RevertWorkingCopy();
    vr::HmdMatrix34_t z{};
    if (!setup->GetWorkingStandingZeroPoseToRawTrackingPose(&z))
        return; // no calibrated play space yet: Update tries again
    m_z = FromVr(z);
    m_haveZ = true;
    if (haveBase) {
        m_z0 = base;
        if (!s.keep) { // a fresh SteamVR session starts from the saved base
            m_z = base;
            m_dirty = true;
        }
    } else {
        m_z0 = m_z;
        Save();
    }
}

// ---------------------------------------------------------------- offsets

Offset Engine::Current() const
{
    return ToOffset(Mul(Inv(m_z0), m_z));
}

void Engine::SetOffset(const Offset& o)
{
    m_z = Mul(m_z0, FromOffset(o));
    m_vel[0] = m_vel[1] = m_vel[2] = 0;
    m_liftVel = 0;
    m_dirty = true;
    ++m_version;
}

void Engine::ResetOffset()
{
    m_z = m_z0;
    m_vel[0] = m_vel[1] = m_vel[2] = 0;
    m_liftVel = 0;
    m_lift = 0;
    m_dirty = true;
    ++m_version;
}

void Engine::Apply()
{
    if (!m_live || !m_haveZ)
        return;
    vr::IVRChaperoneSetup* setup = vr::VRChaperoneSetup();
    if (!setup)
        return;
    const vr::HmdMatrix34_t z = ToVr(m_z);
    setup->SetWorkingStandingZeroPoseToRawTrackingPose(&z);
    setup->CommitWorkingCopy(vr::EChaperoneConfigFile_Live);
}

void Engine::Notice(const char* text)
{
    m_notice = text;
    m_haveNotice = true;
}

bool Engine::TakeNotice(std::string* text)
{
    if (!m_haveNotice)
        return false;
    *text = m_notice;
    m_haveNotice = false;
    return true;
}

// ---------------------------------------------------------------- floor + listening

void Engine::FloorBegin()
{
    m_floor = Floor::WaitTrigger;
    m_floorProgress = 0;
    m_trigWas[0] = m_trigWas[1] = true; // a trigger already held doesn't count
}

void Engine::FloorCancel()
{
    m_floor = Floor::Idle;
}

void Engine::ListenBegin()
{
    m_listening = true;
    m_listenDone = false;
    m_lpInit = false;
}

bool Engine::ListenResult(Binding* b)
{
    if (!m_listenDone)
        return false;
    m_listenDone = false;
    *b = m_listenResult;
    return true;
}

// ---------------------------------------------------------------- bindings

Engine::Track Engine::Poll(Track& t, const Binding& b, const Frame& f)
{
    const bool enabled = b.set && f.in.valid && !(s.noDash && f.dashboardOpen);
    bool down = false;
    int hand = -1;
    if (enabled) {
        for (int h = 0; h < 2 && !down; ++h) {
            if (b.hand != kEither && b.hand != h)
                continue;
            if (!BtnDown(b.btn, h, f.in, t.down ? 0.4f : 0.75f))
                continue;
            if (b.mod == kModGrip && !BtnDown(kGrip, h, f.in))
                continue;
            if (b.mod == kModTrigger && !BtnDown(kTrigger, h, f.in))
                continue;
            down = true;
            hand = h;
        }
    }
    const bool wasActive = t.active;
    if (down && !t.down) { // pressed just now
        t.downAt = m_now;
        t.armed = (m_now - t.lastRelease) < 0.4;
        t.lastRelease = t.armed ? -10 : m_now; // (the time of the last first press)
    }
    if (!down) {
        t.armed = false;
        t.active = false;
    } else if (b.how == kPress) {
        t.active = true;
    } else if (b.how == kHold) {
        t.active = m_now - t.downAt >= b.time;
    } else {
        t.active = t.armed;
    }
    t.down = down;
    t.hand = hand;
    t.started = t.active && !wasActive;
    return t;
}

void Engine::Update(const Frame& f)
{
    m_now += f.dt;
    if (!m_haveZ) {
        if (m_live && m_now - m_lastCommit > 2.0) { // maybe SteamVR just got its play space
            m_lastCommit = m_now;
            if (vr::IVRChaperoneSetup* setup = vr::VRChaperoneSetup()) {
                setup->RevertWorkingCopy();
                vr::HmdMatrix34_t z{};
                if (setup->GetWorkingStandingZeroPoseToRawTrackingPose(&z)) {
                    m_z = FromVr(z);
                    m_z0 = m_z;
                    m_haveZ = true;
                    Save();
                }
            }
        }
        return;
    }
    const float dt = std::clamp(f.dt, 0.001f, 0.1f);

    // ---- listening for a press (bindings editor)
    if (m_listening && f.in.valid) {
        bool now[2][kBtnCount] = {};
        for (int h = 0; h < 2; ++h)
            for (int b = 0; b < kBtnCount; ++b)
                now[h][b] = BtnDown(b, h, f.in, 0.8f);
        if (!m_lpInit) {
            std::copy(&now[0][0], &now[0][0] + 2 * kBtnCount, &m_lp[0][0]);
            m_lpInit = true;
        }
        for (int h = 0; h < 2 && m_listening; ++h)
            for (int b = 0; b < kBtnCount && m_listening; ++b)
                if (now[h][b] && !m_lp[h][b]) {
                    m_listenResult = Binding{ true, b, h == 0 ? kLeft : kRight, kPress, kNoMod, 0.3f };
                    m_listenDone = true;
                    m_listening = false;
                }
        std::copy(&now[0][0], &now[0][0] + 2 * kBtnCount, &m_lp[0][0]);
    }

    // ---- set floor
    if (m_floor != Floor::Idle) {
        if (m_floor == Floor::WaitTrigger && f.in.valid && f.hasHand[0] && f.hasHand[1]) {
            const bool trig[2] = { f.in.trigger[0] > 0.8f, f.in.trigger[1] > 0.8f };
            for (int h = 0; h < 2; ++h) {
                if (trig[h] && !m_trigWas[h]) {
                    const int rest = 1 - h;
                    if (f.hand[rest].m[1][3] < f.hand[h].m[1][3] - 0.05f) { // the other one is lower: resting on the floor
                        m_floor = Floor::Holding;
                        m_floorHand = rest;
                        m_floorAt = m_now;
                        m_floorSum = 0;
                        m_floorN = 0;
                        m_floorMin = 1e9f;
                        m_floorMax = -1e9f;
                    }
                }
                m_trigWas[h] = trig[h];
            }
        } else if (m_floor == Floor::Holding) {
            if (!f.hasHand[m_floorHand]) {
                m_floor = Floor::WaitTrigger;
            } else {
                const float y = f.hand[m_floorHand].m[1][3];
                m_floorSum += y;
                ++m_floorN;
                m_floorMin = std::min(m_floorMin, y);
                m_floorMax = std::max(m_floorMax, y);
                if (m_floorMax - m_floorMin > 0.025f) { // it moved: start the hold again
                    m_floorAt = m_now;
                    m_floorSum = 0;
                    m_floorN = 0;
                    m_floorMin = 1e9f;
                    m_floorMax = -1e9f;
                }
                m_floorProgress = std::clamp(static_cast<float>((m_now - m_floorAt) / 1.2), 0.0f, 1.0f);
                if (m_now - m_floorAt >= 1.2 && m_floorN > 5) {
                    // The controller's origin sits a little above the floor when it lies flat.
                    const float rawFloor = m_floorSum / m_floorN - 0.03f;
                    const float delta = rawFloor - m_z.m[1][3];
                    m_floorMoved = -delta; // positive = the floor came up toward you? (shown as cm moved)
                    m_z.m[1][3] += delta;
                    m_z0.m[1][3] += delta;
                    m_dirty = true;
                    ++m_version;
                    Save();
                    m_floor = Floor::Done;
                    m_floorAt = m_now;
                    m_notice = "Floor set.";
                    m_haveNotice = true;
                }
            }
        } else if (m_floor == Floor::Done && m_now - m_floorAt > 0.6) {
            m_floor = Floor::Idle;
        }
    }

    // ---- bindings
    Track drag = Poll(m_tr[kBindDrag], s.bind[kBindDrag], f);
    Track spin = Poll(m_tr[kBindSpin], s.bind[kBindSpin], f);
    Track grav = Poll(m_tr[kBindGravity], s.bind[kBindGravity], f);
    Track reset = Poll(m_tr[kBindReset], s.bind[kBindReset], f);
    if (grav.started) {
        s.gravity = !s.gravity;
        Save();
        Notice(s.gravity ? "Gravity on" : "Gravity off");
        if (buzz)
            buzz(grav.hand);
    }
    if (reset.started) {
        ResetOffset();
        Notice("Play space back where SteamVR put it");
        if (buzz)
            buzz(reset.hand);
    }

    const float* head = f.hasHead ? &f.head.m[0][3] : nullptr;
    float headPos[3] = {};
    if (head) {
        headPos[0] = f.head.m[0][3];
        headPos[1] = f.head.m[1][3];
        headPos[2] = f.head.m[2][3];
    }

    // ---- space drag and rotate
    const bool dragNow = s.drag && drag.active && drag.hand >= 0 && f.hasHand[drag.hand] && head;
    const bool spinNow = spin.active && spin.hand >= 0 && f.hasHand[spin.hand] && head;
    auto handPos = [&](int h, float out[3]) {
        out[0] = f.hand[h].m[0][3];
        out[1] = f.hand[h].m[1][3];
        out[2] = f.hand[h].m[2][3];
    };
    // Turns the room about the head, following how the hand swings round you.
    auto turn = [&](int h, bool fullRotation, bool allowSnap) {
        float p[3];
        handPos(h, p);
        const float rel[3] = { p[0] - headPos[0], p[1] - headPos[1], p[2] - headPos[2] };
        if (m_havePrevRel[h]) {
            const float* pr = m_prevRel[h];
            Mat R;
            bool apply = false;
            if (fullRotation) {
                const float cx = pr[1] * rel[2] - pr[2] * rel[1], cy = pr[2] * rel[0] - pr[0] * rel[2], cz = pr[0] * rel[1] - pr[1] * rel[0];
                const float cl = std::sqrt(cx * cx + cy * cy + cz * cz);
                const float la = std::sqrt(pr[0] * pr[0] + pr[1] * pr[1] + pr[2] * pr[2]), lb = std::sqrt(rel[0] * rel[0] + rel[1] * rel[1] + rel[2] * rel[2]);
                if (cl > 1e-5f && la > 0.08f && lb > 0.08f) {
                    const float dotv = (pr[0] * rel[0] + pr[1] * rel[1] + pr[2] * rel[2]) / (la * lb);
                    R = Rot(cx / cl, cy / cl, cz / cl, std::acos(std::clamp(dotv, -1.0f, 1.0f)));
                    apply = true;
                }
            } else if (std::hypot(rel[0], rel[2]) > 0.08f && std::hypot(pr[0], pr[2]) > 0.08f) {
                float dth = Wrap(std::atan2(rel[0], rel[2]) - std::atan2(pr[0], pr[2]));
                if (allowSnap && s.snap > 0) {
                    const float step = (s.snap == 1 ? 15.0f : s.snap == 2 ? 45.0f : 90.0f) * kDeg;
                    m_snapAcc += dth;
                    if (std::fabs(m_snapAcc) >= step) {
                        dth = m_snapAcc > 0 ? step : -step;
                        m_snapAcc = 0;
                    } else {
                        dth = 0;
                    }
                }
                if (dth != 0) {
                    R = Rot(0, 1, 0, dth);
                    apply = true;
                }
            }
            if (apply) {
                m_z = Mul(About(headPos, R), m_z);
                m_dirty = true;
                ++m_version;
            }
        }
        std::copy(rel, rel + 3, m_prevRel[h]);
        m_havePrevRel[h] = true;
    };

    if (dragNow) {
        const int h = drag.hand;
        float p[3];
        handPos(h, p);
        if (drag.started || !m_dragging) {
            m_dragging = true;
            m_dragHand = h;
            m_havePrev[h] = false;
            m_havePrevRel[h] = false;
            m_snapAcc = 0;
            m_vel[0] = m_vel[1] = m_vel[2] = 0;
            m_liftVel = 0;
            if (s.buzz && buzz)
                buzz(h);
        }
        if (m_havePrev[h]) {
            float d[3] = { (p[0] - m_prevHand[h][0]) * s.speed, (p[1] - m_prevHand[h][1]) * s.speed, (p[2] - m_prevHand[h][2]) * s.speed };
            if (s.levelFloor)
                d[1] = 0;
            m_z = Mul(Trans(d[0], d[1], d[2]), m_z);
            for (int i = 0; i < 3; ++i)
                m_vel[i] += (d[i] / dt - m_vel[i]) * 0.35f;
            m_dirty = true;
            ++m_version;
        }
        if (s.rot)
            turn(h, s.anyDirection, true);
        std::copy(p, p + 3, m_prevHand[h]);
        m_havePrev[h] = true;
    } else if (m_dragging) {
        m_dragging = false;
        m_havePrev[0] = m_havePrev[1] = false;
        m_havePrevRel[m_dragHand >= 0 ? m_dragHand : 0] = false;
        if (s.gravity && s.momentum) {
            m_liftVel = -m_vel[1]; // the world moving down is you going up
        } else {
            m_vel[0] = m_vel[1] = m_vel[2] = 0;
            m_liftVel = 0;
        }
    }

    m_spinning = false;
    if (spinNow && !dragNow) {
        m_spinning = true;
        turn(spin.hand, s.anyDirection, true);
    } else if (!spinNow) {
        for (int h = 0; h < 2; ++h)
            if (!(dragNow && h == drag.hand))
                m_havePrevRel[h] = false;
    }

    // ---- gravity and momentum
    m_lift = std::max(0.0f, m_z0.m[1][3] - m_z.m[1][3]);
    if (!m_dragging && s.gravity) {
        const bool moving = m_lift > 0.0005f || m_liftVel > 0.0f || (s.momentum && (std::fabs(m_vel[0]) > 0.01f || std::fabs(m_vel[2]) > 0.01f));
        if (moving) {
            float L = m_lift;
            m_liftVel -= s.GravityValue() * dt;
            L += m_liftVel * dt;
            bool grounded = false;
            if (L <= 0) {
                L = 0;
                m_liftVel = 0;
                grounded = true;
            }
            const float friction = grounded ? 6.0f : 0.5f;
            if (s.momentum) {
                m_z.m[0][3] += m_vel[0] * dt;
                m_z.m[2][3] += m_vel[2] * dt;
                const float k = std::exp(-friction * dt);
                m_vel[0] *= k;
                m_vel[2] *= k;
            } else {
                m_vel[0] = m_vel[2] = 0;
            }
            m_z.m[1][3] = m_z0.m[1][3] - L;
            m_lift = L;
            m_dirty = true;
            ++m_version;
        }
    }

    // ---- push to SteamVR, at most ~22 times a second
    if (m_dirty && m_now - m_lastCommit >= 0.045) {
        m_lastCommit = m_now;
        m_dirty = false;
        Apply();
    }
}

} // namespace playspace
