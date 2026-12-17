#pragma once

// The frame gesture: hold up both hands like a camera frame (both grips squeezed, index fingers
// off the triggers, thumbs off the buttons and thumbrests) and an outline shows what's between
// them. Hold still for a moment and it starts recording just that part of your view (the outline
// goes coral, a record light over it): the left trigger stops it and makes a GIF, the right one
// takes a picture instead, letting go of the grips throws the recording away. Either is saved in
// Pictures\FragmentsVR (GIF / PNG) and copied to the clipboard, with a shutter click, a flash, a
// buzz in both hands and the photo (moving, if it's a GIF) popping out in front of you for a few
// seconds.
//
// The popped-out photo can be grabbed (squeeze a grip with the controller at it): it stays while
// held, and let go gently it stays floating where you left it (until thrown, Keep or Delete; one
// that's never grabbed fades after a few seconds as before). Thrown, it flies off and bursts
// into pieces (that just puts it away: the picture is kept). Its top corners have two buttons (point,
// pull the trigger): Keep (top left) puts it away at once, the picture kept; Delete (top right,
// twice) sends the picture to the Recycle Bin and the photo bursts. Between them, a pencil: the photo card
// takes over, to crop it or give it a caption (caption.h).
//
// RunOverlay calls Update every frame with the controllers and the head (as they'll be shown).

#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <openvr.h>

#include "gifrec.h"

