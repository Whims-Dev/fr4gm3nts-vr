// SteamVR mode (RunOverlay): the state the loop keeps between turns, and its parts. overlay.cpp sets up and runs
// the loop; overlay_input.cpp has the lasers and presses (Pointers). Only those two include this.
#pragma once

#include "panel.h"
#include "moves.h"
#include "desk.h"
#include "photo.h"
#include "alerts.h"

#include <deque>

namespace panel {

// Eye mode: where the pop-up waits, from the headset: centred 23 degrees left (1 m out) and 0.06 m up, 0.35 m
// wide. The opened card (956 of 1000 px) then spans ~13.5-32.5 degrees and the chip (the middle 600 px) ~17-29.
// The Quest Pro shows both eyes only out to ~40.7 degrees (left eye tan 1.40 / 0.86) and is only sharp well inside
// that. History (2026-12-09, user): 0.5 m at 33 degrees was half off screen; 0.375 m at 29 degrees still went
// off screen when it opened and the chip was barely visible, tucked in the corner; keep it out of the middle third.
constexpr float kEyePopSide = -0.391f, kEyePopUp = 0.06f, kEyePopAhead = 0.921f, kEyePopWidth = 0.35f;

// Who's talking in Discord (kCardTalk): the top right of your view (the eye-mode pop-up has the top left), riding the
// headset. Its right edge (the chip, the rows hug it) ~27 degrees right of the middle (0.47 m at 0.92 m; both eyes
// see to ~40.7 degrees); rows start ~6 degrees above eye level. History (2026-12-10, user): -0.34 m on the left was
// too close to the middle; +0.44 (edge at ~30 degrees) put the chip too far into the corner.
constexpr float kTalkSide = 0.37f, kTalkUp = -0.05f, kTalkAhead = 0.92f, kTalkWidth = 0.2f;
// Looking at that list for a second turns it into the Voice card in the same spot (smaller than the one the watch
// opens: ~13 to ~27 degrees right, ~9 above to ~15 below eye level); looking away 1.2 s turns it back.
constexpr float kVoiceLookSide = 0.35f, kVoiceLookUp = -0.05f, kVoiceLookWidth = 0.26f;

// Where the loop's time goes. Says so in the log (at most twice a minute) when the cards redraw late.
class SlowLog
{
public:
    enum Part { Events, Addons, Driver, Cards, Draw, HandOver, Waking, kParts };

