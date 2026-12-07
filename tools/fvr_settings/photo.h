#pragma once

// The frame gesture: hold up both hands like a camera frame (both grips squeezed, index fingers
// off the triggers, thumbs off the buttons and thumbrests) and an outline shows what's between
// them. Hold still for a moment and it takes a picture of just that part of your view: saved as a
// PNG in Pictures\FragmentsVR and copied to the clipboard, with a shutter click, a flash, a buzz
// in both hands and the photo popping out in front of you for a few seconds.
//
// RunOverlay calls Update every frame with the controllers and the head (as they'll be shown).

#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <openvr.h>

namespace photo {

struct Input
{
    bool valid[2] = {};                    // each controller tracked
    vr::TrackedDeviceIndex_t device[2] = { vr::k_unTrackedDeviceIndexInvalid, vr::k_unTrackedDeviceIndexInvalid };
    vr::HmdMatrix34_t hand[2]{};           // controller poses (room)
    vr::HmdMatrix34_t head{};              // head pose (room)
    float grip[2] = {}, trigger[2] = {};
    unsigned buttons[2] = {};              // proto::Button* bits (touch sensors)
    bool blocked = false;                  // a hand is holding a card or the watch: no frame
};

struct Settings
{
    bool on = false;
    float hold = 0.6f; // seconds of holding still
    bool sound = true, clipboard = true, show = true;
};

std::filesystem::path Folder();                     // Pictures\FragmentsVR
bool CopyFileToClipboard(const std::filesystem::path& file); // a saved photo, as a picture

class Camera
{
public:
    void Set(const Settings& s) { m_set = s; }
    bool Init(ID3D11Device* device, ID3D11DeviceContext* context);
    void Shutdown();
    // Returns true while framing (the outline is up).
    bool Update(const Input& in, double now);
    std::string TakeMessage(); // "photo" once, after a picture
    // Something is up or under way (the loop should run smoothly, not idle).
    bool Busy() const { return m_phase != Phase::Idle || m_finderShown || m_photoShown; }

private:
    struct Rect
    {
        bool ok = false;
        float x0 = 0, x1 = 0, y0 = 0, y1 = 0; // tangents in the head's view (x right, y up)
        float depth = 0;                      // metres ahead, between the hands
        float roll = 0;                       // radians: the frame turned with the hands (x/y are in the turned frame)
    };
    static Rect Frame(const vr::HmdMatrix34_t& view, const vr::HmdMatrix34_t& a, const vr::HmdMatrix34_t& b, float roll);
    void DrawViewfinder(const Rect& r, float progress, float flash);
    void DrawRing(float progress);
    static vr::HmdMatrix34_t CenterPose(const vr::HmdMatrix34_t& head, const Rect& r, float toward, float roll);
    void PlaceOn(vr::VROverlayHandle_t overlay, const vr::HmdMatrix34_t& head, const Rect& r, float toward, float roll, float margin);
    void PlaceOnHead(vr::VROverlayHandle_t overlay, const Rect& r, float toward, float width);
    bool Capture(const Input& in);
    void ShowPhoto(const std::vector<uint32_t>& rgba, int w, int h);

    ID3D11Device* m_device = nullptr;
    ID3D11DeviceContext* m_context = nullptr;
    vr::VROverlayHandle_t m_finder = vr::k_ulOverlayHandleInvalid, m_photo = vr::k_ulOverlayHandleInvalid, m_ring = vr::k_ulOverlayHandleInvalid;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_finderTex, m_photoTex, m_ringTex;
    std::vector<uint32_t> m_pixels, m_ringPixels;
    float m_ringDrawn = -1; // progress the ring texture shows
    bool m_ringShown = false;

    enum class Phase { Idle, Framing, Capturing, Done } m_phase = Phase::Idle;
    double m_since = 0, m_last = 0, m_captureAt = 0, m_flashAt = -100, m_photoAt = -100;
    float m_still = 0;
    float m_steady[2][3] = {}; // hand positions with the jitter smoothed out (in the room)
    float m_was[2][3] = {};
    bool m_finderShown = false, m_photoShown = false;
    float m_fade = 0; // the outline fading in (framing) and out (let go)
    Rect m_rect, m_photoRect;
    vr::HmdMatrix34_t m_photoHead{};
    std::string m_message;
    Settings m_set;
};

} // namespace photo
