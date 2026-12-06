#pragma once

#include "video_encoder.h"

#include <windows.h>

#include <memory>

// Forward declarations so users of this header don't need the NVENC SDK headers.
struct _NV_ENCODE_API_FUNCTION_LIST;

namespace fvr {

// HEVC encoder on NVIDIA's hardware encoder (NVENC).
//
// Tuned for streaming: ultra-low-latency preset, no B-frames, two-frame VBV buffer
// (every frame is roughly the same size), and no automatic keyframes - the receiver
// asks for one when it joins or loses data.
class NvencEncoder final : public VideoEncoder
{
public:
    NvencEncoder();
    ~NvencEncoder() override;
    NvencEncoder(const NvencEncoder&) = delete;
    NvencEncoder& operator=(const NvencEncoder&) = delete;

    const char* Name() const override { return "NVENC"; }
    bool Init(ID3D11Device* device, const EncoderSettings& settings) override;
    void Shutdown() override;
    bool IsReady() const override { return m_encoder != nullptr; }
    const EncoderSettings& Settings() const override { return m_settings; }
    bool RegisterTexture(ID3D11Texture2D* texture) override;
    void SetBitrate(uint32_t bitsPerSecond) override;
    bool Encode(ID3D11Texture2D* texture, uint64_t frameId, bool forceKeyframe, EncodedFrame& out) override;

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
