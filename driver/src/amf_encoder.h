#pragma once

#include "video_encoder.h"

#include <windows.h>

#include <memory>

namespace fvr {

// HEVC encoder on AMD's hardware encoder (VCE/VCN) through AMF, the runtime that ships
// with AMD's display driver (amfrt64.dll).
//
// AMF's encoder wants NV12, so each frame goes through AMF's GPU video converter first
// (RGBA/BGRA -> NV12, BT.709 limited range), then into an ultra-low-latency HEVC encoder
// configured like the NVENC one: no B-frames, CBR with a two-frame VBV, no automatic
// keyframes, headers in front of every IDR, rolling intra refresh.
class AmfEncoder final : public VideoEncoder
{
public:
    AmfEncoder();
    ~AmfEncoder() override;
    AmfEncoder(const AmfEncoder&) = delete;
    AmfEncoder& operator=(const AmfEncoder&) = delete;

    const char* Name() const override { return "AMF"; }
    bool Init(ID3D11Device* device, const EncoderSettings& settings) override;
    void Shutdown() override;
    bool IsReady() const override;
    const EncoderSettings& Settings() const override { return m_settings; }
    bool RegisterTexture(ID3D11Texture2D* texture) override;
    void SetBitrate(uint32_t bitsPerSecond) override;
    bool Encode(ID3D11Texture2D* texture, uint64_t frameId, bool forceKeyframe, EncodedFrame& out) override;

private:
    struct State; // AMF objects (keeps the AMF headers out of this one)
    std::unique_ptr<State> m_state;
    HMODULE m_dll = nullptr;
    EncoderSettings m_settings;
};

} // namespace fvr