    void Init(ID3D11Device* device)
    {
        const D3D11_QUERY_DESC qd{ D3D11_QUERY_EVENT, 0 };
        device->CreateQuery(&qd, m_query.ReleaseAndGetAddressOf());
    }
    void Start() // a new turn of the loop
    {
        const Clock::time_point now = Clock::now();
        if (m_turns++ && Ms(now - m_start) > kSlowTurnMs)
            ++m_slow;
        if (now - m_since > std::chrono::seconds(30)) {
            if (m_slow >= 10 || m_gpuLate >= 10)
                Log("slow: %d of %d turns over %.0f ms, %d of %d pictures over %.0f ms on the GPU (worst %.0f); worst ms: events %.0f, "
                    "add-ons %.0f, driver %.0f, cards %.0f, draw %.0f, hand over %.0f, waking late %.0f",
                    m_slow, m_turns, kSlowTurnMs, m_gpuLate, m_pictures, kSlowGpuMs, m_gpuWorst, m_worst[Events], m_worst[Addons],
                    m_worst[Driver], m_worst[Cards], m_worst[Draw], m_worst[HandOver], m_worst[Waking]);
            m_since = now;
            m_turns = 1, m_slow = m_gpuLate = m_pictures = 0;
            m_gpuWorst = 0;
            std::fill(std::begin(m_worst), std::end(m_worst), 0.0);
        }
        m_start = m_mark = now;
    }
    void Done(Part part) // everything since the last mark was this
    {
        const Clock::time_point now = Clock::now();
        m_worst[part] = std::max(m_worst[part], Ms(now - m_mark));
        m_mark = now;
    }
    void Slept(int askedMs) // since the last mark we slept, asking for this long
    {
        const Clock::time_point now = Clock::now();
        m_worst[Waking] = std::max(m_worst[Waking], Ms(now - m_mark) - askedMs);
        m_mark = now;
    }
    void Drawn(ID3D11DeviceContext* context) // a picture was handed over: when does the GPU finish it?
    {
        if (!m_query || m_waiting)
            return;
        context->End(m_query.Get());
        context->Flush();
        m_drawnAt = Clock::now();
        m_waiting = true;
    }
    void CheckGpu(ID3D11DeviceContext* context) // once a turn (so a time is right to one turn); never waits
    {
        if (!m_waiting || context->GetData(m_query.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_FALSE)
            return;
        m_waiting = false;
        const double ms = Ms(Clock::now() - m_drawnAt);
        ++m_pictures;
        m_gpuLate += ms > kSlowGpuMs;
        m_gpuWorst = std::max(m_gpuWorst, ms);
    }

private:
    using Clock = std::chrono::steady_clock;
    static double Ms(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }
    static constexpr double kSlowTurnMs = 80, kSlowGpuMs = 50; // (a turn asks to sleep up to 50 ms when nothing shows)

    ComPtr<ID3D11Query> m_query;
    bool m_waiting = false;
    Clock::time_point m_start = Clock::now(), m_mark = m_start, m_since = m_start, m_drawnAt;
    int m_turns = 0, m_slow = 0, m_gpuLate = 0, m_pictures = 0;
    double m_gpuWorst = 0, m_worst[kParts] = {};
};

// A controller's laser tip, relative to the controller; false if it can't be found yet.
bool ControllerTip(vr::TrackedDeviceIndex_t device, bool right, vr::HmdMatrix34_t* out);
// How far ahead the frame now being made reaches your eyes, for predicted poses.
float SecondsToPhotons();
// A spot riding the headset (side, up, ahead in meters), turned to face the eyes.
vr::HmdMatrix34_t HeadOffset(float side, float up, float ahead);
// Eye mode: where the pop-up waits, riding the headset.
vr::HmdMatrix34_t EyePopupOffset();
// The photo card's crop frame: what of it the pointer at (u, v) grabs, and that part dragged by (dx, dy).
int CropGrab(const Ui::PhotoView& pv, float u, float v);
caption::Part DragCrop(caption::Part p, int grab, float dx, float dy);

// One of the watch's cards (performance, add-on panels, media, soundboard, files, keyboard, photo, pop-up,
// notifications, ...): its own overlay and texture, above the watch or popped out into the room.
struct CardRuntime
{
    Offscreen texture;
    vr::VROverlayHandle_t overlay = vr::k_ulOverlayHandleInvalid;
    bool shown = false;
    uint64_t version = 1, shownVersion = 0;
    uint64_t watchSeen = 0;   // Now playing: the watch content it last drew
    vr::HmdMatrix34_t popFrom{}; // popping off the watch: where it started (it ends at its pose)
    vr::HmdMatrix34_t returnFrom{}; // flying back to the watch: where it started, and its width
    float returnWidth = 0;
    double takenAt = 0;            // let go by the watch: it shrinks into its button and fades (kTakenTime) as the button flies home
    vr::HmdMatrix34_t takenFrom{}; // ... from where it floated
    float takenWidth = 0;
    float placedTop = -1;     // attached: the watch card top it was placed for
    vr::TrackedDeviceIndex_t placedHand = vr::k_unTrackedDeviceIndexInvalid; // ... and the controller it rides
    uint64_t placedFor = 0;   // ... and the wrist settings version
    bool placedFloating = false, moved = true;
    int holder = -1, scaler = -1; // hands dragging / resizing it
    vr::TrackedDeviceIndex_t holderDevice = vr::k_unTrackedDeviceIndexInvalid; // it rides this controller while held
    bool onHand = false;          // placed relative to that controller right now
    bool wasAway = false;         // this grip has had it away from the watch (bringing it there puts it back)
    // Held where letting go puts it away (2026-12-20, user: "give a little indicator"): a tick on the hand on the way in,
    // and the card eases to 88 % and a little fainter (0.12 s), the start of the shrink it does when let go.
    bool inZone = false;
    double zoneAt = 0;           // when it went in or out (for the ease)
    // Two hands holding: the spot each hand gripped, fixed in that hand's coordinates
    // (where its pointer was on the card), and the card as it was when the second hand
    // gripped. The card moves, turns and scales so both spots stay under their pointers.
    float pin[2][3] = {};
    float pinStart[2][3] = {};
    vr::HmdMatrix34_t twoHandStart{};
    float twoHandStartWidth = 0;
    vr::HmdMatrix34_t grabOffset{};
    // What SteamVR was last told (each Set* is a call into vrserver: sent only on a change).
    float wantAlpha = 1, sentAlpha = -1; // its own, and that times camera.Others()
    int headAs = 0;               // riding the headset as: 0 no, 1 voice, 2 talk, 3 pop-up
    float headWidth = 0;
    vr::HmdMatrix34_t headRel{};
};

// The panel's page called this (kPages).
inline int PageIndex(const char* name)
{
    return static_cast<int>(std::find_if(std::begin(kPages), std::end(kPages), [&](const char* p) { return std::strcmp(p, name) == 0; }) -
                            std::begin(kPages));
}

// SteamVR mode. The members were RunOverlay's locals, kept under the same names (and in the same order, so they
// are torn down in the same order).
class Overlay
{
public:
    bool Init();
    void Run(); // until SteamVR quits (or a panel-only update), then shuts down

private:
    using Clock = std::chrono::steady_clock;

