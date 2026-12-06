#pragma once

#include <d3d11.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace fvr {

struct EncoderSettings
{
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t fps = 90;
    uint32_t bitrateBps = 100'000'000;
    uint32_t preset = 3; // 1 (fastest) .. 7 (best quality); NVENC P1..P7, mapped onto AMF's presets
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

// A hardware HEVC encoder that reads D3D11 textures directly, so frames never leave the
// GPU before compression. Every implementation produces the same kind of stream:
// ultra-low latency, no B-frames, CBR with a ~2-frame VBV, keyframes only on request
// (with VPS/SPS/PPS in front), a rolling intra refresh, BT.709 limited range, 4:2:0.
class VideoEncoder
{
public:
    virtual ~VideoEncoder() = default;

    virtual const char* Name() const = 0; // "NVENC", "AMF"

    virtual bool Init(ID3D11Device* device, const EncoderSettings& settings) = 0;
    virtual void Shutdown() = 0;
    virtual bool IsReady() const = 0;
    virtual const EncoderSettings& Settings() const = 0;

    // Textures passed to Encode() must be registered once up front.
    // Format must be R8G8B8A8_UNORM or B8G8R8A8_UNORM, size must match the settings.
    virtual bool RegisterTexture(ID3D11Texture2D* texture) = 0;

    // Changes the target bitrate in place (no new keyframe, no restart). Call between frames.
    virtual void SetBitrate(uint32_t bitsPerSecond) = 0;

    // Encodes synchronously; returns false on error. `out` is reused to avoid allocations.
    virtual bool Encode(ID3D11Texture2D* texture, uint64_t frameId, bool forceKeyframe, EncodedFrame& out) = 0;
};

enum class EncoderKind
{
    Nvenc,
    Amf,
};

std::unique_ptr<VideoEncoder> CreateEncoder(EncoderKind kind);

// PCI vendor ids from DXGI_ADAPTER_DESC::VendorId.
constexpr uint32_t kVendorNvidia = 0x10DE;
constexpr uint32_t kVendorAmd = 0x1002;

// Encoders to try for a GPU, best first. `choice` is the "encoder" setting:
// "auto" (by vendor), "nvenc" or "amf" (only that one).
std::vector<EncoderKind> EncodersFor(uint32_t vendorId, const char* choice);

} // namespace fvr
