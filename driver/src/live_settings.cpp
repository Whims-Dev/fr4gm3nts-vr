#include "live_settings.h"

#include "config.h"
#include "log.h"

#include <fvr_protocol.h>
#include <openvr_driver.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace fvr {

namespace {

const SettingInfo kSettings[] = {
    { Setting::MicGainDb, "micGainDb", "Audio", "Microphone gain", "dB", SettingInfo::Float, -20.0f, 30.0f, 0.0f, true,
      "How loud your voice is in VRChat, Discord and other apps. Raise it if people say you are quiet." },
    { Setting::MicMode, "micMode", "Audio", "Microphone mode", "Voice call/Speech/Raw", SettingInfo::Choice, 0.0f, 2.0f, 0.0f, true,
      "How the headset records you. Voice call cancels echo. Try Speech or Raw if you sound thin, like a walkie talkie: people may then hear your game, unless you wear headphones." },
    { Setting::GameVolume, "gameVolume", "Audio", "Game volume", "%", SettingInfo::Int, 0.0f, 200.0f, 100.0f, true,
      "Volume of game sound in the headset, on top of SteamVR's own volume." },
    { Setting::MicMuted, "micMuted", "Audio", "Mute microphone", "", SettingInfo::Bool, 0.0f, 1.0f, 0.0f, true,
      "Nobody hears your voice. The mic button on the watch does the same. Soundboard sounds still play." },

    // 200 Mbps is about the most a Quest Pro decodes at 3264x1728@90 without falling behind.
    { Setting::BitrateMbps, "bitrateMbps", "Picture", "Bitrate", "Mbps", SettingInfo::Int, 30.0f, 200.0f, 150.0f, true,
      "More bits = sharper image in motion. Above ~150 the headset's decoder and Wi-Fi start to struggle. With auto bitrate on, this is the most it uses." },
    { Setting::AutoBitrate, "autoBitrate", "Picture", "Auto bitrate", "", SettingInfo::Bool, 0.0f, 1.0f, 1.0f, true,
      "Drops the bitrate for a moment when Wi-Fi starts losing video, instead of stuttering or showing broken blocks, then climbs back." },
    { Setting::Sharpening, "sharpening", "Picture", "Sharpening", "", SettingInfo::Float, 0.0f, 1.0f, 0.25f, true,
      "Crispness added on the headset, like Steam Link's sharpening. Too high looks grainy." },
    { Setting::FoveationDensity, "foveationDensity", "Picture", "Foveation: center detail", "x", SettingInfo::Float, 1.0f, 2.0f, 1.3f, false,
      "How much extra detail the center of each lens gets compared to the edges." },
    { Setting::FoveationCenterSize, "foveationCenterSize", "Picture", "Foveation: center size", "", SettingInfo::Float, 0.3f, 0.8f, 0.5f, false,
      "How much of the view counts as the sharp center." },
    // Experimental (2026-11-28): presents through SteamVR's compositor (IVRVirtualDisplay).
    // Runs at 90, but head tracking felt shaky / trailing and VRChat drops weren't smoothed;
    // Motion Smoothing still showed as unsupported. Off until that's understood.
    { Setting::SteamVrCompositor, "steamvrCompositor", "Picture", "Smooth over game hiccups (experimental)", "", SettingInfo::Bool, 0.0f, 1.0f, 0.0f, false,
      "Experimental: SteamVR composites every frame and fills in ones a game misses. Head tracking can feel shaky in this mode for now." },
    { Setting::EncoderPreset, "encoderPreset", "Picture", "Encoder quality (1 fastest - 7 best)", "", SettingInfo::Int, 1.0f, 7.0f, 1.0f, false,
      "Higher looks a little better but takes the PC longer per frame (adds latency)." },
    { Setting::ShowPreviewWindow, "showPreviewWindow", "Picture", "PC preview window (uses ~45 MB VRAM)", "", SettingInfo::Bool, 0.0f, 1.0f, 0.0f, false,
      "A desktop window mirroring the stream. Useful for debugging, otherwise wasted VRAM." },
    { Setting::FollowEyes, "followEyes", "Picture", "Sharp area follows your eyes", "", SettingInfo::Bool, 0.0f, 1.0f, 1.0f, true,
      "Uses eye tracking to put the sharpest part of the picture wherever you look. Off: always the lens center." },
    { Setting::FollowDistanceDeg, "followDistanceDeg", "Picture", "Eye follow distance", "deg", SettingInfo::Float, 2.0f, 15.0f, 10.0f, true,
      "How far you look from the sharp area's center before it moves to you. Lower follows sooner but moves more often (costs a little quality each move)." },
    { Setting::ShowFovea, "showFovea", "Picture", "Show the sharp area (debug)", "", SettingInfo::Bool, 0.0f, 1.0f, 0.0f, true,
      "Draws the sharp area's edge in cyan and a magenta circle at its center, right in the headset view." },

    { Setting::LocalDimming, "localDimming", "Display", "Local dimming", "Auto/On/Off", SettingInfo::Choice, 0.0f, 2.0f, 0.0f, true,
      "The headset's zone backlight: deeper blacks, but dark games can get much darker. Auto leaves it to the headset." },
    { Setting::Gamma, "gamma", "Display", "Gamma", "", SettingInfo::Float, 0.5f, 2.0f, 1.0f, true,
      "Above 1 lifts dark areas without washing out bright ones. Good for dark games." },
    { Setting::Brightness, "brightness", "Display", "Brightness", "", SettingInfo::Float, -0.3f, 0.3f, 0.0f, true,
      "Raises or lowers everything evenly." },
    { Setting::Contrast, "contrast", "Display", "Contrast", "", SettingInfo::Float, 0.5f, 1.5f, 1.0f, true,
      "Spreads darks and lights apart (above 1) or closer together (below 1)." },
    { Setting::Saturation, "saturation", "Display", "Saturation", "", SettingInfo::Float, 0.0f, 2.0f, 1.0f, true,
      "Color strength. 0 is black and white, above 1 is more vivid." },

    { Setting::CompositorFilter, "compositorFilter", "Display", "Headset picture filter", "Off/Sharpening/Sharpening + super sampling", SettingInfo::Choice, 0.0f, 2.0f, 1.0f, true,
      "The headset's own filter on top of our picture. Super sampling looks smoothest but can make the Quest Pro show thin tear lines; Off is the plainest. Sharpening only is a good middle." },
    { Setting::ReadyForOtherHeadsets, "readyForOtherHeadsets", "Display", "Ready for your other headsets", "", SettingInfo::Bool, 0.0f, 1.0f, 0.0f, false,
      "Games draw a view wide enough for every Quest you've used here, so switching headsets needs no SteamVR restart. Costs the game extra pixels (about 20% for a Quest Pro + Quest 2). Off: only the headset you used last." },
    { Setting::ControllerOffsetX, "controllerOffsetX", "Controllers", "Offset left/right", "cm", SettingInfo::Float, -5.0f, 5.0f, 0.0f, true,
      "Nudge the controller models sideways (mirrored for the left hand)." },
    { Setting::ControllerOffsetY, "controllerOffsetY", "Controllers", "Offset up/down", "cm", SettingInfo::Float, -5.0f, 5.0f, 0.0f, true,
      "Nudge the controller models up or down." },
    { Setting::ControllerOffsetZ, "controllerOffsetZ", "Controllers", "Offset forward/back", "cm", SettingInfo::Float, -5.0f, 5.0f, 0.0f, true,
      "Nudge the controller models forward or back." },
    { Setting::ControllerPitch, "controllerPitch", "Controllers", "Tilt up/down", "deg", SettingInfo::Float, -30.0f, 30.0f, 0.0f, true,
      "Tilt the controller models up or down." },
    { Setting::ControllerYaw, "controllerYaw", "Controllers", "Turn left/right", "deg", SettingInfo::Float, -30.0f, 30.0f, 0.0f, true,
      "Turn the controller models left or right (mirrored for the left hand)." },
    { Setting::ControllerRoll, "controllerRoll", "Controllers", "Roll", "deg", SettingInfo::Float, -30.0f, 30.0f, 0.0f, true,
      "Roll the controller models (mirrored for the left hand)." },
    { Setting::FingerCurl, "fingerCurl", "Controllers", "Finger tracking", "", SettingInfo::Bool, 0.0f, 1.0f, 1.0f, false,
      "Curls your avatar's fingers as you rest them on the buttons and squeeze (VRChat hand poses)." },
    { Setting::HapticStrength, "hapticStrength", "Controllers", "Vibration strength", "x", SettingInfo::Float, 0.0f, 3.0f, 1.5f, true,
      "How hard games' vibrations feel. 1 is exactly what the game asks for; Quest controllers feel weak at that." },
    { Setting::HapticMinMs, "hapticMinMs", "Controllers", "Shortest vibration", "ms", SettingInfo::Int, 0.0f, 50.0f, 15.0f, true,
      "Games often send pulses too short for the Quest's motors to feel. Each is stretched to at least this long." },

    { Setting::VrchatFaceOsc, "vrchatFaceOsc", "Face & eyes", "Send eye + face tracking to VRChat", "", SettingInfo::Bool, 0.0f, 1.0f, 1.0f, true,
      "Send the headset's eye and face tracking to VRChat. Turn off if BoltOn or VRCFaceTracking already does." },
    { Setting::VrchatOscPort, "vrchatOscPort", "Face & eyes", "VRChat OSC port", "", SettingInfo::Int, 1024.0f, 65535.0f, 9000.0f, true,
      "Where VRChat listens for OSC. 9000 unless you changed it in VRChat." },
};
static_assert(std::size(kSettings) == static_cast<size_t>(Setting::Count));

float ReadStored(const SettingInfo& s)
{
    vr::IVRSettings* st = vr::VRSettings();
    vr::EVRSettingsError err = vr::VRSettingsError_None;
    float v = s.defaultValue;
    switch (s.kind) {
    case SettingInfo::Float: {
        const float f = st->GetFloat(kSettingsSection, s.key, &err);
        if (err == vr::VRSettingsError_None)
            v = f;
        break;
    }
    case SettingInfo::Int:
    case SettingInfo::Choice: {
        const int32_t i = st->GetInt32(kSettingsSection, s.key, &err);
        if (err == vr::VRSettingsError_None)
            v = static_cast<float>(i);
        break;
    }
    case SettingInfo::Bool: {
        const bool b = st->GetBool(kSettingsSection, s.key, &err);
        if (err == vr::VRSettingsError_None)
            v = b ? 1.0f : 0.0f;
        break;
    }
    }
    return std::clamp(v, s.min, s.max);
}

void Store(const SettingInfo& s, float v)
{
    vr::IVRSettings* st = vr::VRSettings();
    vr::EVRSettingsError err = vr::VRSettingsError_None;
    switch (s.kind) {
    case SettingInfo::Float: st->SetFloat(kSettingsSection, s.key, v, &err); break;
    case SettingInfo::Int:
    case SettingInfo::Choice: st->SetInt32(kSettingsSection, s.key, static_cast<int32_t>(std::lround(v)), &err); break;
    case SettingInfo::Bool: st->SetBool(kSettingsSection, s.key, v > 0.5f, &err); break;
    }
    if (err != vr::VRSettingsError_None)
        Log("settings: couldn't save %s (%d)", s.key, err);
}

} // namespace

