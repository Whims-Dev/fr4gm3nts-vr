#pragma once

#include <openvr_driver.h>

#include <cstdint>
#include <string>
#include <vector>

namespace fvr {

inline constexpr const char* kSettingsSection = "driver_fragments";

// SteamVR keys play-space calibration (standing pose, play area) to a "universe" ID that
// tracked devices report. Without one there's no play space: no Room Setup, no space drag
// (OVR Advanced Settings), and tools like SlimeVR can't line their trackers up. All our
// poses live in the Quest's floor-level space, so they share one fixed ID ("FRAG").
inline constexpr uint64_t kUniverseId = 0x46524147ull;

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

    bool showPreviewWindow = false; // debug mirror; costs ~45 MB of VRAM

    // Video encoding (HEVC on NVENC or AMD's AMF, picked by GPU vendor).
    uint32_t bitrateMbps = 100;
    uint32_t encoderPreset = 3; // P1 fastest .. P7 best quality
    std::string encoder = "auto"; // "auto", "nvenc" or "amf" (settings file only, for testing)

    // Foveated encoding: the middle `foveationCenterSize` of each eye (around the lens
    // center, per axis) gets `foveationDensity` times the plain pixel density; edges less.
    bool foveatedEncoding = true;
    float foveationCenterSize = 0.5f;
    float foveationDensity = 1.25f;

    // Where debug recordings (.h265) go. Empty = <project>/recordings next to driver_package.
    std::string recordDir;

    // Last display a headset reported (written by the driver itself):
    // "renderW renderH ipd  L R T B (left eye)  L R T B (right eye)".
    std::string headsetDisplay;
    std::vector<std::string> knownDisplays; // saved display of every headset model seen (same format as headsetDisplay)
    std::string headsetId; // model of the headset used last: "questpro", "quest2", "quest3"... (empty: unknown)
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
    // Kept sane whatever the file says: the encoders divide by the frame rate (0.3 Hz would be 0 fps), and Mbps * 1e6 must
    // fit 32 bits.
    c.refreshRate = c.refreshRate < 30.0f ? 30.0f : c.refreshRate > 240.0f ? 240.0f : c.refreshRate;
    c.bitrateMbps = c.bitrateMbps < 1u ? 1u : c.bitrateMbps > 1000u ? 1000u : c.bitrateMbps;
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

    char encoder[16]{};
    err = vr::VRSettingsError_None;
    s->GetString(kSettingsSection, "encoder", encoder, sizeof(encoder), &err);
    if (err == vr::VRSettingsError_None && encoder[0])
        c.encoder = encoder;

    char display[256]{};
    err = vr::VRSettingsError_None;
    // The display of the headset used last (saved per headset model), else the old single one.
    char last[64]{};
    s->GetString(kSettingsSection, "lastHeadset", last, sizeof(last), &err);
    bool haveDisplay = false;
    if (err == vr::VRSettingsError_None && last[0])
        c.headsetId = last;
    if (err == vr::VRSettingsError_None && last[0]) {
        err = vr::VRSettingsError_None;
        s->GetString(kSettingsSection, (std::string("headsetDisplayV3_") + last).c_str(), display, sizeof(display), &err);
        haveDisplay = err == vr::VRSettingsError_None;
    }
    if (!haveDisplay) {
        err = vr::VRSettingsError_None;
        s->GetString(kSettingsSection, "headsetDisplayV2", display, sizeof(display), &err);
    }
    if (err == vr::VRSettingsError_None)
        c.headsetDisplay = display;

    // With "Ready for your other headsets" on, SteamVR starts with a field of view wide enough
    // for every headset model seen so far, so switching needs no restart; that costs the game
    // extra pixels outside this headset's view. Off (default): only the headset used last (a
    // different one gets the restart bar).
    err = vr::VRSettingsError_None;
    const bool readyForOthers = s->GetBool(kSettingsSection, "readyForOtherHeadsets", &err);
    const bool allHeadsets = (err == vr::VRSettingsError_None && readyForOthers) || !haveDisplay;
    for (const char* id : { "questpro", "quest2", "quest3", "quest3s", "quest", "headset" }) {
        if (!allHeadsets && c.headsetId != id)
            continue;
        char other[256]{};
        err = vr::VRSettingsError_None;
        s->GetString(kSettingsSection, (std::string("headsetDisplayV3_") + id).c_str(), other, sizeof(other), &err);
        if (err == vr::VRSettingsError_None && other[0])
            c.knownDisplays.emplace_back(other);
    }

    // Keep the side-by-side output an even width so each eye gets the same pixels.
    c.outputWidth &= ~1u;
    return c;
}

} // namespace fvr
