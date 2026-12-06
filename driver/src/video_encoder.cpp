#include "video_encoder.h"

#include "amf_encoder.h"
#include "nvenc_encoder.h"

#include <cstring>

namespace fvr {

std::unique_ptr<VideoEncoder> CreateEncoder(EncoderKind kind)
{
    switch (kind) {
    case EncoderKind::Amf: return std::make_unique<AmfEncoder>();
    case EncoderKind::Nvenc:
    default: return std::make_unique<NvencEncoder>();
    }
}

std::vector<EncoderKind> EncodersFor(uint32_t vendorId, const char* choice)
{
    if (choice && _stricmp(choice, "nvenc") == 0)
        return { EncoderKind::Nvenc };
    if (choice && _stricmp(choice, "amf") == 0)
        return { EncoderKind::Amf };
    if (vendorId == kVendorAmd)
        return { EncoderKind::Amf };
    if (vendorId == kVendorNvidia)
        return { EncoderKind::Nvenc };
    // Anything else (Intel, unknown): nothing of ours will work, but try both so the log says why.
    return { EncoderKind::Nvenc, EncoderKind::Amf };
}

} // namespace fvr