namespace photo {

bool TestMirror(const std::filesystem::path& dir); // --test-mirror (see photo.cpp)

struct Input
{
    bool valid[2] = {};                    // each controller tracked
    vr::TrackedDeviceIndex_t device[2] = { vr::k_unTrackedDeviceIndexInvalid, vr::k_unTrackedDeviceIndexInvalid };
    vr::HmdMatrix34_t hand[2]{};           // controller poses (room)
    vr::HmdMatrix34_t head{};              // head pose (room)
    float grip[2] = {}, trigger[2] = {};
    unsigned buttons[2] = {};              // proto::Button* bits (touch sensors)
    bool blocked = false;                  // a hand is holding a card or the watch: no frame
    bool laserOk[2] = {};                  // each controller's laser (its tip: -Z points), for the photo's button
    vr::HmdMatrix34_t laser[2]{};
};

struct Settings
{
    bool on = false;
    float hold = 0.6f; // seconds of holding still
    bool sound = true, clipboard = true, show = true;
    bool gifs = true;          // false: holding still takes a photo
    float gifSeconds = 10;     // the longest GIF
    double gifStep = 0.06;     // seconds between its pictures
    int gifSize = 720;         // its longer side, pixels
    bool gifSmall = true;      // remade smaller when it's over ~10 MB (Discord's free uploads)
};

std::filesystem::path Folder();                     // Pictures\FragmentsVR
bool CopyFileToClipboard(const std::filesystem::path& file); // a saved photo, as a picture (a GIF: as the file, so it keeps moving)
std::string Png(const std::vector<uint32_t>& rgba, int w, int h); // (COM must be up)
std::filesystem::path NewFile(const wchar_t* ext);                // a free name in Folder() (made if it isn't there)
bool RecycleFile(const std::filesystem::path& file);         // to the Recycle Bin (can be brought back)

class Camera
{
public:
    void Set(const Settings& s) { m_set = s; }
    bool Init(ID3D11Device* device, ID3D11DeviceContext* context);
    void Shutdown();
    // Returns true while framing (the outline is up).
    bool Update(const Input& in, double now);
    std::string TakeMessage(); // "photo" once after a picture, "deleted" once after its Delete button
    // Its pencil was pressed: the file, once it's saved (then this says true, once).
    bool TakeEdit(std::filesystem::path* file);
    // Something is up or under way (the loop should run smoothly, not idle).
    bool Busy() const { return m_phase != Phase::Idle || m_finderShown || m_photoShown || m_burstShown; }
    // How much of everything else of ours shows: 1 all of it, 0 none (it fades away once the countdown runs
    // and stays gone through the recording or photo, so only the scene is in the picture).
    float Others() const { float a = m_others; return a * a * (3 - 2 * a); }
    // This hand's trigger is the camera's (recording, until it's let go): nothing else should react to it.
    bool OwnsTrigger(int hand) const { return m_triggerHeld[hand]; }
    bool Holding() const { return m_holder >= 0; } // a hand has the photo (the frame gesture waits)
    // (testing, no SteamVR) Draws a made-up photo's card in each button state and a few frames of
    // the burst as PNGs into `dir` (fvr_settings --test-photo <dir>).
    bool TestRender(const std::filesystem::path& dir);

private:
    struct Rect
    {
        bool ok = false;
        float x0 = 0, x1 = 0, y0 = 0, y1 = 0; // tangents in the head's view (x right, y up)
        float depth = 0;                      // metres ahead, between the hands
        float roll = 0;                       // radians: the frame turned with the hands (x/y are in the turned frame)
    };
    static Rect Frame(const vr::HmdMatrix34_t& view, const vr::HmdMatrix34_t& a, const vr::HmdMatrix34_t& b, float roll);
    void DrawViewfinder(const Rect& r, float progress, float flash, bool recording = false);
    void DrawRing(float progress);
    void DrawRecord(float progress, bool lit); // the record light (the ring's overlay, over the frame)
    static vr::HmdMatrix34_t CenterPose(const vr::HmdMatrix34_t& head, const Rect& r, float toward, float roll);
    void PlaceOn(vr::VROverlayHandle_t overlay, const vr::HmdMatrix34_t& head, const Rect& r, float toward, float roll, float margin);
    void PlaceOnHead(vr::VROverlayHandle_t overlay, const Rect& r, float toward, float width);
    bool Capture(const Input& in);
    void ShowPhoto(const std::vector<uint32_t>& rgba, int w, int h);
    bool StartRecording(double now);
    void UpdateRecording(const Input& in, double now, const Rect& hands);
    void FinishRecording(const Input& in, double now);
    void DropRecording(const char* why);
    gifrec::View RecordView(const Rect& r) const;
    bool ShowFrame(int cs); // the GIF's picture at that time onto the card; true if it changed
    void UpdatePhoto(const Input& in, double now, float dt);
    void StartBurst(const Input& in, double now);
    void FaceBurst(const vr::HmdMatrix34_t& head); // turn it to face the head (keeps its place)
    void DrawBurst(float t);
    void DeleteSaved();
    void DrawCard(int state); // the photo with its buttons; bits: 1 Delete pointed at, 2 Delete armed, 4 Keep pointed at, 8 the pencil pointed at

