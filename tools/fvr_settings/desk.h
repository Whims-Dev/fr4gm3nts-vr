// Your PC's windows and screens in VR: as many as you like, each on its own overlay, in a curve around you that glides after
// you (or stays where you left it). Point at one to click, scroll and type in it. A bar under the one you point at holds its
// buttons. The picker (kCardWindows, drawn in hud.cpp) and the watch's Windows page turn them on and off.
// Pictures come from Windows.Graphics.Capture on the panel's own D3D device; nothing is captured while it's hidden or behind you.
#pragma once
#include "panel.h"

#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

namespace panel::desk {

// Something on the PC that can be shown: a window, or a whole screen.
struct Source
{
    HWND hwnd = nullptr;
    HMONITOR monitor = nullptr;
    int screen = 0;         // 1..: a screen; 0: a window
    std::string title, app; // "Boss guide", "Firefox"; a screen: "Main screen", "2560 x 1440"
    bool minimized = false;
    uint64_t Key() const { return screen ? reinterpret_cast<uint64_t>(monitor) ^ 0x8000000000000000ull : reinterpret_cast<uint64_t>(hwnd); }
};

// One of the picker's tiles.
struct Entry
{
    Source source;
    ImTextureID picture = 0;
    ImVec2 size{}; // the picture's
};

// The bar's buttons (Desk::barRects).
enum { kBarAdd, kBarLook, kBarTouch, kBarKeys, kBarSmaller, kBarBigger, kBarAway, kBarTargets };
constexpr int kBarW = 1040, kBarH = 150;      // its texture
constexpr int kNoteW = 900;                   // a minimized window's own picture ("Bring it back")

struct Capture; // the WinRT side of one window (desk.cpp)

struct Window
{
    int id = 0;
    Source source;
    bool hidden = false, touch = true;
    float width = 1.0f;         // meters
    vr::HmdMatrix34_t rel{};    // where, seen from the group's middle (you, when it last moved)
    vr::HmdMatrix34_t world{};  // ... in the room now
    Offscreen picture;          // what's on it, with its edge
    ComPtr<ID3D11ShaderResourceView> view;
    int w = 0, h = 0;           // the picture's size
    Offscreen note;             // shown instead while it's minimized
    int noteH = 0;
    bool noteStale = true;

    Window();
    ~Window();
    std::unique_ptr<Capture> capture;
    vr::VROverlayHandle_t overlay = vr::k_ulOverlayHandleInvalid;
    bool shown = false, placed = false, redraw = true;
    float alpha = -1;
    double openedAt = 0, movedAt = 0, frameAt = 0, hiddenAt = 0; // (hiddenAt: hidden then, it fades out: kFadeOut)
    double swappedAt = 0; // minimized or brought back on the PC: the picture changes, so it fades up again (0.25 s)
    vr::HmdMatrix34_t from{};   // flying to its place from here (movedAt)
    ImVec2 dot[2]{};            // each hand's pointer on it (pixels); x < 0: none
    ImTextureID Picture() const { return view ? reinterpret_cast<ImTextureID>(view.Get()) : 0; }
};

class Desk
{
public:
    ~Desk() { Stop(); }
    // `overlays` false: tried out without SteamVR (FVR_SHOT_DESK, --test-desk).
    void Start(ID3D11Device* device, ID3D11DeviceContext* context, bool overlays);
    void Stop();

    // The picker's list, refreshed every few seconds while it's open.
    void WantList(bool wanted);
    const std::vector<Entry>& List() const { return m_list; }
    bool InVr(const Source& s) const;

    const std::vector<std::unique_ptr<Window>>& Windows() const { return m_windows; }
    int Shown() const;
    uint64_t Version() const { return m_version; } // goes up when the picker or the watch's page should be drawn again

    void Toggle(const Source& s, bool touch); // into VR, or put away (nothing closes on the PC)
    void ToggleHidden(int id);
    void BringAll();                          // all of them in front of you again, the hidden ones too
    void HideAll();
    void PutAllAway();