    // One turn of the loop, in order.
    bool PollEvents();
    void StartTurn();
    void PlaySpace();
    void SoundsAndWatch();
    void PlaceWatch();
    void UpdateCards();
    void Pointers(); // overlay_input.cpp
    void ShowAndDraw();

    // While Space drag / rotate moves the room, the loop runs ~250 times a second (not ~64), so
    // the room moves in small even steps instead of judder against the headset's frames.
    bool PlayMoving();
    void SaveWristFile();
    void SubmitHud();
    void PlaceInFront(int card, float side);
    void PlaceUnder(int card, const float (*pose_)[4], float mPerPx, float down, float toward);
    void PlaceBy(int card, int above, float down, float toward);
    void PlaceBelow(int card, int above);
    void OpenFiles(files::Request request, const char* why);

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    SlowLog slow;
    vr::VROverlayHandle_t overlay = vr::k_ulOverlayHandleInvalid, thumbnail = vr::k_ulOverlayHandleInvalid;
    Offscreen panel;
    Ui ui;
    addons::Host addonHost;
    alerts::Store alertStore;
    std::string questUpdateSeen; // the driver's questAppUpdate last looked at (pop-up once per update)
    discord::Client discordVoice;
    playspace::Engine playEngine;
    Clock::time_point lastPlay = Clock::now(), lastBody = lastPlay;
    Offscreen hudTexture;
    vr::VROverlayHandle_t hud = vr::k_ulOverlayHandleInvalid;
    uint64_t hudShownVersion = 0, hudShownWrist = 0, wristPlaced = 0;
    uint64_t panelWristSeen = 0; // the watch settings the panel's texture was last drawn with
    Clock::time_point panelDrawnAt = Clock::now();
    bool hudShown = false;
    std::error_code ec;
    std::filesystem::file_time_type wristFileTime;
    Clock::time_point lastHudPlace = Clock::now() - std::chrono::seconds(10);
    // Grabbing the wrist display (SteamVR menu open): the other hand's grip, from the driver.
    vr::HmdMatrix34_t grabOffset{};
    bool gripWasDown = false;
    // Each hand's laser was on a popped-out card last frame: gripping then moves the card, never
    // the watch (a card just popped out still floats right over the watch).
    bool aimsAtFloatingCard[2] = {};
    const int watchPage = PageIndex("Watch");
    media::Player player;
    sb::Board board;
    photo::Camera camera;
    bool cameraBusy = false;
    yt::Client youtube; // (its threads stop when the overlay ends)
    uint64_t youtubeSeen = 0;
    uint64_t soundsSeen = 0;
    const int audioPage = PageIndex("Audio");
    const int soundboardPage = PageIndex("Soundboard");
    int micGlowStep = -1;
    Clock::time_point micLevelAt = Clock::now();
    // Lyrics (Watch page switch, off by default): its thread only starts once they're wanted.
    lyrics::Fetcher lyricsFetch;
    bool lyricsStarted = false;
    uint64_t lyricsSeen = 0;
    long long mediaTick = -1; // the playing song's second + lyric line last drawn
    uint64_t mediaSeen = 0, watchVersion = 1, hudShownWatch = 0;
    uint64_t watchOnlyBumps = 0; // the watch's own redraws (mic glow, ink): not the Now playing card's
    uint64_t watchMotionBumps = 0; // of those, the ones that only move it (ink, a button lifting, an animation): not the Buttons card's either
    uint64_t sessionStart = 0;   // the watch's "in VR" timer counts from here
    uint64_t clockSecond = 0;    // the second the watch's time was last formatted in
    CardRuntime cardRt[kCardCount];
    WatchMoves moves; // stretching the watch, pulling its buttons off
    desk::Desk desk;  // your PC's windows
    uint64_t deskSeen = 0;
    int deskKeys = -1;                 // the window the keyboard types into
    int voiceHand = -1, voiceRow = -1; // a friend's volume being dragged, by that hand
    Clock::time_point voiceSentAt{};
    perf::Probe probe;
    bool perfWas = false;
    perf::GpuLog gpuLog;
    uint64_t filesSeen = 0; // the Files card's content, as last drawn
    // The Files card's list: the hand that pulled the trigger on it (-1 = none), where, and on
    // which item (-1 = empty space). Let go without moving = press it; move = selection rectangle.
    int filesHand = -1, filesRow = -1;
    ImVec2 filesFrom{};
    bool filesTrigWas[2] = {}, filesStickWas = false;
    uint64_t addonPanelSeen = 0; // add-on panel content, as last drawn
    struct { const addons::Addon* addon = nullptr; std::string id; } slotWas[kPanelSlots]; // to notice a panel opening
    bool addonClosePending[kPanelSlots] = {}; // closed from the watch: tell the add-on once the turn-off has played
    Clock::time_point lastBatteryPoll = Clock::now() - std::chrono::seconds(10);
    float hudAlpha = -1; // faded in while you look at it (lookToShow)
    float hudSent = -1;  // ... times camera.Others(), as SteamVR was told
    bool triggerWasDown[2] = {}, gripWasDownHand[2] = {};
    int keyHeld[2] = { -1, -1 }, keyRepeats[2] = {}; // a keyboard key held down (it repeats)
    // The soundboard card's progress bar or volume bar being dragged (trigger held): by which
    // hand, which bar, and the last value sent (the sound / volume follows a few times a second
    // while dragging, then exactly on release).
    int scrubHand = -1, scrubTarget = -1;
    float scrubSent = -1;
    Clock::time_point scrubSentAt = Clock::now();
    Clock::time_point keyHeldAt = Clock::now();
    Clock::time_point keyHeldAtHand[2] = { keyHeldAt, keyHeldAt };
    uint64_t keysSeen = 0;        // the keyboard, as last drawn
    uint64_t photoThumbsSeen = 0; // the photo card's picture, as last drawn
    bool photoArmedWas = false, photoMessageWas = false;
    // Notifications: the pop-ups waiting their turn (ids, oldest first), the shown one's time left
    // (seconds) and how long you've been looking at it; the store as the list card / watch last drew it.
    std::deque<uint64_t> popQueue;
    float popLeft = 0, popLook = 0;
    // Eye mode (eye tracking): the driver's gaze (head space, from "grips") and when it last came,
    // whether the pop-up showing was placed for the eyes (at the left), how long the eyes have been
    // off it, and per hand whether its trigger / grip was let go while the eyes were on it (only
    // then is it ours: a trigger already held in the game stays the game's).
    float gazeDir[3] = {};
    double gazeAt = -1;
    bool popEyes = false, eyeTrigArmed[2] = {}, eyeGripArmed[2] = {};
    // The Voice card opened by looking at the talking list (riding the headset), and the eyes on it.
    bool voiceByLook = false, voiceTrigArmed[2] = {};
    bool voiceHeadLocked = false; // its overlay rides the headset (opened by a look; kept while its turn-off plays)
    float talkLook = 0, voiceAway = 0;
    // The notification list by eye: how long the eyes have been on it (kEyeOpenSeconds wakes its eye control, so a
    // glance takes nothing from the game) and off it, and the triggers let go while they were on a button.
    bool listAwake = false, listTrigArmed[2] = {};
    float listLook = 0, listAway = 0;
    bool popHead = false; // eye mode with "Follow my head": the pop-up rides the headset (EyePopupOffset)
    float popAway = 0;
    uint64_t alertsSeen = 0;
    uint64_t voiceSeen = 0;
    bool alertsListWas = false;
    struct KeyAim { int key = -1; Clock::time_point at; };
    static constexpr int kKeyTrail = 32; // each hand's recent keyboard keys (~0.3 s at 90 Hz)
    KeyAim keyTrail[2][kKeyTrail] = {};
    int keyTrailAt[2] = {};
    bool blinkWas = false; // the typing caret's blink
    bool captionWanted = false, captionMake = false, captionWas = false; // a photo's caption: start typing it / make it
    bool cropMake = false;
    int cropHand = -1, cropGrab = 0; // dragging the crop frame: which hand, what of it (CropGrab), from where
    ImVec2 cropFrom{};
    caption::Part cropWas;
    // Each controller's laser tip, relative to the controller (see ControllerTip).
    vr::TrackedDeviceIndex_t tipDevice[2] = { vr::k_unTrackedDeviceIndexInvalid, vr::k_unTrackedDeviceIndexInvalid };
    vr::HmdMatrix34_t tipOffset[2] = { { { { 1, 0, 0, 0 }, { 0, 1, 0, -0.01f }, { 0, 0, 1, -0.10f } } },
        { { { 1, 0, 0, 0 }, { 0, 1, 0, -0.01f }, { 0, 0, 1, -0.10f } } } };
    bool tipFound[2] = {};
    Clock::time_point tipTried = Clock::now();
    Clock::time_point pressedAt = Clock::now(), lastFade = pressedAt, cardPressedAt = pressedAt;
    DriverLink link;
    Clock::time_point lastNotice = Clock::now() - std::chrono::seconds(10);
    Clock::time_point last = Clock::now();
    Clock::time_point lastInput = last - std::chrono::seconds(10);
    bool running = true, wasVisible = false, drawnOnce = false;

    // This turn's (StartTurn and on): set fresh every turn.
    bool hadInput = false; // the tab had mouse input
    bool visible = false;  // the dashboard tab shows
    Clock::time_point now;
    bool alertsChanged = false, dashboardOpen = false, adjusting = false;
    // Our driver's controller input (grips, triggers, buttons, driver-space poses, gaze): asked for
    // ONCE per turn and read by the play space, the watch grab and the pointers (each ask is a
    // blocking round trip through vrserver). The gaze comes last: the whole reply is ~280 characters.
    char gripsReply[512] = {};
    vr::HmdMatrix34_t headNow{}; // the head (standing), for "is this card in view"
    bool headNowValid = false;
    bool soundsRedraw = false; // the panel's Audio page / Add sounds browser shows the sounds too
};

} // namespace panel
