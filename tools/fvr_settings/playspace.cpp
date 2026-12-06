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

// Rotation (w x y z) + position -> matrix.
Mat FromQuat(const float q[4], const float p[3])
{
    const float w = q[0], x = q[1], y = q[2], z = q[3];
    Mat m;
    m.m[0][0] = 1 - 2 * (y * y + z * z);
    m.m[0][1] = 2 * (x * y - z * w);
    m.m[0][2] = 2 * (x * z + y * w);
    m.m[1][0] = 2 * (x * y + z * w);
    m.m[1][1] = 1 - 2 * (x * x + z * z);
    m.m[1][2] = 2 * (y * z - x * w);
    m.m[2][0] = 2 * (x * z - y * w);
    m.m[2][1] = 2 * (y * z + x * w);
    m.m[2][2] = 1 - 2 * (x * x + y * y);
    for (int i = 0; i < 3; ++i)
        m.m[i][3] = p[i];
    return m;
}

bool Same(const Mat& a, const Mat& b, float eps)
{
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c)
            if (std::fabs(a.m[r][c] - b.m[r][c]) > eps)
                return false;
    return true;
}

bool PureTranslation(const Mat& a)
{
    Mat r = a;
    r.m[0][3] = r.m[1][3] = r.m[2][3] = 0;
    return Same(r, Mat(), 1e-6f);
}

