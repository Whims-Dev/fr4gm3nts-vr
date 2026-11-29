#pragma once

#include <d3d11.h>
#include <windows.h>

#include <cstdint>
#include <vector>

// Forward declarations so users of this header don't need the NVENC SDK headers.
struct _NV_ENCODE_API_FUNCTION_LIST;

#include <memory>

namespace fvr {

struct EncoderSettings
{
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t fps = 90;
    uint32_t bitrateBps = 100'000'000;
    uint32_t preset = 3; // NVENC P1 (fastest) .. P7 (best quality)
};

struct EncodedFrame
{
    std::vector<uint8_t> data; // HEVC Annex-B access unit (start-code delimited NAL units)
    bool isKeyframe = false;
    uint64_t frameId = 0;
    uint32_t averageQp = 0;
    uint64_t trackingTimeUs = 0; // headset pose timestamp this frame was rendered from (set by FrameSink)
    uint16_t foveaCenter[4] = {}; // proto::VideoPacketHeader::foveaCenter, as this frame was packed
};

// HEVC encoder on NVIDIA's hardware encoder (NVENC), reading D3D11 textures directly
// so frames never leave the GPU before compression.
//
// Tuned for streaming: ultra-low-latency preset, no B-frames, one-frame VBV buffer
// (every frame is roughly the same size), and no automatic keyframes - the receiver
// asks for one when it joins or loses data.
class NvencEncoder
{
public:
    NvencEncoder();
    ~NvencEncoder();
    NvencEncoder(const NvencEncoder&) = delete;
    NvencEncoder& operator=(const NvencEncoder&) = delete;

    bool Init(ID3D11Device* device, const EncoderSettings& settings);
    void Shutdown();
    bool IsReady() const { return m_encoder != nullptr; }
    const EncoderSettings& Settings() const { return m_settings; }

    // Textures passed to Encode() must be registered once up front.
    // Format must be R8G8B8A8_UNORM or B8G8R8A8_UNORM, size must match the settings.
    bool RegisterTexture(ID3D11Texture2D* texture);

    // Changes the target bitrate in place (no new keyframe, no restart). Call between frames.
    void SetBitrate(uint32_t bitsPerSecond);

    // Encodes synchronously; returns false on error. `out` is reused to avoid allocations.
    bool Encode(ID3D11Texture2D* texture, uint64_t frameId, bool forceKeyframe, EncodedFrame& out);

private:
    struct Registered
    {
        ID3D11Texture2D* texture;
        void* handle;
        uint32_t bufferFormat; // NV_ENC_BUFFER_FORMAT
    };

    bool LoadLibraryAndApi();
    const char* LastError() const;

    struct SessionParams; // NVENC init + config, kept for reconfiguring
    std::unique_ptr<SessionParams> m_params;

    HMODULE m_dll = nullptr;
    _NV_ENCODE_API_FUNCTION_LIST* m_api = nullptr;
    void* m_encoder = nullptr;
    void* m_bitstream = nullptr;
    void* m_doneEvent = nullptr; // async mode: signaled when a frame is encoded (HANDLE)
    EncoderSettings m_settings;
    std::vector<Registered> m_registered;
};

} // namespace fvr
