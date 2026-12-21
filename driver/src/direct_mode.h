#pragma once

#include <fvr_protocol.h>
#include <openvr_driver.h>

#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <vector>

namespace fvr {

class FrameSink;

// SteamVR's "direct mode" display path. SteamVR renders into textures we allocate,
// then hands us every layer of a frame (game, dashboard, overlays) with the exact
// head pose each was rendered at. We blend the layers into one side-by-side image
// and pass it on to the encoder, tagged with the matching headset tracking sample.
class DirectModeCompositor final : public vr::IVRDriverDirectModeComponent
{
public:
    using PoseMatcher = std::function<uint64_t(const vr::HmdMatrix34_t&)>;
    // Waits until the frame's vsync; returns false if the frame came in late and it didn't wait.
    using FramePacer = std::function<bool()>;
    // Fills where each eye's dense area should be centered this frame: left x, left y,
    // right x, right y, as 0..1 of that eye's image (y down). Called once per frame.
    using FoveaSource = std::function<void(float centers[4])>;

    bool Init(FrameSink* sink, uint32_t outputWidth, uint32_t outputHeight);
    void Shutdown();
    void SetPoseMatcher(PoseMatcher matcher) { m_matchPose = std::move(matcher); }
    void SetFramePacer(FramePacer pacer) { m_pace = std::move(pacer); }

    // How each eye's view is packed into the video (see proto::EyeFoveation): a dense
    // area of `size` per axis at `density`, centered each frame where `source` says.
    void SetFoveation(float size, float density, FoveaSource source);
    uint16_t SnapCenter(uint16_t quantized, bool xAxis) const; // lines the headset's pixels up with the video's
    uint16_t SnapSearch(uint16_t quantized, bool xAxis) const; // (SnapCenter's search, without its memory)

    // IVRDriverDirectModeComponent
    void CreateSwapTextureSet(uint32_t pid, const SwapTextureSetDesc_t* desc, SwapTextureSet_t* out) override;
    void DestroySwapTextureSet(vr::SharedTextureHandle_t handle) override;
    void DestroyAllSwapTextureSets(uint32_t pid) override;
    void GetNextSwapTextureSetIndex(vr::SharedTextureHandle_t handles[2], uint32_t (*indices)[2]) override;
    void SubmitLayer(const SubmitLayerPerEye_t (&perEye)[2]) override;
    void Present(vr::SharedTextureHandle_t syncTexture) override;
    void PostPresent(const Throttling_t* throttling) override;

    // Virtual-display path (see VirtualDisplay): SteamVR's compositor already combined the
    // layers, reprojecting when the game was late, into one side-by-side backbuffer. Pack
    // it like a layer and encode it, tagged with the headset sample it was composed for.
    void PresentComposited(vr::SharedTextureHandle_t backbuffer, uint64_t trackingTime);

private:
    struct SwapTexture
    {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
        bool encodeToSrgb = false; // sampled values are linear and must be re-encoded
    };
    struct SwapSet
    {
        uint32_t pid = 0;
        vr::SharedTextureHandle_t handles[3] = {};
    };
    struct Layer
    {
        vr::SharedTextureHandle_t texture[2];
        vr::VRTextureBounds_t bounds[2];
        vr::HmdMatrix34_t pose;
    };

    struct Backbuffer
    {
        SwapTexture tex;
        Microsoft::WRL::ComPtr<IDXGIKeyedMutex> mutex; // if SteamVR shares it with one
    };

    bool CreatePipeline();
    void DrawLayerEye(const SwapTexture& tex, const vr::VRTextureBounds_t& bounds, int eye, bool blend);
    // Shared by both paths (under m_mutex): picks this frame's foveation, takes an encoder
    // slot and binds the packing pipeline to it. Null if the encoder has no free slot.
    ID3D11Texture2D* BeginPacking(int* slot, uint16_t centers[4]);
    void EndPacking();

    FrameSink* m_sink = nullptr;
    ID3D11Device* m_device = nullptr;
    ID3D11DeviceContext* m_context = nullptr;
    uint32_t m_width = 0;
    uint32_t m_height = 0;

    std::mutex m_mutex; // texture sets are created/destroyed from SteamVR threads
    std::map<vr::SharedTextureHandle_t, SwapTexture> m_textures;
    std::vector<SwapSet> m_sets;
    std::vector<Layer> m_layers; // submitted for the current frame
    std::map<vr::SharedTextureHandle_t, Microsoft::WRL::ComPtr<ID3D11Texture2D>> m_syncTextures;
    std::map<vr::SharedTextureHandle_t, Backbuffer> m_backbuffers; // virtual display
    uint64_t m_backbufferBusy = 0; // virtual display: frames skipped, backbuffer still locked

    Microsoft::WRL::ComPtr<ID3D11VertexShader> m_vs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_ps;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_constants;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> m_sampler;
    Microsoft::WRL::ComPtr<ID3D11BlendState> m_opaque;
    Microsoft::WRL::ComPtr<ID3D11BlendState> m_alphaBlend;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> m_raster;
    std::map<ID3D11Texture2D*, Microsoft::WRL::ComPtr<ID3D11RenderTargetView>> m_targets;

    float m_fovSize = 0.5f;
    float m_fovDensity = 1.0f; // 1 = foveation off
    FoveaSource m_foveaSource;
    // SnapCenter's last answers (it tries 181 places, and runs 4 times a frame while SteamVR's frame is held; with the eyes
    // still, or no eye tracking, it's the same answer every frame). Keyed by everything it depends on.
    struct SnapMemo { uint16_t q = 0, out = 0; bool x = false, valid = false; float size = 0, density = 0; };
    mutable SnapMemo m_snapMemo[4];
    mutable int m_snapNext = 0;
    // This frame's packing; identity until SetFoveation is called.
    proto::EyeFoveation m_foveation[2] = { { 0.25f, 0.75f, 0.25f, 0.75f, 0.25f, 0.75f, 0.25f, 0.75f },
        { 0.25f, 0.75f, 0.25f, 0.75f, 0.25f, 0.75f, 0.25f, 0.75f } };

    PoseMatcher m_matchPose;
    FramePacer m_pace;
    uint64_t m_pacedFrames = 0, m_lateFrames = 0; // PostPresent: frames handed over early in the interval
    struct HandoffTiming
    {
        double lockWait = 0, acquire = 0, hold = 0, gap = 0; // worst cases, seconds (under m_mutex)
        double holdSetup = 0, holdDraw = 0, holdEnd = 0;     // the worst hold's parts
        uint32_t longHolds = 0;                              // frames held over kLongHold
        double lastPresent = 0;
    } m_timing;
    uint64_t m_frameCounter = 0;
    uint64_t m_unmatchedFrames = 0;
    bool m_loggedFormats = false;
};

} // namespace fvr
