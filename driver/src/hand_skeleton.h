#pragma once

#include <openvr_driver.h>

#include <array>
#include <vector>

namespace fvr {

// Finger poses for SteamVR's skeletal input (/input/skeleton/*), so games like VRChat
// can curl an avatar's fingers. The Quest Pro controllers only report touch sensors,
// trigger and grip, so each finger gets a curl amount (0 open .. 1 closed) and the bones
// come from SteamVR's own open-to-fist animation (resources/anims/hand_right_closeanim.glb,
// read from the user's SteamVR install, not shipped with us). Valve only ships the right
// hand; the left is mirrored.
class HandSkeleton
{
public:
    static constexpr int kBones = 31; // OpenVR's hand skeleton
    enum Finger { Thumb, Index, Middle, Ring, Pinky, FingerCount };

    // The shared instance, loaded on first use. Loaded() is false if SteamVR's files
    // couldn't be read; the caller then skips skeletal input.
    static const HandSkeleton& Get();

    bool Loaded() const { return m_loaded; }

    // Bone transforms (parent space) for one hand.
    void Pose(bool left, const float curl[FingerCount], vr::VRBoneTransform_t out[kBones]) const;

private:
    struct Track
    {
        std::vector<float> times;
        std::vector<std::array<float, 4>> values; // xyz (translation) or xyzw (rotation)
    };
    struct Bone
    {
        float t[3] = {};
        float r[4] = { 0, 0, 0, 1 }; // glTF order x, y, z, w
        Track translation, rotation;
        int finger = -1; // which curl drives it; -1 = static (root, wrist)
    };

    bool Load();

    bool m_loaded = false;
    float m_duration = 0.0f;
    std::array<Bone, kBones> m_bones;
};

} // namespace fvr
