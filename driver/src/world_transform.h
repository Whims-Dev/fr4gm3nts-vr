#pragma once

#include "pose_math.h"

#include <openvr_driver.h>

#include <cmath>
#include <mutex>

// The panel's Space rotate: one "world from driver" transform applied to every device this
// driver reports (headset and controllers). SteamVR's own play space (the standing zero pose)
// only keeps a heading, so tilting or rolling the room (upside down) has to happen here.
// Identity unless the panel sets it; SteamVR restarts reset it.
namespace fvr::world {

struct Transform
{
    vr::HmdQuaternion_t q{ 1, 0, 0, 0 };
    double t[3] = {};
};

inline std::mutex& Mutex()
{
    static std::mutex m;
    return m;
}
inline Transform& Current()
{
    static Transform x;
    return x;
}

inline Transform Get()
{
    std::lock_guard l(Mutex());
    return Current();
}

// From a 3x4 rigid matrix (row major, as OpenVR's HmdMatrix34_t).
inline void SetFromMatrix(const float m[3][4])
{
    float q[4]; // w x y z
    const float trace = m[0][0] + m[1][1] + m[2][2];
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q[0] = 0.25f * s;
        q[1] = (m[2][1] - m[1][2]) / s;
        q[2] = (m[0][2] - m[2][0]) / s;
        q[3] = (m[1][0] - m[0][1]) / s;
    } else if (m[0][0] > m[1][1] && m[0][0] > m[2][2]) {
        const float s = std::sqrt(1.0f + m[0][0] - m[1][1] - m[2][2]) * 2.0f;
        q[0] = (m[2][1] - m[1][2]) / s;
        q[1] = 0.25f * s;
        q[2] = (m[0][1] + m[1][0]) / s;
        q[3] = (m[0][2] + m[2][0]) / s;
    } else if (m[1][1] > m[2][2]) {
        const float s = std::sqrt(1.0f + m[1][1] - m[0][0] - m[2][2]) * 2.0f;
        q[0] = (m[0][2] - m[2][0]) / s;
        q[1] = (m[0][1] + m[1][0]) / s;
        q[2] = 0.25f * s;
        q[3] = (m[1][2] + m[2][1]) / s;
    } else {
        const float s = std::sqrt(1.0f + m[2][2] - m[0][0] - m[1][1]) * 2.0f;
        q[0] = (m[1][0] - m[0][1]) / s;
        q[1] = (m[0][2] + m[2][0]) / s;
        q[2] = (m[1][2] + m[2][1]) / s;
        q[3] = 0.25f * s;
    }
    Transform x;
    x.q = posemath::Normalize({ q[0], q[1], q[2], q[3] });
    for (int i = 0; i < 3; ++i)
        x.t[i] = m[i][3];
    std::lock_guard l(Mutex());
    Current() = x;
}

// Put the transform on a pose about to go to SteamVR.
inline void Apply(vr::DriverPose_t& p)
{
    const Transform x = Get();
    p.qWorldFromDriverRotation = x.q;
    for (int i = 0; i < 3; ++i)
        p.vecWorldFromDriverTranslation[i] = x.t[i];
}

// A driver-space pose (position, rotation) in world space.
inline void ToWorld(const Transform& x, const float pos[3], const vr::HmdQuaternion_t& rot, float outPos[3], vr::HmdQuaternion_t* outRot)
{
    const vr::HmdVector3_t r = posemath::Rotate(x.q, pos);
    for (int i = 0; i < 3; ++i)
        outPos[i] = static_cast<float>(r.v[i] + x.t[i]);
    *outRot = posemath::Multiply(x.q, rot);
}

} // namespace fvr::world