    struct Frame
    {
        float dt = 0.011f;
        bool hand[2] = {};
        vr::TrackedDeviceIndex_t device[2] = { vr::k_unTrackedDeviceIndexInvalid, vr::k_unTrackedDeviceIndexInvalid };
        vr::HmdMatrix34_t pose[2]{}, tip[2]{}; // the controller, and where its laser starts (looking down -Z)
        float trigger[2] = {}, grip[2] = {}, stickY[2] = {};
        bool stickClick[2] = {};
        float other[2] = { 1e9f, 1e9f };       // how far along the laser a card is hit: whatever's nearer gets it
        bool headValid = false;
        vr::HmdMatrix34_t head{};
        float alpha = 1;                       // fading for the viewfinder
        bool blocked = false;                  // the hands are busy with something else (SteamVR's menu)
        bool follow = true;
    };
    struct Result
    {
        bool owns[2] = {};       // that laser is on a window: the cards leave it alone
        unsigned hold[2] = {};   // parts of that controller the game shouldn't see (the driver's "hold" mask)
        bool buzz[2] = {};
        bool picker = false;     // the bar's plus
        int keyboard = -1;       // the bar's keyboard button, for that window
        bool save = false;       // Look / Touch was picked: new windows start that way (`touch`)
        bool touch = true;
    };
    Result Update(const Frame& f);
    bool Busy() const;

    // Types into a window: a key (a VK code) or a character, with the held modifiers. False: it can't have the keyboard.
    struct Mods { bool shift = false, ctrl = false, alt = false, win = false; };
    bool Type(int id, int vk, wchar_t character, const Mods& mods);
    const Window* Find(int id) const;

    // The bar, and the windows that are minimized: drawn with ImGui (hud.cpp) when they changed.
    int BarFor() const { return m_barShown ? m_barWindow : -1; }
    bool BarDirty() const { return m_barShown && m_barVersion != m_barDrawn; }
    int barHover = -1, barPress = -1;
    ImVec2 barCursor[2] = { ImVec2(-1, -1), ImVec2(-1, -1) };
    ImVec4 barRects[kBarTargets]{};
    std::string barMessage; // instead of the app's name, for a moment
    std::vector<Extra> Draws(); // what wants drawing this frame (lists filled in by hud.cpp)
    void Submit();              // ... and has been

    // Tests: what would be sent to Windows goes here instead.
    std::vector<std::string>* dryRun = nullptr;

private:
    struct Aim { int kind = 0, window = -1; float u = 0, v = 0, t = 1e9f; }; // kind 1 a window, 2 the bar
    Window* Get(int id);
    void Remove(size_t index);
    void Hide(Window& w);
    void Show(Window& w);
    void Touched() { ++m_version; }
    void PlaceFree(Window& w);
    void SetAnchor(); // around where you are now
    vr::HmdMatrix34_t Anchor() const;
    void Glide(const Frame& f);
    vr::HmdMatrix34_t BarPose(const Window& w) const;
    Aim AimOf(const Frame& f, int h) const;
    void Hands(const Frame& f, Result& r);
    void PinSpot(const Frame& f, int h, const Window& w);
    void TwoHands(const Frame& f, Window& w);
    void Mouse(const Frame& f, Result& r);
    void PressBar(int button, int h, Result& r);
    void PlaceOverlays(const Frame& f);
    // Windows put away or closed on the PC: their overlays shrink a little and fade out before they go (2026-12-20, user:
    // they just vanished). The Window itself is gone already; its texture is kept alive here until the overlay goes.
    struct Leaving
    {
        vr::VROverlayHandle_t overlay = vr::k_ulOverlayHandleInvalid;
        ComPtr<ID3D11Texture2D> texture;
        float width = 1, alpha = 1;
        double at = 0;
    };
    std::vector<Leaving> m_leaving;
    void FadeLeaving(const Frame& f);
    void PlaceBar(const Frame& f);
    void CaptureFrames(const Frame& f);
    bool Blit(Window& w);
    void Worker();
    void TakeList();

    bool ToScreen(const Window& w, ImVec2 px, POINT& at) const;
    bool OnTop(const Window& w, POINT at) const;
    void Raise(const Window& w);
    void MoveMouse(POINT at);
    void Button(DWORD flag, DWORD data = 0);
    void ReleaseMouse();
    void Say(const std::string& text);

    ComPtr<ID3D11Device> m_device;
    ComPtr<ID3D11DeviceContext> m_context;
    ComPtr<ID3D11VertexShader> m_vs;
    ComPtr<ID3D11PixelShader> m_ps;
    ComPtr<ID3D11Buffer> m_constants;
    ComPtr<ID3D11SamplerState> m_sampler;
    ComPtr<ID3D11RasterizerState> m_raster;
    ComPtr<ID3D11BlendState> m_blend;
    ComPtr<ID3D11DepthStencilState> m_depth;
    bool m_overlays = false, m_started = false;

    std::vector<std::unique_ptr<Window>> m_windows;
    int m_nextId = 1;
    uint64_t m_version = 1;
    double m_checkedAt = 0;

