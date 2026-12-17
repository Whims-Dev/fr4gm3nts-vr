// FragmentsVR wire protocol, shared verbatim by the PC driver and the Quest app.
// See docs/protocol.md for the flow. All integers and floats are little-endian
// (both ends are x86-64 / ARM64, which already are), structs are tightly packed.
#pragma once

#include <cstdint>

namespace fvr::proto {

inline constexpr uint16_t kVersion = 11; // 2: foveation, 3: controllers + haptics, 4: audio + mic, 5: headset settings, 6: eye + face,
                                          // 7: color + local dimming settings, headset status (battery),
                                          // 8: per-frame foveation centers (follows the eyes),
                                          // 9: stream feedback (auto bitrate),
                                          // 10: StreamConfig::videoFov (the FOV the PC rendered with)
                                          // 11: Hello::appVersionCode/pendingUpdateCode + AppUpdate (the Quest
                                          //     app updates itself from the PC)
//
// Updating the Quest app has to work between ANY two versions (that is the point), so these never
// change from 11 on: the discovery structs, ControlHeader, ControlType::Hello and ::AppUpdate,
// Hello::version (offset 0), Hello::appVersionCode (offset 116), Hello::pendingUpdateCode (120) and
// AppUpdateChunk. A headset whose protocol differs still connects, sends Hello and takes only
// AppUpdate; the PC then closes the connection.

inline constexpr uint16_t kDiscoveryPort = 9943; // UDP: headset broadcasts a probe, PC answers
inline constexpr uint16_t kControlPort = 9944;   // TCP: session setup and control messages
inline constexpr uint16_t kStreamPort = 9945;    // UDP: video PC->headset, tracking headset->PC

inline constexpr uint32_t kMaxVideoPayload = 1400; // keeps each datagram under a 1500-byte MTU

#pragma pack(push, 1)

// ---------------------------------------------------------------- discovery (UDP 9943)

inline constexpr char kProbeMagic[4] = { 'F', 'V', 'R', 'Q' };
inline constexpr char kAnnounceMagic[4] = { 'F', 'V', 'R', 'A' };

struct DiscoveryProbe // headset -> broadcast
{
    char magic[4]; // kProbeMagic
    uint16_t version;
};

struct DiscoveryAnnounce // PC -> headset (unicast reply)
{
    char magic[4]; // kAnnounceMagic
    uint16_t version;
    uint16_t controlPort;
    uint16_t streamPort;
    char hostName[64]; // PC name, null-terminated
};

// ---------------------------------------------------------------- control (TCP 9944)
// Every message: ControlHeader, then `size` bytes of payload.

enum class ControlType : uint16_t
{
    Hello = 1,           // headset -> PC, first message
    StreamConfig = 2,    // PC -> headset, reply to Hello
    RequestKeyframe = 3, // headset -> PC, no payload
    Ping = 4,            // either way
    Pong = 5,            // reply to Ping
    Haptic = 6,          // PC -> headset, HapticPayload
    HeadsetSettings = 7, // PC -> headset, HeadsetSettings: after StreamConfig and whenever changed
    HeadsetStatus = 8,   // headset -> PC, HeadsetStatus: on connect and every ~30 s
    StreamFeedback = 9,  // headset -> PC, StreamFeedback: every ~0.5 s while streaming
    AppUpdate = 10,      // PC -> headset, AppUpdateChunk + bytes: a newer Quest app, in order
    HeadsetPerf = 11,    // headset -> PC, HeadsetPerf: about once a second while connected (older PCs ignore it)
    HeadsetLog = 12,     // headset -> PC, HeadsetLogLine + text: the app's own log lines, for the PC's log (older PCs ignore it)
};

// One line of the headset app's log (what it writes to logcat), followed by the text: UTF-8, no
// terminator, at most kHeadsetLogMaxText bytes. Lines logged while no PC was connected are sent on the
// next connect; after a crash, the last lines before it (flag HeadsetLogPreviousRun).
inline constexpr uint32_t kHeadsetLogMaxText = 480;

enum HeadsetLogFlags : uint8_t
{
    HeadsetLogPreviousRun = 1 << 0, // from the app's last run, which ended in a crash
};

struct HeadsetLogLine
{
    uint8_t level;   // 1 info, 2 warning, 3 error
    uint8_t flags;   // HeadsetLogFlags
    uint16_t reserved;
    uint32_t ageMs;  // how long before sending it was logged (0 = just now; capped)
};

// How hard the headset itself is working (XR_META_performance_metrics + the app's own counters),
// for the settings panel's Overview. Any value < 0 = unknown on this headset.
struct HeadsetPerf
{
    float displayHz;       // the headset's refresh rate
    float appFps;          // frames our app handed the headset per second
    float videoFps;        // decoded video pictures per second
    float appGpuMs;        // our app's GPU time per frame
    float appCpuMs;        // our app's CPU time per frame
    float compositorGpuMs; // the headset compositor's GPU time per frame
    float gpuPercent;      // whole-headset GPU load, 0..100
    float cpuPercent;      // whole-headset CPU load (average core), 0..100
    float decodeMs;        // video: handed to the decoder -> decoded
    float poseAgeMs;       // how old the head pose behind the shown picture is (total latency)
    uint32_t droppedFrames; // frames the compositor had to repeat since the last report
    uint32_t reserved;
};

// The Quest app (an APK) the PC carries, sent in pieces when it is newer than both
// Hello::appVersionCode and Hello::pendingUpdateCode. The headset installs it itself.
inline constexpr uint32_t kAppUpdateChunk = 32 * 1024; // bytes after each AppUpdateChunk (the last is shorter)
inline constexpr uint32_t kAppUpdateMaxSize = 256u * 1024 * 1024;

enum AppUpdateFlags : uint32_t
{
    AppUpdateRequired = 1 << 0, // this PC can't stream to the headset's version: install it right away
};

struct AppUpdateChunk
{
    uint32_t versionCode; // Android versionCode of the APK
    uint32_t totalSize;   // bytes of the whole APK
    uint32_t offset;      // where this piece starts (pieces come in order, from 0)
    uint32_t flags;       // AppUpdateFlags
};

enum class LocalDimming : uint32_t
{
    Auto = 0, // leave it to the headset (don't request anything)
    On = 1,
    Off = 2,
};

// Settings the headset applies itself. The PC owns them (settings panel) and sends the
// current values on connect and on every change; the headset just follows.
struct HeadsetSettings
{
    float sharpening; // 0 = off .. 1 = strong
    // Color, applied to the sRGB-encoded image on the headset. Neutral: 1, 0, 1, 1.
    float gamma;      // > 1 lifts shadows
    float brightness; // added, -0.5 .. 0.5
    float contrast;   // around mid-grey
    float saturation; // 0 = greyscale
    uint32_t localDimming; // LocalDimming (Quest Pro's per-zone backlight)
    uint32_t debugFlags;   // HeadsetDebugFlags
    // The headset compositor's own picture filters: 0 = the headset decides (older PC software), otherwise
    // 1 + mode: 1 off, 2 sharpening only, 3 super sampling + sharpening. Super sampling costs the
    // Quest Pro's GPU enough to tear now and then; the Quest 2 turns dark noise into coloured dots.
    uint32_t compositorFilter;
};

enum HeadsetDebugFlags : uint32_t
{
    DebugShowFovea = 1 << 0, // outline each frame's sharp (dense) area, circle at its center
};

// How the headset records the mic. Carried in HeadsetSettings::debugFlags bits 8-9, so the message keeps its
// size (a headset app refuses a shorter one); apps from before it ignore those bits. 0 = as it always was.
enum class MicMode : uint32_t
{
    VoiceCall = 0, // Android's voice call processing: echo cancelling and whatever else the headset adds
    Speech = 1,    // meant for speech recognition: little or no processing
    Raw = 2,       // as unprocessed as the headset offers
};
inline constexpr uint32_t kMicModeShift = 8;
inline constexpr uint32_t kMicModeMask = 3u << kMicModeShift;

// How the video stream is arriving, for the PC's automatic bitrate.
struct StreamFeedback
{
    uint32_t framesOk;   // complete frames since the last feedback
    uint32_t framesLost; // frames that never arrived whole (Wi-Fi loss)
    float rttMs;         // control-channel round trip, 0 = unknown
    uint32_t flags;      // StreamFeedbackFlags (0 from older apps)
};

enum StreamFeedbackFlags : uint32_t
{
    // Our app isn't showing (the Quest menu, the boundary / floor editor, another app, asleep).
    // The PC stops encoding until it's cleared, then starts again with a keyframe.
    FeedbackInBackground = 1 << 0,
};

// Battery and similar slow-changing headset state.
struct HeadsetStatus
{
    float headsetBattery;       // 0..1, < 0 = unknown
    uint8_t headsetCharging;    // 1 = plugged in
    uint8_t reserved[3];
    float controllerBattery[2]; // 0..1, < 0 = unknown ([0] left, [1] right)
    // The headset's Wi-Fi link (Android WifiManager), 0 = unknown.
    float wifiLinkMbps;
    float wifiFrequencyMhz; // ~2400, ~5000 or ~6000
    float wifiRssiDbm;      // signal strength, e.g. -45 (great) .. -80 (poor)
};

struct ControlHeader
{
    uint16_t type; // ControlType
    uint16_t reserved;
    uint32_t size; // payload bytes following this header
};

// Field of view per eye as OpenXR reports it (XrFovf): angles in radians,
// left/down negative, right/up positive.
struct EyeFov
{
    float angleLeft;
    float angleRight;
    float angleUp;
    float angleDown;
};

// What the headset can do (Hello::caps). An older app sends 0 = unknown: show everything.
enum HeadsetCaps : uint16_t
{
    CapEyeTracking = 1,
    CapFaceTracking = 2,
    CapLocalDimming = 4,
    CapKnown = 0x8000, // set when the app filled the flags in
};

struct Hello
{
    uint16_t version;
    uint16_t caps; // HeadsetCaps
    uint32_t eyeWidth;  // recommended per-eye render size from the headset
    uint32_t eyeHeight;
    float refreshRate;  // Hz the headset display will run at
    EyeFov fov[2];      // [0] left, [1] right
    float ipdMeters;
    char deviceName[64];
    uint32_t appVersionCode;    // the app's Android versionCode (0 = older app that can't update itself)
    uint32_t pendingUpdateCode; // versionCode of an update it already holds, not installed yet (0 = none)
};

enum class Codec : uint32_t
{
    Hevc = 1,
};

// Foveated encoding for one eye, applied separately on each axis. Coordinates are
// 0..1 across the eye: "source" = the eye's real view (as SteamVR rendered it and as
// the headset displays it), "encoded" = position in the transmitted video.
// The source range [srcStart, srcEnd] (around the lens center) is mapped to the
// encoded range [encStart, encEnd]; the edges on either side share what's left.
// Identity (no foveation): src == enc. See FoveateAxis / UnfoveateAxis below.
struct EyeFoveation
{
    float srcStartX, srcEndX, encStartX, encEndX;
    float srcStartY, srcEndY, encStartY, encEndY; // Y runs top (0) to bottom (1)
};

struct StreamConfig
{
    uint32_t width;  // full side-by-side frame (both eyes)
    uint32_t height;
    uint32_t codec;  // Codec
    float fps;
    uint32_t bitrateBps;
    // Resolution per eye the headset should display at after undoing foveation
    // (larger than width/2 x height when foveation is on).
    uint32_t eyeDisplayWidth;
    uint32_t eyeDisplayHeight;
    EyeFoveation foveation[2]; // [0] left, [1] right: at the lens centers (frames without centers)
    // Each video frame carries its own dense-area centers (VideoPacketHeader::foveaCenter);
    // both sides build that frame's foveation with MakeEyeFoveation(center, size, density).
    float foveationSize;    // fraction of each axis kept dense
    float foveationDensity; // 1 = foveation off
    // The field of view the PC rendered this picture with (what SteamVR and the games use, which can
    // be wider than the headset's own). The headset places the picture with this one.
    EyeFov videoFov[2];     // [0] left, [1] right
};

// Source position -> encoded position on one axis.
inline float FoveateAxis(float s, float s0, float s1, float e0, float e1)
{
    if (s < s0)
        return s0 > 0.0f ? s * (e0 / s0) : e0;
    if (s <= s1)
        return e0 + (s - s0) * ((e1 - e0) / (s1 - s0));
    return s1 < 1.0f ? e1 + (s - s1) * ((1.0f - e1) / (1.0f - s1)) : e1;
}

// Encoded position -> source position on one axis (inverse of FoveateAxis).
inline float UnfoveateAxis(float e, float s0, float s1, float e0, float e1)
{
    if (e < e0)
        return e0 > 0.0f ? e * (s0 / e0) : s0;
    if (e <= e1)
        return s0 + (e - e0) * ((s1 - s0) / (e1 - e0));
    return e1 < 1.0f ? s1 + (e - e1) * ((1.0f - s1) / (1.0f - e1)) : s1;
}

// Builds one axis of foveation: `center` is the lens center (0..1), `size` the
// source fraction kept dense, `density` how many times the plain density it gets.
inline void MakeFoveationAxis(float center, float size, float density, float* s0, float* s1, float* e0, float* e1)
{
    if (density <= 1.0f || size <= 0.0f || size >= 1.0f) {
        *s0 = *e0 = 0.25f;
        *s1 = *e1 = 0.75f; // identity
        return;
    }
    float start = center - size * 0.5f;
    if (start < 0.0f) start = 0.0f;
    if (start > 1.0f - size) start = 1.0f - size;
    const float end = start + size;
    float encodedCenter = size * density;
    if (encodedCenter > 0.95f) encodedCenter = 0.95f;
    const float edges = 1.0f - encodedCenter;
    const float outside = start + (1.0f - end);
    *s0 = start;
    *s1 = end;
    *e0 = edges * (start / outside); // edges keep equal density on both sides
    *e1 = *e0 + encodedCenter;
}

// The whole foveation for one eye around a center point (0..1 in the eye's image, y down).
inline EyeFoveation MakeEyeFoveation(float centerX, float centerY, float size, float density)
{
    EyeFoveation f;
    MakeFoveationAxis(centerX, size, density, &f.srcStartX, &f.srcEndX, &f.encStartX, &f.encEndX);
    MakeFoveationAxis(centerY, size, density, &f.srcStartY, &f.srcEndY, &f.encStartY, &f.encEndY);
    return f;
}

// Fovea centers travel as 0..65535. Both sides must use the quantized value, so the PC
// encodes with exactly what the headset will decode with.
inline uint16_t QuantizeCenter(float v)
{
    if (!(v > 0.0f)) return 0;
    if (v >= 1.0f) return 65535;
    return static_cast<uint16_t>(v * 65535.0f + 0.5f);
}
inline float DequantizeCenter(uint16_t q) { return q / 65535.0f; }

// A game asked a controller to vibrate.
struct HapticPayload
{
    uint8_t hand; // 0 left, 1 right
    uint8_t reserved[3];
    float durationSeconds; // 0 = shortest pulse the controller can do
    float frequency;       // Hz, 0 = controller default
    float amplitude;       // 0..1
};

struct PingPayload
{
    uint64_t senderTimeUs; // sender's monotonic clock
};

struct PongPayload
{
    uint64_t echoedTimeUs;   // PingPayload::senderTimeUs, unchanged
    uint64_t responderTimeUs; // responder's monotonic clock when replying
};

// ---------------------------------------------------------------- stream (UDP 9945)
// The PC learns the headset's UDP address from the tracking packets it sends, and
// only accepts them from the IP of the connected control client.

enum class StreamType : uint8_t
{
    Video = 1,    // PC -> headset
    Tracking = 2, // headset -> PC
    Audio = 3,    // PC -> headset: game sound (AudioPacketHeader + samples)
    Mic = 4,      // headset -> PC: microphone (AudioPacketHeader + samples)
    Face = 5,     // headset -> PC: eye gaze + face expressions (FacePacket)
};

enum VideoFlags : uint8_t
{
    VideoFlagKeyframe = 1 << 0,
};

// One fragment of an encoded frame. A frame is complete when all `packetCount`
// fragments with its frameIndex have arrived; payloads concatenate in packetIndex order.
struct VideoPacketHeader
{
    uint8_t type;  // StreamType::Video
    uint8_t flags; // VideoFlags
    uint16_t packetIndex;
    uint16_t packetCount;
    uint16_t reserved;
    uint32_t frameIndex; // increases by 1 per encoded frame sent
    uint32_t frameSize;  // total bytes of the encoded frame
    // TrackingPacket::sampleTimeUs of the newest head pose SteamVR had when it
    // composited this frame (0 = none). The headset looks up the pose it sent with
    // that timestamp and submits the frame at that pose, so its compositor can
    // correct for head motion since then.
    uint64_t trackingTimeUs;
    // Where this frame's dense (sharp) area is centered, per eye: left x, left y, right x,
    // right y, each QuantizeCenter(0..1 of that eye's image, y down). All 0 = use
    // StreamConfig::foveation.
    uint16_t foveaCenter[4];
};

struct Pose
{
    float position[3];    // meters, OpenXR LOCAL_FLOOR / STAGE space (+Y up, -Z forward)
    float orientation[4]; // quaternion x, y, z, w
    float linearVelocity[3];
    float angularVelocity[3];
};

enum TrackingFlags : uint32_t
{
    TrackingHeadValid = 1 << 0,
};

enum ControllerFlags : uint32_t
{
    ControllerActive = 1 << 0,    // the controller is on and tracked by the headset
    ControllerPoseValid = 1 << 1, // pose below is usable this sample
};

// Buttons as a bitmask. On the left controller, X/Y take the A/B bits and the menu
// button is Menu; the right controller's Meta button belongs to the headset's system.
enum ControllerButtons : uint32_t
{
    ButtonAClick = 1 << 0,  // A (right) / X (left)
    ButtonATouch = 1 << 1,
    ButtonBClick = 1 << 2,  // B (right) / Y (left)
    ButtonBTouch = 1 << 3,
    ButtonStickClick = 1 << 4,
    ButtonStickTouch = 1 << 5,
    ButtonTriggerTouch = 1 << 6,
    ButtonMenuClick = 1 << 7, // left controller only
    ButtonThumbrestTouch = 1 << 8,
};

struct ControllerState
{
    uint32_t flags;  // ControllerFlags
    Pose pose;       // grip pose (OpenXR /input/grip/pose), same space as the head
    float trigger;   // 0..1
    float grip;      // 0..1 (squeeze)
    float stickX;    // -1..1, right positive
    float stickY;    // -1..1, up positive
    uint32_t buttons; // ControllerButtons
};

struct TrackingPacket
{
    uint8_t type; // StreamType::Tracking
    uint8_t reserved[3];
    uint32_t flags;           // TrackingFlags
    uint64_t sampleTimeUs;    // headset monotonic clock when the pose was sampled
    uint64_t predictedTimeUs; // headset clock the pose was predicted for (0 = not predicted)
    Pose head;
    ControllerState controllers[2]; // [0] left, [1] right
};

// Uncompressed audio: 16-bit signed little-endian samples, channels interleaved,
// following the header. Stereo game audio is ~1.5 Mbps, so no codec is needed.
// Packets carry 5 ms (stereo) or 10 ms (mono) so each fits in one datagram.
inline constexpr uint32_t kAudioRate = 48000;
inline constexpr uint32_t kMaxAudioBytes = 1024;

struct AudioPacketHeader
{
    uint8_t type;      // StreamType::Audio or StreamType::Mic
    uint8_t channels;  // 1 or 2
    uint16_t frames;   // samples per channel in this packet
    uint32_t sequence; // +1 per packet, to spot losses
    uint32_t sampleRate;
};

// Eye and face tracking (Quest Pro). Sent alongside tracking, at the display rate.
inline constexpr uint32_t kFaceExpressionCount = 70; // XR_FB_face_tracking2's expression set, same order

enum FaceFlags : uint8_t
{
    FaceGazeLeftValid = 1 << 0,
    FaceGazeRightValid = 1 << 1,
    FaceExpressionsValid = 1 << 2,
};

struct FacePacket
{
    uint8_t type;  // StreamType::Face
    uint8_t flags; // FaceFlags
    uint8_t upperFaceConfidence; // 0..255
    uint8_t lowerFaceConfidence; // 0..255
    uint32_t reserved;
    uint64_t sampleTimeUs;
    // Gaze direction of each eye relative to the head, as a quaternion (x, y, z, w) in
    // OpenXR view space (+Y up, -Z forward): rotating (0, 0, -1) gives the look direction.
    float gaze[2][4]; // [0] left, [1] right
    // XrFaceExpression2FB weights, 0..1 encoded as 0..255.
    uint8_t expressions[kFaceExpressionCount];
    uint8_t reserved2[2];
};

#pragma pack(pop)

static_assert(sizeof(DiscoveryProbe) == 6);
static_assert(sizeof(DiscoveryAnnounce) == 74);
static_assert(sizeof(ControlHeader) == 8);
static_assert(sizeof(Hello) == 124);
static_assert(sizeof(AppUpdateChunk) == 16);
static_assert(sizeof(HeadsetPerf) == 48);
static_assert(sizeof(HeadsetLogLine) == 8);
static_assert(sizeof(EyeFoveation) == 32);
static_assert(sizeof(StreamConfig) == 132);
static_assert(sizeof(VideoPacketHeader) == 32);
static_assert(sizeof(Pose) == 52);
static_assert(sizeof(HapticPayload) == 16);
static_assert(sizeof(HeadsetSettings) == 32);
static_assert(sizeof(HeadsetStatus) == 28);
static_assert(sizeof(StreamFeedback) == 16);
static_assert(sizeof(FacePacket) == 120);
static_assert(sizeof(AudioPacketHeader) == 12);
static_assert(sizeof(ControllerState) == 76);
static_assert(sizeof(TrackingPacket) == 228);

} // namespace fvr::proto
