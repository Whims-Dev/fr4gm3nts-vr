// What the other hand can do to the watch besides pressing it: stretch it by its corner (small, medium, large), and pull a
// button off it into its card. RunOverlay feeds it the hands and does what it answers.
#pragma once
#include "panel.h"

namespace panel {

// The card a watch button opens, or -1.
constexpr int CardOfButton(int target)
{
    return target == kWatchStats ? kCardStats : target == kWatchSound ? kCardSound : target == kWatchAlerts ? kCardAlerts : target == kWatchVoice ? kCardVoice : target == kWatchWindows ? kCardWindows : -1;
}

class WatchMoves
{
public:
    void Start(ID3D11Device* device, const Ui& ui);

    // This loop's hands and watch. Everything in the room's coordinates, meters.
    struct Frame
    {
        float dt = 0.011f;
        bool watch = false;                // it's shown and tracked
        vr::TrackedDeviceIndex_t wearer = vr::k_unTrackedDeviceIndexInvalid;
        vr::HmdMatrix34_t wearerPose{}, overlay{}; // the wearing hand, the watch's overlay (without any lean)
        float widthM = 0.1f;               // the overlay's width
        bool hand[2] = {};                 // that hand is tracked
        vr::HmdMatrix34_t tip[2]{};        // where its laser starts, looking down -Z
        float trigger[2] = {};
        bool aims[2] = {};                 // its laser crosses the watch's plane, there (pixels)
        float u[2] = {}, v[2] = {};
        bool headValid = false;
        vr::HmdMatrix34_t head{};
    };
    struct Result
    {
        int press = -1;          // a button let go without pulling: press it
        int open = -1;           // a card let go in the room, there
        vr::HmdMatrix34_t openAt{};
        bool buzz[2] = {};
        bool save = false;       // the size changed for good
        bool redraw = false;     // the watch
        bool place = false;      // its overlay: at the settings' spot times `lean`, WatchWidth wide
        vr::HmdMatrix34_t lean{ { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 } } };
    };
    // The trigger was pulled on this watch button: true if it's the corner, or one with a card (pressed once let go).
    bool Grab(Ui& ui, const Frame& f, int hand, int target);
    Result Update(Ui& ui, const Frame& f);
    bool Holds(int hand) const { return m_hand == hand && (m_phase == Held || m_phase == Loose || m_stretching); }
    bool Busy() const { return m_phase != None || m_stretching; }
    // A card brought back to the watch: its button flies from there into its place.
    void TakeBack(Ui& ui, int target, const vr::HmdMatrix34_t& from);

    // Its own overlay for the button in the air: `target` this loop's render target (null: nothing to draw).
    ID3D11RenderTargetView* Target(const Ui& ui) const { return ui.pull.phase ? m_texture.rtv.Get() : nullptr; }
    void Submit(const Ui& ui, float alpha);
    const Offscreen& Texture() const { return m_texture; }
    const float* At() const { return m_at; }
    float Roll() const { return m_phase == Held ? 0 : m_roll; }

private:
    enum Phase { None, Held, Loose, Back };
    void Stretch(Ui& ui, const Frame& f, Result& r);
    void Pull(Ui& ui, const Frame& f, Result& r);
    void Begin(Ui& ui, int target, Phase phase);
    void Place(const Frame& f, float roll);

    Offscreen m_texture;
    vr::VROverlayHandle_t m_overlay = vr::k_ulOverlayHandleInvalid;
    bool m_shown = false;
    int m_hand = -1;

    bool m_stretching = false;
    float m_grabX = 0, m_grabY = 0, m_speed = 0; // where on the corner it was taken (meters), and how fast its size changes
    int m_step = 1;

    Phase m_phase = None;
    int m_target = -1, m_tick = 0;
    double m_since = 0;
    float m_slot[3] = {}, m_from[3] = {}; // the button's place and the hand when it took it, on the watch
    float m_at[3] = {}, m_vel[3] = {}, m_roll = 0, m_rollVel = 0, m_far = 0;
    float m_widthM = 0.1f;
    float m_lean = 0, m_kick = 0; // now; and what's left swinging
    double m_kickAt = 0;
    bool m_bump = false, m_leant = false;
};

} // namespace panel