    ID3D11Device* m_device = nullptr;
    ID3D11DeviceContext* m_context = nullptr;
    vr::VROverlayHandle_t m_finder = vr::k_ulOverlayHandleInvalid, m_photo = vr::k_ulOverlayHandleInvalid, m_ring = vr::k_ulOverlayHandleInvalid,
                          m_burst = vr::k_ulOverlayHandleInvalid;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_finderTex, m_photoTex, m_ringTex, m_burstTex;
    // The photo card as shown: the plain card (m_photoTex) developed and with the buttons layer
    // over it, drawn on the GPU (the photo is ~3 million pixels: too slow on the CPU 30x a second).
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_buttonsTex, m_cardOutTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_photoSrv, m_buttonsSrv;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_cardOutRtv;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> m_composeVs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_composePs;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_composeCb;
    // A GIF on the card: its picture now, drawn over the card's own (the print's shading kept).
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_animTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_animSrv;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> m_animSampler;
    std::shared_ptr<gifrec::Clip> m_anim;             // what the card plays (null: a still photo)
    std::shared_ptr<const gifrec::Frame> m_animFrame; // the one on it
    std::vector<uint32_t> m_animPixels;
    double m_animAt = 0; // when it started playing
    // Recording (Phase::Recording).
    gifrec::Grabber m_grabber;
    std::shared_ptr<gifrec::Clip> m_clip;
    std::vector<uint32_t> m_poster; // its first picture (the card's still, and the burst's pieces)
    double m_recordAt = 0, m_nextGrab = 0, m_triggerHoldAt = 0;
    float m_recordMax = 10; // this recording's longest (seconds)
    double m_recordStep = 0.06;
    int m_recorded = 0;           // pictures so far
    bool m_stopAsked = false;     // the left trigger was pulled
    bool m_recordOutline = false; // the coral outline is drawn
    int m_recordLook = -1;        // the record light as drawn
    // Where the frame's middle has been lately (tangents), and how much further out that puts the outline.
    struct Spot { double t = 0; float x = 0, y = 0; } m_path[64];
    unsigned m_pathAt = 0;
    float m_outlineRoom = 0;
    bool m_triggerHeld[2] = {};
    float m_others = 1;
    float m_photoTime = 0;        // how long the card stays if it's left alone
    bool BuildCompose();
    void ComposeCard(); // m_photoTex + develop + m_buttonsTex -> m_cardOutTex (and hands it to the overlay)
    std::vector<uint32_t> ReadCard(); // m_cardOutTex back (for --test-photo)
    // Where each laser is on the photo: a pointer dot like the cards' (its own small overlay per
    // hand; pink, periwinkle on a button). UpdatePhoto says where; ShowDots shows / hides them.
    vr::VROverlayHandle_t m_dot[2] = { vr::k_ulOverlayHandleInvalid, vr::k_ulOverlayHandleInvalid };
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_dotTex[2]; // [0] plain, [1] on a button
    bool m_dotWanted[2] = {}, m_dotShown[2] = {}, m_dotHot[2] = {};
    int m_dotLook[2] = { -1, -1 };
    vr::HmdMatrix34_t m_dotPose[2]{};
    void MakeDots();
    void ShowDots();
    std::vector<uint32_t> m_pixels, m_ringPixels;
    float m_ringDrawn = -1; // progress the ring texture shows
    bool m_ringShown = false;
    int m_ringMode = 0;       // what the ring overlay shows: 0 nothing, 1 the crosshair, 2 the countdown ring
    float m_ringAlpha = 0;    // fades the countdown ring out (and the crosshair in/out)
    float m_ringHeld = 0;     // the countdown progress kept on screen while it fades out

    enum class Phase { Idle, Framing, Recording, Capturing, Done } m_phase = Phase::Idle;
    double m_since = 0, m_last = 0, m_captureAt = 0, m_flashAt = -100, m_photoAt = -100;
    // SteamVR's mirror images of each eye, held from the start of framing to the picture: SteamVR
    // only keeps them up to date while someone holds them, so asking at the shutter got the image
    // from the last time (black the first time, the previous photo after that).
    ID3D11ShaderResourceView* m_mirror[2] = {};
    double m_mirrorSince = 0;
    void HoldMirror(bool on, double now);
    float m_still = 0;
    float m_moving = 0;     // how long the hands have been moving (framing)
    double m_countFrom = 0; // the countdown may run from here (restarted by moving)
    float m_steady[2][3] = {}; // hand positions with the jitter smoothed out (in the room)
    float m_was[2][3] = {};
    bool m_finderShown = false, m_photoShown = false;
    float m_fade = 0; // the outline fading in (framing) and out (let go)
    Rect m_rect, m_photoRect;
    vr::HmdMatrix34_t m_photoHead{};
    std::string m_message;
    Settings m_set;

