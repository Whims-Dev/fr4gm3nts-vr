// Play space tools for the panel: space drag, world rotation, gravity + momentum, floor setting,
// saved spots and the controller bindings that drive them (the Play space page).
//
// SteamVR keeps the play space as one transform, "standing zero pose -> raw tracking" (Z). Moving
// the room is changing Z through IVRChaperoneSetup (working copy + commit), which is what OVR
// Advanced Settings does. Hand movement is read in the RAW tracking universe (it doesn't move when
// Z does, so there is no feedback), controller buttons come from the driver's `grips` debug reply.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace playspace {

// A rigid transform as a 3x4 matrix (same layout as OpenVR's HmdMatrix34_t).
struct Mat
{
    float m[3][4] = { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 } };
};

enum Btn { kStick, kGrip, kTrigger, kAX, kBY, kBtnCount };
enum Hand { kLeft, kRight, kEither };
enum How { kPress, kHold, kDoubleTap };
enum Mod { kNoMod, kModGrip, kModTrigger };
struct Binding
{
    bool set = false;
    int btn = kStick, hand = kRight, how = kHold, mod = kNoMod;
    float time = 0.3f; // seconds, for Hold
};
enum BindId { kBindDrag, kBindSpin, kBindGravity, kBindReset, kBindCount };

struct Settings
{
    bool drag = true;       // space drag on/off
    bool rot = true;        // turn the room while dragging
    bool anyDirection = false; // rotate in every direction, not only left/right
    bool levelFloor = false;   // dragging never changes your height
    bool buzz = true;       // a short buzz when a grab starts
    bool noDash = true;     // ignore the buttons while the SteamVR dashboard is open
    bool keep = false;      // keep the moved play space after SteamVR restarts
    bool gravity = false;
    bool momentum = true;
    int snap = 0;           // 0 smooth, 1 = 15 deg, 2 = 45 deg, 3 = 90 deg
    int gravityPreset = 1;  // 0 moon, 1 earth, 2 sun, 3 custom
    float speed = 1.0f;     // drag multiplier
    float gravityCustom = 20.0f;
    Binding bind[kBindCount];
    Settings()
    {
        bind[kBindDrag] = { true, kStick, kRight, kHold, kNoMod, 0.3f };
        bind[kBindSpin] = { true, kStick, kLeft, kHold, kNoMod, 0.3f };
        bind[kBindGravity] = { true, kAX, kRight, kDoubleTap, kNoMod, 0.3f };
        bind[kBindReset] = { true, kAX, kLeft, kHold, kNoMod, 0.8f };
    }
    float GravityValue() const;
};

// How far the play space is from where SteamVR put it, in the standing frame (metres, degrees).
// Moving the room forward is a negative z (SteamVR's -z is forward).
struct Offset
{
    float x = 0, y = 0, z = 0, yaw = 0, pitch = 0, roll = 0;
    bool Zero() const { return x == 0 && y == 0 && z == 0 && yaw == 0 && pitch == 0 && roll == 0; }
};
struct Spot
{
    std::string name;
    Offset o;
};

struct Input
{
    bool valid = false;
    float grip[2] = {}, trigger[2] = {};
    unsigned buttons[2] = {}; // proto::Button* bits (A/X = 1, B/Y = 4, stick click = 16)
};

struct Frame
{
    Input in;
    bool dashboardOpen = false;
    float dt = 0.011f;
    bool hasHead = false, hasHand[2] = {};
    Mat head, hand[2]; // raw tracking poses
};

class Engine
{
public:
    Settings s;
    std::vector<Spot> spots;
    std::function<void(int hand)> buzz; // a short buzz on that hand (set by the panel)

    // live = talk to SteamVR's chaperone; false = screenshots (pure state).
    void Init(const std::filesystem::path& folder, bool live);
    void Update(const Frame& f);

    Offset Current() const; // from the base play space
    void SetOffset(const Offset& o);
    void ResetOffset();
    void Save() const;

    // "Set floor": rest one controller on the floor, press the trigger on the other.
    enum class Floor { Idle, WaitTrigger, Holding, Done };
    void FloorBegin();
    void FloorCancel();
    Floor FloorState() const { return m_floor; }
    float FloorProgress() const { return m_floorProgress; }
    float FloorMovedCm() const { return m_floorMoved * 100.0f; } // result, for the toast

    // "Listen for a press" in the bindings editor.
    void ListenBegin();
    void ListenCancel() { m_listening = false; }
    bool Listening() const { return m_listening; }
    bool ListenResult(Binding* b); // true once, when something was pressed

    bool Dragging() const { return m_dragging; }
    bool Spinning() const { return m_spinning; }
    bool Airborne() const { return m_lift > 0.001f; }
    // A short message for the toast ("Gravity on", "Play space reset"); returns true once per message.
    bool TakeNotice(std::string* text);
    bool Live() const { return m_live; }
    uint64_t Version() const { return m_version; } // bumped when the offset changes

private:
    struct Track
    {
        bool down = false, active = false, started = false;
        int hand = -1;      // which hand is holding it
        double downAt = 0, lastRelease = -10;
        bool armed = false; // double-tap: the second press is down
    };
    Track Poll(Track& t, const Binding& b, const Frame& f);
    void Apply(); // push m_z to SteamVR (throttled)
    void Notice(const char* text);
    Mat Z0() const { return m_z0; }

    bool m_live = false;
    std::filesystem::path m_ini;
    Mat m_z0, m_z;             // base and current standing zero pose -> raw
    bool m_haveZ = false, m_dirty = false;
    double m_now = 0, m_lastCommit = -10;
    uint64_t m_version = 1;
    Track m_tr[kBindCount];
    bool m_dragging = false, m_spinning = false;
    int m_dragHand = -1;
    bool m_havePrev[2] = {}, m_havePrevRel[2] = {};
    float m_prevHand[2][3] = {}, m_prevRel[2][3] = {};
    bool m_lp[2][kBtnCount] = {};
    bool m_lpInit = false;
    float m_vel[3] = {};      // world velocity in raw metres per second
    float m_lift = 0, m_liftVel = 0;
    float m_snapAcc = 0;
    // floor
    Floor m_floor = Floor::Idle;
    double m_floorAt = 0;
    int m_floorHand = -1;
    float m_floorSum = 0, m_floorMin = 0, m_floorMax = 0;
    int m_floorN = 0;
    float m_floorProgress = 0, m_floorMoved = 0;
    bool m_trigWas[2] = {};
    // listen
    bool m_listening = false, m_listenDone = false;
    Binding m_listenResult;
    unsigned m_listenWas[2] = {};
    float m_listenGrip[2] = {}, m_listenTrig[2] = {};
    std::string m_notice;
    bool m_haveNotice = false;
};

} // namespace playspace
