#pragma once

#include <openvr_driver.h>

#include <cmath>

// Small quaternion / pose helpers shared by the controller and hand devices.
// Quaternions are OpenVR's (w, x, y, z).
namespace fvr::posemath {

inline vr::DriverPose_t DisconnectedPose()
{
    vr::DriverPose_t p{};
    p.qWorldFromDriverRotation = { 1, 0, 0, 0 };
    p.qDriverFromHeadRotation = { 1, 0, 0, 0 };
    p.qRotation = { 1, 0, 0, 0 };
    p.poseIsValid = false;
    p.deviceIsConnected = false;
    p.result = vr::TrackingResult_Uninitialized;
    return p;
}

// Euler degrees (pitch about X, yaw about Y, roll about Z) -> quaternion; yaw * pitch * roll.
inline vr::HmdQuaternion_t FromEulerDegrees(float pitch, float yaw, float roll)
{
    const float d = 3.14159265f / 360.0f; // degrees -> half-angle radians
    const float cx = std::cos(pitch * d), sx = std::sin(pitch * d);
    const float cy = std::cos(yaw * d), sy = std::sin(yaw * d);
    const float cz = std::cos(roll * d), sz = std::sin(roll * d);
    return {
        cy * cx * cz + sy * sx * sz,
        cy * sx * cz + sy * cx * sz,
        sy * cx * cz - cy * sx * sz,
        cy * cx * sz - sy * sx * cz,
    };
}

inline vr::HmdQuaternion_t Multiply(const vr::HmdQuaternion_t& a, const vr::HmdQuaternion_t& b)
{
    return {
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
    };
}

inline vr::HmdVector3_t Rotate(const vr::HmdQuaternion_t& q, const float v[3])
{
    // v' = v + 2w(u x v) + 2 u x (u x v), u = (x, y, z)
    const double ux = q.x, uy = q.y, uz = q.z, w = q.w;
    const double tx = 2 * (uy * v[2] - uz * v[1]), ty = 2 * (uz * v[0] - ux * v[2]), tz = 2 * (ux * v[1] - uy * v[0]);
    return { { static_cast<float>(v[0] + w * tx + (uy * tz - uz * ty)), static_cast<float>(v[1] + w * ty + (uz * tx - ux * tz)),
        static_cast<float>(v[2] + w * tz + (ux * ty - uy * tx)) } };
}

inline vr::HmdQuaternion_t Conjugate(const vr::HmdQuaternion_t& q) { return { q.w, -q.x, -q.y, -q.z }; }

inline vr::HmdQuaternion_t Normalize(const vr::HmdQuaternion_t& q)
{
    const double n = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
    return n > 0 ? vr::HmdQuaternion_t{ q.w / n, q.x / n, q.y / n, q.z / n } : vr::HmdQuaternion_t{ 1, 0, 0, 0 };
}

} // namespace fvr::posemath