// A rotation's unit axis and angle (radians, 0..pi). Angle 0 gives axis (0, 1, 0).
void AxisAngle(const Mat& r, float* ax, float* ay, float* az, float* angle)
{
    const float c = std::clamp((r.m[0][0] + r.m[1][1] + r.m[2][2] - 1.0f) * 0.5f, -1.0f, 1.0f);
    *angle = std::acos(c);
    float x = r.m[2][1] - r.m[1][2], y = r.m[0][2] - r.m[2][0], z = r.m[1][0] - r.m[0][1];
    float n = std::sqrt(x * x + y * y + z * z);
    if (n < 1e-6f) { // no turn, or a half turn: the axis from the diagonal
        if (*angle < 1e-3f) {
            *ax = 0, *ay = 1, *az = 0;
            *angle = 0;
            return;
        }
        x = std::sqrt(std::max(0.0f, (r.m[0][0] + 1) * 0.5f));
        y = std::sqrt(std::max(0.0f, (r.m[1][1] + 1) * 0.5f));
        z = std::sqrt(std::max(0.0f, (r.m[2][2] + 1) * 0.5f));
        if (r.m[0][1] < 0)
            y = -y;
        if (r.m[0][2] < 0)
            z = -z;
        n = std::max(std::sqrt(x * x + y * y + z * z), 1e-6f);
    }
    *ax = x / n, *ay = y / n, *az = z / n;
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

// The rotation part of a pose kept to its turn about the vertical axis (swing-twist), same
// position: what SteamVR's play space (chaperone working copy) can store.
Mat YawOnly(const Mat& a)
{
    const float tr = a.m[0][0] + a.m[1][1] + a.m[2][2];
    const float qw = std::sqrt(std::max(0.0f, 1.0f + tr)) * 0.5f;
    float qy;
    if (qw > 1e-4f) {
        qy = (a.m[0][2] - a.m[2][0]) / (4.0f * qw);
    } else { // a half turn: take the sign of y from the largest component
        qy = std::sqrt(std::max(0.0f, 1.0f - a.m[0][0] + a.m[1][1] - a.m[2][2])) * 0.5f;
    }
    const float n = std::sqrt(qw * qw + qy * qy);
    Mat m = n > 1e-4f ? Rot(0, 1, 0, 2.0f * std::atan2(qy / n, qw / n)) : Mat();
    for (int i = 0; i < 3; ++i)
        m.m[i][3] = a.m[i][3];
    return m;
}

// SteamVR's full "raw -> standing" transform, the one SteamVR itself applies to every device.
// Its play space API only keeps a heading, but the runtime keeps this transform under the
// path /chaperone/standing/transform, which IVRPaths_002 (undocumented; the layout below is
// what OVR Advanced Settings 6 uses for Space Orient) can read and write. Writing it tilts the
// room for every driver's devices, body trackers included. SteamVR rebuilds it from the play
// space whenever that changes, so it has to be written again after each change.
namespace steampaths {

using PathHandle = uint64_t;
enum WriteType { Write_Set = 0 };
struct PathRead
{
    PathHandle path;
    void* buffer;
    uint32_t bufferSize;
    vr::PropertyTypeTag_t tag;
    uint32_t requiredSize;
    vr::ETrackedPropertyError error;
    const char* pathName;
};
struct PathWrite
{
    PathHandle path;
    WriteType type;
    vr::ETrackedPropertyError setError;
    void* buffer;
    uint32_t bufferSize;
    vr::PropertyTypeTag_t tag;
    vr::ETrackedPropertyError error;
    const char* pathName;
    bool postEvents;
    bool valueChanged;
};
class IPaths
{
public:
    virtual vr::ETrackedPropertyError ReadPathBatch(vr::PropertyContainerHandle_t root, PathRead* batch, uint32_t count) = 0;
    virtual vr::ETrackedPropertyError WritePathBatch(vr::PropertyContainerHandle_t root, PathWrite* batch, uint32_t count) = 0;
    virtual vr::ETrackedPropertyError StringToHandle(PathHandle* handle, const char* path) = 0;
    virtual vr::ETrackedPropertyError HandleToString(PathHandle handle, char* buffer, uint32_t size, uint32_t* used) = 0;
};
constexpr vr::PropertyContainerHandle_t kChaperoneRoot = 0x0000000600000003ULL;
constexpr const char* kStanding = "/chaperone/standing/transform";

IPaths* g_paths = nullptr;
PathHandle g_standing = 0;

bool Init()
{
    if (g_paths)
        return true;
    vr::EVRInitError e = vr::VRInitError_None;
    auto* p = static_cast<IPaths*>(vr::VR_GetGenericInterface("IVRPaths_002", &e));
    if (!p || e != vr::VRInitError_None)
        return false;
    PathHandle h = 0;
    if (p->StringToHandle(&h, kStanding) != vr::TrackedProp_Success)
        return false;
    g_paths = p;
    g_standing = h;
    return true;
}

bool Read(vr::HmdMatrix34_t* m)
{
    if (!g_paths)
        return false;
    PathRead r = {};
    r.path = g_standing;
    r.buffer = m;
    r.bufferSize = sizeof(*m);
    r.pathName = kStanding;
    return g_paths->ReadPathBatch(kChaperoneRoot, &r, 1) == vr::TrackedProp_Success && r.error == vr::TrackedProp_Success &&
           r.tag == vr::k_unHmdMatrix34PropertyTag && r.requiredSize == sizeof(*m);
}

bool Write(const vr::HmdMatrix34_t& m)
{
    if (!g_paths)
        return false;
    vr::HmdMatrix34_t copy = m;
    PathWrite w = {};
    w.path = g_standing;
    w.type = Write_Set;
    w.buffer = &copy;
    w.bufferSize = sizeof(copy);
    w.tag = vr::k_unHmdMatrix34PropertyTag;
    w.pathName = kStanding;
    w.postEvents = false;
    return g_paths->WritePathBatch(kChaperoneRoot, &w, 1) == vr::TrackedProp_Success && w.error == vr::TrackedProp_Success;
}

} // namespace steampaths

} // namespace