const SettingInfo& LiveSettings::Info(Setting s)
{
    return kSettings[static_cast<int>(s)];
}

void LiveSettings::Load()
{
    // What the headset used last could do, so the panel is right before it connects.
    vr::EVRSettingsError capsErr = vr::VRSettingsError_None;
    const int32_t lastCaps = vr::VRSettings()->GetInt32(kSettingsSection, "lastHeadsetCaps", &capsErr);
    if (capsErr == vr::VRSettingsError_None)
        m_caps = static_cast<uint16_t>(lastCaps);
    for (const SettingInfo& s : kSettings) {
        m_values[static_cast<int>(s.id)] = ReadStored(s);
        m_startup[static_cast<int>(s.id)] = m_values[static_cast<int>(s.id)];
    }
    // Not chosen yet: the Quest 2's own filters turn dark areas into coloured dots, so it starts with them off.
    {
        vr::IVRSettings* st = vr::VRSettings();
        vr::EVRSettingsError chosenErr = vr::VRSettingsError_None, headsetErr = vr::VRSettingsError_None;
        st->GetInt32(kSettingsSection, "compositorFilter", &chosenErr);
        char headset[64] = {};
        st->GetString(kSettingsSection, "lastHeadset", headset, sizeof headset, &headsetErr);
        if (chosenErr != vr::VRSettingsError_None && headsetErr == vr::VRSettingsError_None && std::strcmp(headset, "quest2") == 0) {
            m_values[static_cast<int>(Setting::CompositorFilter)] = 0.0f;
            m_startup[static_cast<int>(Setting::CompositorFilter)] = 0.0f;
        }
    }
}

