#pragma once

#include <openvr_driver.h>

#include <cstdint>
#include <cstdio>
#include <string>

namespace fvr {

inline constexpr const char* kSettingsSection = "driver_fragments";

// Values come from resources/settings/default.vrsettings, and can be overridden
// per-user in Steam/config/steamvr.vrsettings under "driver_fragments".
struct Config
{
    // Per-eye size SteamVR asks games to render at (before its own supersampling), until a
    // headset reports its own. Multiplied by renderScale: the headset's recommended size is
    // its power-saving default, and extra source detail is what foveated encoding preserves.
    uint32_t renderWidth = 1440;
    uint32_t renderHeight = 1584;
    float renderScale = 1.25f;

    // Size of the final side-by-side image SteamVR composites for us. This is
    // what will be encoded and streamed to the headset.
    uint32_t outputWidth = 2880;
    uint32_t outputHeight = 1536;

    float refreshRate = 90.0f;
    float ipdMeters = 0.064f;

    bool showPreviewWindow = true;

    // Video encoding (NVENC HEVC).
    uint32_t bitrateMbps = 100;
    uint32_t encoderPreset = 3; // P1 fastest .. P7 best quality

    // Foveated encoding: the middle `foveationCenterSize` of each eye (around the lens
    // center, per axis) gets `foveationDensity` times the plain pixel density; edges less.
    bool foveatedEncoding = true;
    float foveationCenterSize = 0.5f;
    float foveationDensity = 1.25f;

    // Where debug recordings (.h265) go. Empty = <project>/recordings next to driver_package.
    std::string recordDir;

    // Fine-tuning for where SteamVR's controller model sits relative to the controller,
    // in the right controller's own frame (meters / degrees pitch, yaw, roll); the left
    // controller mirrors it. Settings: "controllerPositionOffset": "x y z",
    // "controllerRotationOffset": "pitch yaw roll".
    float controllerPositionOffset[3] = { 0, 0, 0 };
    float controllerRotationOffset[3] = { 0, 0, 0 };

    // Last display a headset reported (written by the driver itself):
    // "renderW renderH ipd  L R T B (left eye)  L R T B (right eye)".
    std::string headsetDisplay;
};

inline Config LoadConfig()
{
    Config c;
    vr::IVRSettings* s = vr::VRSettings();
    if (!s)
        return c;

    auto readInt = [&](const char* key, uint32_t& out) {
        vr::EVRSettingsError err = vr::VRSettingsError_None;
        int32_t v = s->GetInt32(kSettingsSection, key, &err);
        if (err == vr::VRSettingsError_None && v > 0)
            out = static_cast<uint32_t>(v);
    };
    auto readFloat = [&](const char* key, float& out) {
        vr::EVRSettingsError err = vr::VRSettingsError_None;
        float v = s->GetFloat(kSettingsSection, key, &err);
        if (err == vr::VRSettingsError_None && v > 0.0f)
            out = v;
    };

    readInt("renderWidth", c.renderWidth);
    readInt("renderHeight", c.renderHeight);
    readInt("outputWidth", c.outputWidth);
    readInt("outputHeight", c.outputHeight);
    readFloat("refreshRate", c.refreshRate);
    readFloat("ipdMeters", c.ipdMeters);

    readInt("bitrateMbps", c.bitrateMbps);
    readFloat("renderScale", c.renderScale);
    readFloat("foveationCenterSize", c.foveationCenterSize);
    readFloat("foveationDensity", c.foveationDensity);
    {
        vr::EVRSettingsError e = vr::VRSettingsError_None;
        const bool fov = s->GetBool(kSettingsSection, "foveatedEncoding", &e);
        if (e == vr::VRSettingsError_None)
            c.foveatedEncoding = fov;
    }
    readInt("encoderPreset", c.encoderPreset);
    if (c.encoderPreset > 7)
        c.encoderPreset = 7;

    vr::EVRSettingsError err = vr::VRSettingsError_None;
    bool preview = s->GetBool(kSettingsSection, "showPreviewWindow", &err);
    if (err == vr::VRSettingsError_None)
        c.showPreviewWindow = preview;

    char dir[1024]{};
    err = vr::VRSettingsError_None;
    s->GetString(kSettingsSection, "recordDir", dir, sizeof(dir), &err);
    if (err == vr::VRSettingsError_None)
        c.recordDir = dir;

    auto readTriple = [&](const char* key, float out[3]) {
        char buf[128]{};
        vr::EVRSettingsError e = vr::VRSettingsError_None;
        s->GetString(kSettingsSection, key, buf, sizeof(buf), &e);
        float v[3];
        if (e == vr::VRSettingsError_None && sscanf_s(buf, "%f %f %f", &v[0], &v[1], &v[2]) == 3) {
            out[0] = v[0];
            out[1] = v[1];
            out[2] = v[2];
        }
    };
    readTriple("controllerPositionOffset", c.controllerPositionOffset);
    readTriple("controllerRotationOffset", c.controllerRotationOffset);

    char display[256]{};
    err = vr::VRSettingsError_None;
    s->GetString(kSettingsSection, "headsetDisplayV2", display, sizeof(display), &err);
    if (err == vr::VRSettingsError_None)
        c.headsetDisplay = display;

    // Keep the side-by-side output an even width so each eye gets the same pixels.
    c.outputWidth &= ~1u;
    return c;
}

} // namespace fvr