float Settings::GravityValue() const
{
    static const float v[4] = { 1.62f, 3.71f, 9.81f, 24.79f }; // Moon, Mars, Earth, Jupiter
    return gravityPreset >= 0 && gravityPreset < 4 ? v[gravityPreset] : gravityCustom;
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
      << "\ngravity2=" << s.gravityPreset << "\nspeed=" << s.speed << "\ngcustom=" << s.gravityCustom << "\nairfriction=" << s.airFriction
      << "\nfling=" << s.fling << "\n";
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
        else if (k == "gpreset") { // older presets: moon, earth, sun, custom
            int g = 1;
            in >> g;
            static const int to[4] = { 0, 2, 3, 4 };
            s.gravityPreset = to[std::clamp(g, 0, 3)];
        }
        else if (k == "gravity2") in >> s.gravityPreset;
        else if (k == "airfriction") in >> s.airFriction;
        else if (k == "fling") in >> s.fling;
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
    s.gravityPreset = std::clamp(s.gravityPreset, 0, 4);
    s.airFriction = std::clamp(s.airFriction, 0.0f, 0.95f);
    s.fling = std::clamp(s.fling, 0.5f, 3.0f);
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
    const Mat zs = FromVr(z); // SteamVR's play space (upright)
    m_z = zs;
    m_committed = zs;
    m_haveCommitted = true;
    m_haveZ = true;
    // Our driver's world transform (Space rotate's tilt): still set if only the panel restarted.
    if (driver) {
        float q[4], p[3];
        if (std::sscanf(driver("world").c_str(), "%f %f %f %f %f %f %f", &q[0], &q[1], &q[2], &q[3], &p[0], &p[1], &p[2]) == 7) {
            m_haveWorld = true;
            m_w = FromQuat(q, p);
            m_z = Mul(Inv(m_w), zs);
        }
    }
    // SteamVR's full play-space transform: usable only if what we read there is what SteamVR
    // itself uses (it answers GetRawZeroPoseToStandingAbsoluteTrackingPose from the same place).
    {
        vr::HmdMatrix34_t t{};
        const char* why = "IVRPaths_002 not offered";
        if (steampaths::Init()) {
            why = "can't read /chaperone/standing/transform";
            if (steampaths::Read(&t)) {
                why = "/chaperone/standing/transform doesn't match SteamVR's play space";
                if (vr::VRSystem() && Same(FromVr(t), FromVr(vr::VRSystem()->GetRawZeroPoseToStandingAbsoluteTrackingPose()), 1e-3f)) {
                    m_tiltPaths = true;
                    // The full play space, tilt included (the working copy only has its heading):
                    // a panel restart keeps your tilt.
                    m_z = Mul(Inv(m_w), Inv(FromVr(t)));
                }
            }
        }
        if (log) {
            std::string line = m_tiltPaths ? "play space: tilt goes to SteamVR's play space transform (every device)"
                                           : std::string("play space: tilt stays on our headset and controllers (") + why + ")";
            log(line.c_str());
        }
        if (m_tiltPaths && m_haveWorld && !Same(m_w, Mat(), 1e-5f)) { // a tilt left in our driver moves to SteamVR
            m_w = Mat();
            m_worldDirty = true;
            m_dirty = true;
        }
    }
    if (haveBase) {
        m_z0 = base;
        if (!s.keep) { // a fresh SteamVR session starts from the saved base
            m_z = base;
            m_w = Mat();
            m_worldDirty = m_haveWorld;
            m_dirty = true;
        }
    } else {
        m_z0 = zs;
        Save();
    }
}

// ---------------------------------------------------------------- offsets

Offset Engine::Current() const
{
    return ToOffset(Mul(Inv(m_z0), m_z));
}