void LiveSettings::AddListener(Listener l)
{
    std::lock_guard lock(m_listenerMutex);
    m_listeners.push_back(std::move(l));
}

std::string LiveSettings::Set(const std::string& key, float value)
{
    const SettingInfo* info = nullptr;
    for (const SettingInfo& s : kSettings) {
        if (key == s.key)
            info = &s;
    }
    if (!info)
        return "unknown setting '" + key + "'";
    if (!std::isfinite(value))
        return "not a number";

    float v = std::clamp(value, info->min, info->max);
    if (info->kind == SettingInfo::Int || info->kind == SettingInfo::Choice)
        v = std::round(v);
    if (info->kind == SettingInfo::Bool)
        v = v > 0.5f ? 1.0f : 0.0f;

    m_values[static_cast<int>(info->id)] = v;
    Store(*info, v);

    std::vector<Listener> listeners;
    {
        std::lock_guard lock(m_listenerMutex);
        listeners = m_listeners;
    }
    for (const Listener& l : listeners)
        l(info->id, v);
    return {};
}

bool LiveSettings::Visible(Setting s) const
{
    const uint16_t caps = m_caps;
    if (!(caps & proto::CapKnown))
        return true;
    const bool eyes = caps & proto::CapEyeTracking, face = caps & proto::CapFaceTracking;
    switch (s) {
    case Setting::FollowEyes:
    case Setting::FollowDistanceDeg: return eyes;
    case Setting::VrchatFaceOsc:
    case Setting::VrchatOscPort: return eyes || face;
    case Setting::LocalDimming: return caps & proto::CapLocalDimming;
    default: return true;
    }
}

std::string LiveSettings::Describe() const
{
    std::string out;
    char line[512];
    for (const SettingInfo& s : kSettings) {
        if (!Visible(s.id))
            continue;
        const bool pending = !s.live && Get(s.id) != m_startup[static_cast<int>(s.id)];
        snprintf(line, sizeof(line), "%s|%s|%s|%s|%s|%g|%g|%g|%d|%g|%s|%d\n", s.key, s.group, s.label, s.unit,
            s.kind == SettingInfo::Float ? "float" : s.kind == SettingInfo::Int ? "int" : s.kind == SettingInfo::Bool ? "bool" : "choice",
            s.min, s.max,
            Get(s.id), s.live ? 1 : 0, s.defaultValue, s.description, pending ? 1 : 0);
        out += line;
    }
    return out;
}

} // namespace fvr
