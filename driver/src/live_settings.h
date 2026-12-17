#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace fvr {

// Settings the panel can change while SteamVR runs. The driver is the single source of
// truth: values load from SteamVR's settings (section "driver_fragments", defaults in
// default.vrsettings), changes are clamped, saved back there, and announced to
// whichever part of the driver uses them.
enum class Setting : int
{
    // Audio (live)
    MicGainDb,
    MicMode,         // live (headset): proto::MicMode
    GameVolume,
    MicMuted,        // live: the watch's mic button (sounds from the soundboard still play)
    // Picture
    BitrateMbps,     // live; the maximum when AutoBitrate is on
    AutoBitrate,     // live: lower the bitrate while Wi-Fi is losing frames
    Sharpening,      // live (headset)
    FoveationDensity,    // after SteamVR restart
    FoveationCenterSize, // after SteamVR restart
    SteamVrCompositor,   // after SteamVR restart: present through SteamVR's compositor (reprojection)
    EncoderPreset,       // after SteamVR restart
    ShowPreviewWindow,   // after SteamVR restart
    FollowEyes,          // live: sharp area follows eye tracking
    FollowDistanceDeg,   // live: how far the gaze must move before the sharp area does
    ShowFovea,           // live: draw the sharp area on the headset (debug)
    // Display (live, applied on the headset)
    LocalDimming,        // proto::LocalDimming: 0 auto, 1 on, 2 off
    Gamma,
    Brightness,
    Contrast,
    Saturation,
    CompositorFilter,    // live (headset): 0 off, 1 sharpening only, 2 super sampling + sharpening
    ReadyForOtherHeadsets, // after SteamVR restart: render a view wide enough for every headset model seen
    // Controllers (live): right-hand values, left mirrors
    ControllerOffsetX,
    ControllerOffsetY,
    ControllerOffsetZ,
    ControllerPitch,
    ControllerYaw,
    ControllerRoll,
    FingerCurl, // finger poses for games (skeletal input) from the controllers' touch sensors
    HapticStrength, // vibration amplitude multiplier
    HapticMinMs,    // shortest vibration sent to the headset
    // Face & eyes (live)
    VrchatFaceOsc,
    VrchatOscPort,
    Count
};

struct SettingInfo
{
    Setting id;
    const char* key;   // key in steamvr.vrsettings, section driver_fragments
    const char* group; // panel section
    const char* label;
    const char* unit;
    enum Kind { Float, Int, Bool, Choice } kind; // Choice: index into unit's "A/B/C" options
    float min, max, defaultValue;
    bool live; // false = takes effect after SteamVR restarts
    const char* description;
};

class LiveSettings
{
public:
    using Listener = std::function<void(Setting, float)>;

    void Load();
    float Get(Setting s) const { return m_values[static_cast<int>(s)].load(std::memory_order_relaxed); }

    // Returns "" on success, or an error message.
    std::string Set(const std::string& key, float value);

    // Called after every successful change (on the caller's thread).
    void AddListener(Listener l);

    // Machine-readable description for the settings panel, one setting per line:
    // key|group|label|unit|kind|min|max|value|live|default|description|pending
    // (pending = 1: a restart-only setting changed since SteamVR started)
    std::string Describe() const;

    static const SettingInfo& Info(Setting s);

    // What the connected headset can do (proto::HeadsetCaps; 0 = not known yet: show everything).
    // Settings that need hardware it lacks are left out of Describe().
    void SetHeadsetCaps(uint16_t caps) { m_caps = caps; }
    uint16_t HeadsetCaps() const { return m_caps; }

private:
    bool Visible(Setting s) const;
    std::atomic<uint16_t> m_caps{ 0 };
    std::atomic<float> m_values[static_cast<int>(Setting::Count)] = {};
    float m_startup[static_cast<int>(Setting::Count)] = {}; // as loaded when SteamVR started
    std::mutex m_listenerMutex;
    std::vector<Listener> m_listeners;
};

} // namespace fvr