void Engine::Change(const Mat& x)
{
    const Mat zOld = Mul(m_w, m_z);
    m_z = Mul(x, m_z);
    // Turning left/right and moving go to SteamVR's play space, so every device turns with you,
    // body trackers from other drivers (SlimeVR...) too. Only tilt and roll, which SteamVR's play
    // space can't take, go to our driver's world transform (headset and controllers only).
    // With SteamVR's full transform all of it goes to SteamVR (Apply), nothing to our driver.
    if (m_useWorld && !m_tiltPaths && !PureTranslation(x)) {
        // The same change seen in the raw frame, split into its turn about the vertical axis
        // (swing-twist) and the rest; the turn keeps your head where x puts it.
        const Mat xr = Mul(m_w, Mul(x, Inv(m_w)));
        const float tr = xr.m[0][0] + xr.m[1][1] + xr.m[2][2];
        const float qw = std::sqrt(std::max(0.0f, 1.0f + tr)) * 0.5f;
        const float qy = qw > 1e-4f ? (xr.m[0][2] - xr.m[2][0]) / (4.0f * qw) : 0.0f;
        const float n = std::sqrt(qw * qw + qy * qy);
        Mat yaw = n > 1e-4f ? Rot(0, 1, 0, 2.0f * std::atan2(qy / n, qw / n)) : Mat();
        float h[3]; // the head in the raw frame, before and after x
        for (int i = 0; i < 3; ++i)
            h[i] = m_w.m[i][0] * m_head[0] + m_w.m[i][1] * m_head[1] + m_w.m[i][2] * m_head[2] + m_w.m[i][3];
        for (int i = 0; i < 3; ++i) {
            const float moved = xr.m[i][0] * h[0] + xr.m[i][1] * h[1] + xr.m[i][2] * h[2] + xr.m[i][3];
            yaw.m[i][3] = moved - (yaw.m[i][0] * h[0] + yaw.m[i][1] * h[1] + yaw.m[i][2] * h[2]);
        }
        // SteamVR gets zOld turned by `yaw`; the driver keeps whatever is left.
        m_w = Mul(Mul(yaw, zOld), Inv(m_z));
        m_worldDirty = true;
    }
    m_dirty = true;
    ++m_version;
}

void Engine::SendWorld()
{
    m_worldDirty = false;
    if (!m_live || !m_haveWorld || !driver)
        return;
    char b[256];
    snprintf(b, sizeof(b), "world %.6f %.6f %.6f %.5f %.6f %.6f %.6f %.5f %.6f %.6f %.6f %.5f", m_w.m[0][0], m_w.m[0][1], m_w.m[0][2], m_w.m[0][3],
        m_w.m[1][0], m_w.m[1][1], m_w.m[1][2], m_w.m[1][3], m_w.m[2][0], m_w.m[2][1], m_w.m[2][2], m_w.m[2][3]);
    driver(b);
}

void Engine::SetOffset(const Offset& o)
{
    Change(Mul(Mul(m_z0, FromOffset(o)), Inv(m_z)));
    m_vel[0] = m_vel[1] = m_vel[2] = 0;
    m_liftVel = 0;
    m_dirty = true;
    ++m_version;
}

void Engine::ResetOffset()
{
    m_z = m_z0;
    if (m_haveWorld) {
        m_w = Mat();
        m_worldDirty = true;
    }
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
    // SteamVR gets m_w * m_z. Its play space keeps only the heading; any tilt goes to its full
    // transform right after (m_tiltPaths), or stays in m_w (our driver) otherwise.
    const Mat zs = Mul(m_w, m_z);
    // While you drag or turn: a preview (live for every app, no disk write). Once you stop:
    // one commit, so it is saved.
    const bool moving = m_dragging || m_spinning;
    // Tilted: only SteamVR's full transform changes. Touching the play space (preview or
    // commit) makes SteamVR rebuild its level version, which then flickers against ours.
    if (m_tiltPaths && Tilted()) {
        m_committed = zs;
        m_haveCommitted = true;
        WriteTilt(true);
        return;
    }
    const bool same = m_haveCommitted && Same(zs, m_committed, 1e-5f);
    if (same && (moving || !m_previewing)) {
        WriteTilt(false);
        return;
    }
    m_committed = zs;
    m_haveCommitted = true;
    const vr::HmdMatrix34_t z = ToVr(m_tiltPaths ? YawOnly(zs) : zs);
    setup->SetWorkingStandingZeroPoseToRawTrackingPose(&z);
    if (moving) {
        setup->ShowWorkingSetPreview();
        m_previewing = true;
    } else {
        setup->CommitWorkingCopy(vr::EChaperoneConfigFile_Live);
        if (m_previewing)
            setup->HideWorkingSetPreview();
        m_previewing = false;
    }
    WriteTilt(true);
}