    // The popped-out photo, once it can be grabbed: where it is (room), its size, and the picture
    // with its border (for the burst's pieces).
    vr::HmdMatrix34_t m_photoPose{};
    float m_photoW = 0, m_photoH = 0;
    std::vector<uint32_t> m_card, m_cardShown; // the plain card / just its buttons (premultiplied, clear elsewhere)
    int m_cardW = 0, m_cardH = 0;
    int m_buttonState = -1;            // as last drawn (DrawCard)
    // Developing like an instant photo: the picture comes up out of a dark murk over kDevelopTime.
    int m_picX = 0, m_picY = 0, m_picW = 0, m_picH = 0; // the picture inside the card (pixels)
    double m_developAt = 0;            // when it came out
    float m_develop = 1, m_developDrawn = -1; // 0 dark .. 1 done; as last drawn
    float m_buttonX = 0, m_buttonY = 0, m_buttonR = 0; // the Delete button, in the card's pixels
    float m_keepX = 0, m_keepY = 0;                    // the Keep button (same size)
    float m_editX = 0, m_editY = 0;                    // the pencil (same size)
    bool m_keeping = false;            // Keep pressed: shrinking away
    double m_keepAt = 0;
    double m_deleteArmedUntil = 0;
    bool m_triggerReady[2] = {};     // (let go below 30% since the last pull)
    int m_hoverButton[2] = {};       // the photo button each laser was last on (1 Delete, 2 Keep, 3 the pencil)
    double m_hoverAt[2] = { -1, -1 };
    int m_holder = -1;                 // the hand holding it
    vr::HmdMatrix34_t m_grabOffset{};  // hand -> photo while held
    bool m_placed = false;             // grabbed at least once: stays where it was let go
    bool m_gripReady[2] = {};          // the grip was let go since the last squeeze (a fresh squeeze grabs; the frame's own doesn't)
    struct Sample { float p[3]; double t; };
    Sample m_trail[2][12]{};           // recent hand positions, for the throw's speed
    int m_trailAt[2] = {};
    bool m_flying = false;
    bool m_impact = false; // (the last burst was the photo hitting the floor)
    float m_vel[3] = {}, m_spin[3] = {};
    double m_flyStart = 0;
    // The burst: where (room), how big (m), when, and its pieces (in its own plane, metres).
    bool m_burstShown = false;
    vr::HmdMatrix34_t m_burstPose{};
    float m_burstSize = 1.0f;
    float m_burstDist = 1.0f;  // the head's distance from it (the pieces are drawn in perspective from there)
    double m_burstAt = 0;
    // A piece: where (its plane's metres, z toward the head), how fast, and how it tumbles (turning
    // `spin` rad/s about its own `axis`).
    struct Piece { float x, y, z, vx, vy, vz, angle, spin, axis[3]; int u0, v0, u1, v1; };
    struct Spark { float x, y, vx, vy, life, size; uint32_t color; };
    struct Ray { float angle, speed, length, width; uint32_t color; }; // speed lines shooting out
    std::vector<Ray> m_rays;
    std::vector<Piece> m_pieces;
    std::vector<Spark> m_sparks;
    // The comic starburst behind the pieces: three nested layers (coral outside, pale blue, green
    // core) on the same spikes, each inner one the outer star pulled in along every spike by its
    // own amount (so it always sits inside). Spikes have their own lengths and widths; kept as a
    // radius per angle (kStarBins steps round), redrawn a little different a few times a second.
    struct Star { std::vector<float> ang, rad, scale; std::vector<float> table; float r = 0, g = 0, b = 0; };
    Star m_stars[3];
    float m_starSize = 0; // the outer star's full radius (m)
    static void StarTable(Star& st);
    int m_starBoil = -1;
    uint32_t m_starSeed = 1;
    void MakeStar(Star& st, int spikes, uint32_t& seed, float wobble);
    std::vector<float> m_burstAcc; // premultiplied RGBA while drawing
    std::vector<uint32_t> m_burstPixels;
    // The saved file of the photo that's out (the save runs on its own thread): thrown away before
    // it's saved = recycled as soon as it is.
    struct Saved { std::mutex lock; std::filesystem::path file; bool done = false, discard = false; };
    std::shared_ptr<Saved> m_saved, m_clipSaved, m_toEdit; // (the recording's own: the card out meanwhile keeps its file)
};

} // namespace photo