    // The group's middle.
    bool m_anchored = false, m_gliding = false;
    float m_at[3] = {}, m_yaw = 0, m_vel[3] = {}, m_yawVel = 0, m_away = 0;
    double m_usedAt = 0; // last clicked, scrolled or typed in: they hold still for a moment after
    vr::HmdMatrix34_t m_head{};
    bool m_headValid = false;

    // The hands.
    Aim m_aim[2];
    bool m_trigWas[2] = {}, m_gripWas[2] = {}, m_clickWas[2] = {};
    int m_held = -1, m_holder = -1, m_scaler = -1; // a window being carried
    vr::HmdMatrix34_t m_grab{};
    // Both hands on it: each pins the spot its laser was on (in that hand's coordinates), and the window moves, turns
    // and scales so both spots stay under their hands (like the cards; see Hands).
    float m_pin[2][3] = {}, m_pinStart[2][3] = {};
    vr::HmdMatrix34_t m_scaleStart{};
    float m_scaleWidth = 1;

    // The mouse.
    int m_mouseHand = 1;
    int m_down = -1;              // the window a button is held down in
    bool m_dragging = false;
    POINT m_downAt{}, m_mouseAt{ -1, -1 };
    // The laser's spot on a window, steadied (a One Euro filter, per hand): held still it barely moves, so a shaky
    // controller doesn't shake the mouse; moved fast it follows closely. Measured in how far the hand turns, so it's the
    // same on a big window far away as on a small one close by. A half-squeezed trigger steadies it more (squeezing
    // tips the controller just before a click). Steady() in desk.cpp.
    struct Steady { bool on = false; int window = -1; float x = 0, y = 0, dx = 0, dy = 0; };
    Steady m_steady[2];
    void Steady(const Frame& f, int h);
    // Just clicked: for Windows' double-click time the cursor stays on the click while the laser is within 12 px of it,
    // and a second press there lands exactly on it (a double click needs the two within ~4 px; a hand drifts more).
    double m_clickedAt = -100;
    POINT m_clickSpot{ -1, -1 };
    bool NearClick(POINT at) const;
    // A right click that opened an administrator program's menu (the NVIDIA app's tray icon, 2026-12-20): Windows drops
    // every move and click the panel sends while it's open, so the PC's cursor seems stuck. Watched for 1.2 s after each
    // right click (CheckAdminMenu); the spot is remembered so the next right click there is refused with a word instead.
    double m_rightAt = -100;
    POINT m_rightSpot{ -1, -1 };
    bool m_menuSaid = false;
    std::vector<POINT> m_adminSpots;
    void CheckAdminMenu(double now);
    int m_want = 0, m_wantWindow = -1; // a click waiting for its window to come to the front: 1 left, 2 right
    POINT m_wantAt{};
    double m_wantSince = 0, m_raisedAt = 0;
    float m_wheel = 0;

    // The bar.
    Offscreen m_bar;
    vr::VROverlayHandle_t m_barOverlay = vr::k_ulOverlayHandleInvalid;
    int m_barWindow = -1;
    bool m_barShown = false, m_barVisible = false;
    double m_barSeen = 0, m_pressedAt = 0, m_saidAt = -100;
    uint64_t m_barVersion = 1, m_barDrawn = 0;
    float m_barWidth = 0.6f;
    float m_barAlpha = 0;      // it fades in and out (PlaceOverlays), where it last was if its window is gone
    double m_barFadedAt = 0;
    vr::HmdMatrix34_t m_barPose{};
    int m_barPosedFor = -1;          // the window it was last placed under: pointing at another, it glides there (0.16 s)
    vr::HmdMatrix34_t m_barGlideFrom{};
    double m_barGlideAt = 0;
    // Its window closing or put away: the bar goes with it (shrinks toward the window's middle and fades, the same
    // 0.22 s curve), instead of fading where it stood. m_barGone: the window was closed; m_barCenter: its middle.
    bool m_barGone = false;
    double m_barLeaveAt = 0;
    float m_barCenter[3] = {};

    // The list, made on its own thread (a picture of every window takes a moment).
    struct Shot { Source source; int w = 0, h = 0; std::vector<uint32_t> pixels; };
    std::thread m_thread;
    std::mutex m_mutex;
    std::condition_variable m_wake;
    bool m_run = false, m_wanted = false, m_fresh = false;
    std::vector<Shot> m_shots;
    std::vector<Entry> m_list;
    std::vector<ComPtr<ID3D11ShaderResourceView>> m_pictures, m_oldPictures;
};

} // namespace panel::desk

namespace panel {
void RunDeskTest(ID3D11Device* device, ID3D11DeviceContext* context, const std::filesystem::path& file, bool real); // desk_test.cpp
}