bool Engine::Tilted() const
{
    const Mat zs = Mul(m_w, m_z);
    return !Same(YawOnly(zs), zs, 1e-4f);
}

void Engine::WriteTilt(bool force)
{
    if (!m_live || !m_tiltPaths)
        return;
    (void)force;
    // SteamVR rebuilds its transform from the play space after each change (ours or another
    // app's), so while tilted it is written every frame; level, SteamVR's own is already right.
    if (!Tilted())
        return;
    const vr::HmdMatrix34_t want = ToVr(Inv(Mul(m_w, m_z)));
    // Only when SteamVR's copy differs (it rebuilt it, or we moved): fewer writes, and the
    // count says how often SteamVR puts its own back while you're tilted.
    ++m_tiltFrames;
    vr::HmdMatrix34_t now{};
    const bool readOk = steampaths::Read(&now);
    if (readOk && Same(FromVr(now), FromVr(want), 1e-5f))
        return;
    ++m_tiltWrites;
    if (readOk) { // how far off SteamVR's copy was, and whether it is its own level one
        float d = 0;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c)
                d = std::max(d, std::fabs(now.m[r][c] - want.m[r][c]));
        m_tiltMaxDiff = std::max(m_tiltMaxDiff, d);
        if (Same(FromVr(now), YawOnly(FromVr(now)), 1e-4f))
            ++m_tiltLevel;
    }
    if (steampaths::Write(want))
        return;
    // SteamVR stopped taking it: the tilt goes back to our driver (SteamVR keeps the heading).
    m_tiltPaths = false;
    if (log)
        log("play space: writing SteamVR's play space transform failed; tilt goes back to our headset and controllers");
    if (m_haveWorld) {
        m_w = Mul(YawOnly(m_z), Inv(m_z));
        m_worldDirty = true;
    }
    m_dirty = true;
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
                    m_committed = m_z;
                    m_haveCommitted = true;
                    m_haveZ = true;
                    Save();
                }
            }
        }
        return;
    }
    const float dt = std::clamp(f.dt, 0.001f, 0.1f);
    m_useWorld = m_haveWorld && f.driverSpace;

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
    // Gravity and reset only matter when the room can move: with Space drag and Space rotate both off they do nothing.
    const bool moveTools = s.drag || s.rot;
    Track grav = Poll(m_tr[kBindGravity], s.bind[kBindGravity], f);
    Track reset = Poll(m_tr[kBindReset], s.bind[kBindReset], f);
    if (grav.started && moveTools) {
        s.gravity = !s.gravity;
        Save();
        Notice(s.gravity ? "Gravity on" : "Gravity off");
        if (buzz)
            buzz(grav.hand);
    }
    if (reset.started && moveTools) {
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
        std::copy(headPos, headPos + 3, m_head);
    }

    // ---- space drag and rotate
    const bool dragNow = s.drag && drag.active && drag.hand >= 0 && f.hasHand[drag.hand] && head;
    const bool spinNow = s.rot && spin.active && spin.hand >= 0 && f.hasHand[spin.hand] && head;
    auto handPos = [&](int h, float out[3]) {
        out[0] = f.hand[h].m[0][3];
        out[1] = f.hand[h].m[1][3];
        out[2] = f.hand[h].m[2][3];
    };
    // Space rotate: the room rotates with the controller's own rotation (twist, tilt, roll),
    // pivoting on your head so you rotate in place and never move. Upright only: just the
    // change in where the controller points, left / right (with steps if set). Every
    // direction: the whole rotation, so you can roll yourself upside down.
    auto rotate = [&](int h, bool fullRotation) {
        Mat cur = f.hand[h];
        cur.m[0][3] = cur.m[1][3] = cur.m[2][3] = 0;
        if (m_havePrevRot[h]) {
            Mat R;
            bool apply = false;
            if (fullRotation) {
                R = Mul(cur, Inv(m_prevHandRot[h]));
                apply = true;
            } else {
                // Heading of the controller's pointing direction (-Z) on the floor plane.
                const float fx = -cur.m[0][2], fz = -cur.m[2][2], px = -m_prevHandRot[h].m[0][2], pz = -m_prevHandRot[h].m[2][2];
                if (std::hypot(fx, fz) > 0.2f && std::hypot(px, pz) > 0.2f) { // (pointing straight up or down: no heading)
                    float dth = Wrap(std::atan2(fx, fz) - std::atan2(px, pz));
                    if (s.snap > 0) {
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
            }
            if (apply && fullRotation) {
                // Smoothed: the hand's turn is collected and handed to the room a little at a
                // time. Slow (hand tremor) it eases in over ~70 ms; fast turns follow within
                // ~12 ms, so big moves don't feel late.
                m_pendRot = Mul(R, m_pendRot);
                float ax, ay, az, ang;
                AxisAngle(m_pendRot, &ax, &ay, &az, &ang);
                const float speed = ang / dt; // rad/s still to go
                const float tau = 0.07f + (0.012f - 0.07f) * std::clamp(speed / (120.0f * kDeg), 0.0f, 1.0f);
                const float a = 1.0f - std::exp(-dt / tau);
                if (ang > 1e-5f) {
                    Change(About(headPos, Rot(ax, ay, az, ang * a)));
                    m_pendRot = Rot(ax, ay, az, ang * (1.0f - a));
                }
            } else if (apply) {
                Change(About(headPos, R));
            }
        }
        m_prevHandRot[h] = cur;
        m_havePrevRot[h] = true;
    };
    // Where the head is in the room (standing space): stays put while rotating, if all is well.
    auto headInRoom = [&](float out[3]) {
        const Mat inv = Inv(m_z);
        for (int i = 0; i < 3; ++i)
            out[i] = inv.m[i][0] * headPos[0] + inv.m[i][1] * headPos[1] + inv.m[i][2] * headPos[2] + inv.m[i][3];
    };
    if (dragNow) {
        const int h = drag.hand;
        float p[3];
        handPos(h, p);
        if (drag.started || !m_dragging) {
            m_dragging = true;
            m_dragHand = h;
            m_havePrev[h] = false;
            m_snapAcc = 0;
            m_vel[0] = m_vel[1] = m_vel[2] = 0;
            m_liftVel = 0;
            std::fill(std::begin(m_velHistT), std::end(m_velHistT), -10.0);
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
            std::copy(m_vel, m_vel + 3, m_velHist[m_velHistNext]);
            m_velHistT[m_velHistNext] = m_now;
            m_velHistNext = (m_velHistNext + 1) % kVelHist;
            m_dirty = true;
            ++m_version;
        }
        std::copy(p, p + 3, m_prevHand[h]);
        m_havePrev[h] = true;
    } else if (m_dragging) {
        m_dragging = false;
        m_havePrev[0] = m_havePrev[1] = false;
        if (s.gravity && s.momentum) {
            // The throw: the fastest moment of the last 0.15 s (the hand slows as you let go).
            float best = -1;
            for (int i = 0; i < kVelHist; ++i) {
                if (m_now - m_velHistT[i] > 0.15)
                    continue;
                const float* v = m_velHist[i];
                const float sp = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
                if (sp > best) {
                    best = sp;
                    std::copy(v, v + 3, m_vel);
                }
            }
            for (float& v : m_vel)
                v *= s.fling;
            m_liftVel = -m_vel[1]; // the world moving down is you going up
            m_vel[1] = 0;
        } else {
            m_vel[0] = m_vel[1] = m_vel[2] = 0;
            m_liftVel = 0;
        }
    }

    const bool wasSpinning = m_spinning;
    m_spinning = false;
    if (spinNow && !dragNow) {
        m_spinning = true;
        if (!wasSpinning) {
            m_snapAcc = 0;
            headInRoom(m_rotateStartHead);
        }
        rotate(spin.hand, s.anyDirection);
    } else {
        m_havePrevRot[0] = m_havePrevRot[1] = false;
        if (wasSpinning && head) { // what the smoothing still held: the rest of the turn, now
            float ax, ay, az, ang;
            AxisAngle(m_pendRot, &ax, &ay, &az, &ang);
            if (ang > 1e-5f)
                Change(About(headPos, m_pendRot));
        }
        m_pendRot = Mat();
        if (wasSpinning && log) {
            float now[3];
            headInRoom(now);
            const Offset o = Current();
            char b[160];
            snprintf(b, sizeof(b), "space rotate: head moved %.1f cm in the room while rotating; room now yaw %.0f pitch %.0f roll %.0f",
                100.0f * std::sqrt((now[0] - m_rotateStartHead[0]) * (now[0] - m_rotateStartHead[0]) + (now[1] - m_rotateStartHead[1]) * (now[1] - m_rotateStartHead[1]) +
                                   (now[2] - m_rotateStartHead[2]) * (now[2] - m_rotateStartHead[2])),
                o.yaw, o.pitch, o.roll);
            log(b);
            // Where the turn went: SteamVR's play space (every device) vs our driver (headset + controllers).
            const Offset sv = ToOffset(Mul(Inv(m_z0), Mul(m_w, m_z)));
            const float wTrace = std::clamp((m_w.m[0][0] + m_w.m[1][1] + m_w.m[2][2] - 1) * 0.5f, -1.0f, 1.0f);
            snprintf(b, sizeof(b), "space rotate: SteamVR play space yaw %.0f (pitch %.0f roll %.0f), driver-only rotation %.0f deg, tilt via %s",
                sv.yaw, sv.pitch, sv.roll, std::acos(wTrace) / kDeg,
                m_tiltPaths ? "SteamVR's transform" : m_useWorld ? "our driver" : "nothing (no driver poses)");
            log(b);
        }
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
            // In the air a throw keeps nearly all its speed; landing stops it (no sliding).
            if (grounded)
                m_vel[0] = m_vel[2] = 0;
            const float keep = std::pow(1.0f - std::clamp(s.airFriction, 0.0f, 0.95f), dt); // per second -> this frame
            if (s.momentum) {
                m_z.m[0][3] += m_vel[0] * dt;
                m_z.m[2][3] += m_vel[2] * dt;
                m_vel[0] *= keep;
                m_vel[2] *= keep;
            } else {
                m_vel[0] = m_vel[2] = 0;
            }
            m_z.m[1][3] = m_z0.m[1][3] - L;
            m_lift = L;
            m_dirty = true;
            ++m_version;
        }
    }

    // ---- push to SteamVR: every frame while you drag or turn (a preview, no disk write), else
    // at most ~22 times a second, plus one commit when you stop. A tilt kept in our driver is
    // sent in the same frame: the two together make one rotation, so neither may run ahead.
    const bool moving = m_dragging || m_spinning;
    if (!moving && m_previewing && !(m_tiltPaths && Tilted()))
        m_dirty = true; // just stopped (level): commit what the preview showed
    const bool commitNow = m_dirty && (moving || m_now - m_lastCommit >= 0.045);
    if (m_worldDirty && (commitNow || !m_dirty))
        SendWorld();
    if (!commitNow)
        WriteTilt(false);
    if (m_tiltFrames > 0 && m_now - m_tiltLogAt >= 60.0) {
        if (log) {
            char b[200];
            snprintf(b, sizeof(b), "tilt: last %.1f s: %d panel frames tilted, %d needed SteamVR's transform written (%d found level, max diff %.5f) (%s)",
                m_now - m_tiltLogAt, m_tiltFrames, m_tiltWrites, m_tiltLevel, m_tiltMaxDiff, moving ? "moving" : "still");
            log(b);
        }
        m_tiltFrames = m_tiltWrites = m_tiltLevel = 0;
        m_tiltMaxDiff = 0;
        m_tiltLogAt = m_now;
    }
    if (commitNow) {
        m_lastCommit = m_now;
        m_dirty = false;
        Apply();
    }
}

} // namespace playspace
