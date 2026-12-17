#include "amf_encoder.h"

#include "log.h"

#include <core/Factory.h>
#include <components/VideoConverter.h>
#include <components/VideoEncoderHEVC.h>

#include <algorithm>

namespace fvr {

struct AmfEncoder::State
{
    amf::AMFFactory* factory = nullptr; // owned by the runtime, never released
    amf::AMFContextPtr context;
    amf::AMFComponentPtr converter; // RGBA/BGRA -> NV12
    amf::AMFComponentPtr encoder;
    amf::AMF_SURFACE_FORMAT inputFormat = amf::AMF_SURFACE_UNKNOWN; // set by the first registered texture
    bool converterReady = false;

    struct Registered
    {
        ID3D11Texture2D* texture;
        amf::AMFSurfacePtr surface; // wraps the texture; no copy
    };
    std::vector<Registered> registered;
};

namespace {

// Our 1..7 quality scale (NVENC's P1..P7) onto AMF's three presets.
// 1-3 = speed (AMF's ultra-low-latency default), 4-5 = balanced, 6-7 = quality.
amf_int64 QualityPreset(uint32_t preset)
{
    if (preset <= 3)
        return AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_SPEED;
    if (preset <= 5)
        return AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_BALANCED;
    return AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_QUALITY;
}

const char* PresetName(amf_int64 p)
{
    switch (p) {
    case AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_SPEED: return "speed";
    case AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_BALANCED: return "balanced";
    default: return "quality";
    }
}

void VersionText(amf_uint64 v, char* buf, size_t size)
{
    snprintf(buf, size, "%u.%u.%u.%u", static_cast<unsigned>(AMF_GET_MAJOR_VERSION(v)),
        static_cast<unsigned>(AMF_GET_MINOR_VERSION(v)), static_cast<unsigned>(AMF_GET_SUBMINOR_VERSION(v)),
        static_cast<unsigned>(AMF_GET_BUILD_VERSION(v)));
}

// Sets a property, logs if the runtime refused it. Returns true on success.
template <typename T>
bool Set(amf::AMFPropertyStorage* obj, const wchar_t* name, const T& value, bool required)
{
    const AMF_RESULT r = obj->SetProperty(name, value);
    if (r != AMF_OK) {
        char n[96]{};
        WideCharToMultiByte(CP_UTF8, 0, name, -1, n, sizeof(n) - 1, nullptr, nullptr);
        Log("AMF: %s property %s not accepted (%d)", required ? "required" : "optional", n, static_cast<int>(r));
    }
    return r == AMF_OK;
}

// Waits for the next output of a component (encode is ~one frame, so 500 ms means stuck).
AMF_RESULT QueryOutputBlocking(amf::AMFComponent* c, amf::AMFDataPtr& out)
{
    const ULONGLONG deadline = GetTickCount64() + 500;
    for (;;) {
        amf::AMFData* data = nullptr;
        const AMF_RESULT r = c->QueryOutput(&data);
        if (r == AMF_OK && data) {
            out.Attach(data);
            return AMF_OK;
        }
        if (r != AMF_OK && r != AMF_REPEAT && r != AMF_NEED_MORE_INPUT)
            return r;
        if (GetTickCount64() > deadline)
            return AMF_FAIL;
        SwitchToThread(); // no busy core: usually done within a few milliseconds
    }
}

} // namespace

AmfEncoder::AmfEncoder() = default;

AmfEncoder::~AmfEncoder()
{
    Shutdown();
}

bool AmfEncoder::IsReady() const
{
    return m_state && m_state->encoder;
}

bool AmfEncoder::Init(ID3D11Device* device, const EncoderSettings& settings)
{
    Shutdown();
    m_settings = settings;

    // Ships with AMD's display driver; load only from System32.
    m_dll = LoadLibraryExW(AMF_DLL_NAME, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!m_dll) {
        Log("AMF: amfrt64.dll not found (is this an AMD GPU with current drivers?)");
        return false;
    }
    auto queryVersion = reinterpret_cast<AMFQueryVersion_Fn>(GetProcAddress(m_dll, AMF_QUERY_VERSION_FUNCTION_NAME));
    auto init = reinterpret_cast<AMFInit_Fn>(GetProcAddress(m_dll, AMF_INIT_FUNCTION_NAME));
    if (!queryVersion || !init) {
        Log("AMF: entry points missing from amfrt64.dll");
        Shutdown();
        return false;
    }
    amf_uint64 runtimeVersion = 0;
    queryVersion(&runtimeVersion);
    char rt[32], sdk[32];
    VersionText(runtimeVersion, rt, sizeof(rt));
    VersionText(AMF_FULL_VERSION, sdk, sizeof(sdk));

    m_state = std::make_unique<State>();
    // Ask for the older of the two: an older driver still works, newer-only properties
    // are then refused one by one (logged) rather than the whole runtime.
    if (init(std::min<amf_uint64>(runtimeVersion, AMF_FULL_VERSION), &m_state->factory) != AMF_OK || !m_state->factory) {
        Log("AMF: AMFInit failed (runtime %s, built against %s)", rt, sdk);
        Shutdown();
        return false;
    }

    AMF_RESULT r = m_state->factory->CreateContext(&m_state->context);
    if (r == AMF_OK)
        r = m_state->context->InitDX11(device, amf::AMF_DX11_0);
    if (r != AMF_OK) {
        Log("AMF: D3D11 context failed (%d)", static_cast<int>(r));
        Shutdown();
        return false;
    }

    // Converter: initialized on the first RegisterTexture (that's where the input format is known).
    r = m_state->factory->CreateComponent(m_state->context, AMFVideoConverter, &m_state->converter);
    if (r != AMF_OK) {
        Log("AMF: video converter unavailable (%d)", static_cast<int>(r));
        Shutdown();
        return false;
    }

    r = m_state->factory->CreateComponent(m_state->context, AMFVideoEncoder_HEVC, &m_state->encoder);
    if (r != AMF_OK) {
        Log("AMF: HEVC encoder unavailable (%d) - this AMD GPU may not encode HEVC", static_cast<int>(r));
        Shutdown();
        return false;
    }
    amf::AMFComponent* enc = m_state->encoder;

    // Usage first: it resets every other property to that usage's defaults.
    bool ok = Set(enc, AMF_VIDEO_ENCODER_HEVC_USAGE, amf_int64(AMF_VIDEO_ENCODER_HEVC_USAGE_ULTRA_LOW_LATENCY), true);
    ok = ok && Set(enc, AMF_VIDEO_ENCODER_HEVC_PROFILE, amf_int64(AMF_VIDEO_ENCODER_HEVC_PROFILE_MAIN), true);
    ok = ok && Set(enc, AMF_VIDEO_ENCODER_HEVC_TIER, amf_int64(AMF_VIDEO_ENCODER_HEVC_TIER_MAIN), true);
    const amf_int64 preset = QualityPreset(settings.preset);
    ok = ok && Set(enc, AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET, preset, true);
    ok = ok && Set(enc, AMF_VIDEO_ENCODER_HEVC_FRAMESIZE, ::AMFConstructSize(static_cast<amf_int32>(settings.width), static_cast<amf_int32>(settings.height)), true);
    ok = ok && Set(enc, AMF_VIDEO_ENCODER_HEVC_FRAMERATE, ::AMFConstructRate(settings.fps, 1), true);
    if (!ok) {
        Shutdown();
        return false;
    }
    Set(enc, AMF_VIDEO_ENCODER_HEVC_LOWLATENCY_MODE, true, false);
    Set(enc, AMF_VIDEO_ENCODER_HEVC_MAX_NUM_REFRAMES, amf_int64(1), false);

    // Keyframes only when the receiver asks (one IDR at the start, then never on its own),
    // with VPS/SPS/PPS in front of each so a receiver can join at any keyframe.
    Set(enc, AMF_VIDEO_ENCODER_HEVC_GOP_SIZE, amf_int64(0), true);
    Set(enc, AMF_VIDEO_ENCODER_HEVC_NUM_GOPS_PER_IDR, amf_int64(0), true);
    Set(enc, AMF_VIDEO_ENCODER_HEVC_HEADER_INSERTION_MODE, amf_int64(AMF_VIDEO_ENCODER_HEVC_HEADER_INSERTION_MODE_IDR_ALIGNED), true);

    // Rolling intra refresh: P-frame-only video never fully refreshes otherwise, and small
    // errors accumulate (see the NVENC encoder). Sweep the picture over a third of a second.
    const amf_int64 ctbs = static_cast<amf_int64>((settings.width + 63) / 64) * ((settings.height + 63) / 64);
    const amf_int64 refreshFrames = std::max<amf_int64>(1, settings.fps / 3);
    Set(enc, AMF_VIDEO_ENCODER_HEVC_INTRA_REFRESH_NUM_CTBS_PER_SLOT, (ctbs + refreshFrames - 1) / refreshFrames, false);

    // CBR with two frames of VBV (one starves slowly-changing dark areas; see NVENC).
    Set(enc, AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD, amf_int64(AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_CBR), true);
    Set(enc, AMF_VIDEO_ENCODER_HEVC_TARGET_BITRATE, amf_int64(settings.bitrateBps), true);
    Set(enc, AMF_VIDEO_ENCODER_HEVC_PEAK_BITRATE, amf_int64(settings.bitrateBps), true);
    Set(enc, AMF_VIDEO_ENCODER_HEVC_VBV_BUFFER_SIZE, amf_int64(2ull * settings.bitrateBps / settings.fps), true);
    Set(enc, AMF_VIDEO_ENCODER_HEVC_INITIAL_VBV_BUFFER_FULLNESS, amf_int64(64), false);
    Set(enc, AMF_VIDEO_ENCODER_HEVC_FILLER_DATA_ENABLE, false, false); // don't pad frames on the network
    Set(enc, AMF_VIDEO_ENCODER_HEVC_ENABLE_VBAQ, true, false);         // spend bits where the eye notices

    // Tag the stream like NVENC does: BT.709 primaries/matrix, sRGB transfer, limited range.
    Set(enc, AMF_VIDEO_ENCODER_HEVC_INPUT_COLOR_PROFILE, amf_int64(AMF_VIDEO_CONVERTER_COLOR_PROFILE_709), false);
    Set(enc, AMF_VIDEO_ENCODER_HEVC_OUTPUT_COLOR_PROFILE, amf_int64(AMF_VIDEO_CONVERTER_COLOR_PROFILE_709), false);
    Set(enc, AMF_VIDEO_ENCODER_HEVC_OUTPUT_COLOR_PRIMARIES, amf_int64(AMF_COLOR_PRIMARIES_BT709), false);
    Set(enc, AMF_VIDEO_ENCODER_HEVC_OUTPUT_TRANSFER_CHARACTERISTIC, amf_int64(AMF_COLOR_TRANSFER_CHARACTERISTIC_IEC61966_2_1), false);
    Set(enc, AMF_VIDEO_ENCODER_HEVC_OUTPUT_FULL_RANGE_COLOR, false, false);

    // Block inside QueryOutput until the frame is done instead of polling (newer drivers).
    Set(enc, AMF_VIDEO_ENCODER_HEVC_QUERY_TIMEOUT, amf_int64(500), false);

    r = enc->Init(amf::AMF_SURFACE_NV12, static_cast<amf_int32>(settings.width), static_cast<amf_int32>(settings.height));
    if (r != AMF_OK) {
        Log("AMF: HEVC encoder init failed (%d) for %ux%u @ %u fps", static_cast<int>(r), settings.width,
            settings.height, settings.fps);
        Shutdown();
        return false;
    }

    Log("AMF: HEVC %ux%u @ %u fps, %.0f Mbps CBR, preset %s (setting %u), ultra-low-latency, runtime %s",
        settings.width, settings.height, settings.fps, settings.bitrateBps / 1e6, PresetName(preset),
        settings.preset, rt);
    return true;
}

bool AmfEncoder::RegisterTexture(ID3D11Texture2D* texture)
{
    if (!IsReady())
        return false;

    D3D11_TEXTURE2D_DESC desc;
    texture->GetDesc(&desc);

    amf::AMF_SURFACE_FORMAT fmt;
    switch (desc.Format) {
    case DXGI_FORMAT_R8G8B8A8_UNORM: fmt = amf::AMF_SURFACE_RGBA; break;
    case DXGI_FORMAT_B8G8R8A8_UNORM: fmt = amf::AMF_SURFACE_BGRA; break;
    default:
        Log("AMF: can't encode texture format %d", static_cast<int>(desc.Format));
        return false;
    }
    if (desc.Width != m_settings.width || desc.Height != m_settings.height) {
        Log("AMF: texture %ux%u doesn't match encoder %ux%u", desc.Width, desc.Height, m_settings.width,
            m_settings.height);
        return false;
    }

    State& s = *m_state;
    if (!s.converterReady) {
        amf::AMFComponent* conv = s.converter;
        bool ok = Set(conv, AMF_VIDEO_CONVERTER_MEMORY_TYPE, amf_int64(amf::AMF_MEMORY_DX11), true);
        ok = ok && Set(conv, AMF_VIDEO_CONVERTER_OUTPUT_FORMAT, amf_int64(amf::AMF_SURFACE_NV12), true);
        ok = ok && Set(conv, AMF_VIDEO_CONVERTER_OUTPUT_SIZE,
            ::AMFConstructSize(static_cast<amf_int32>(desc.Width), static_cast<amf_int32>(desc.Height)), true);
        if (!ok)
            return false;
        // Full-range RGB in, BT.709 limited-range YUV out (what the stream is tagged as).
        Set(conv, AMF_VIDEO_CONVERTER_COLOR_PROFILE, amf_int64(AMF_VIDEO_CONVERTER_COLOR_PROFILE_709), false);
        Set(conv, AMF_VIDEO_CONVERTER_INPUT_COLOR_RANGE, amf_int64(AMF_COLOR_RANGE_FULL), false);
        Set(conv, AMF_VIDEO_CONVERTER_OUTPUT_COLOR_RANGE, amf_int64(AMF_COLOR_RANGE_STUDIO), false);
        const AMF_RESULT r = conv->Init(fmt, static_cast<amf_int32>(desc.Width), static_cast<amf_int32>(desc.Height));
        if (r != AMF_OK) {
            Log("AMF: video converter init failed (%d)", static_cast<int>(r));
            return false;
        }
        s.inputFormat = fmt;
        s.converterReady = true;
    } else if (fmt != s.inputFormat) {
        Log("AMF: all registered textures must share one format");
        return false;
    }

    amf::AMFSurface* surface = nullptr;
    const AMF_RESULT r = s.context->CreateSurfaceFromDX11Native(texture, &surface, nullptr);
    if (r != AMF_OK || !surface) {
        Log("AMF: wrapping texture failed (%d)", static_cast<int>(r));
        return false;
    }
    State::Registered reg{ texture, amf::AMFSurfacePtr() };
    reg.surface.Attach(surface);
    s.registered.push_back(std::move(reg));
    return true;
}

bool AmfEncoder::Encode(ID3D11Texture2D* texture, uint64_t frameId, bool forceKeyframe, EncodedFrame& out)
{
    if (!IsReady() || !m_state->converterReady)
        return false;
    State& s = *m_state;

    amf::AMFSurface* input = nullptr;
    for (State::Registered& r : s.registered) {
        if (r.texture == texture) {
            input = r.surface;
            break;
        }
    }
    if (!input)
        return false;

    // Timestamps in AMF's 100 ns units; rate control reads them as the frame cadence.
    const amf_pts frameDuration = 10'000'000 / std::max<uint32_t>(1, m_settings.fps);
    input->SetPts(static_cast<amf_pts>(frameId) * frameDuration);
    input->SetDuration(frameDuration);

    AMF_RESULT r = s.converter->SubmitInput(input);
    if (r != AMF_OK) {
        static unsigned long long fails = 0;
        if (LogThisTime(fails))
            Log("AMF: converter submit failed (%d, %llu times)", static_cast<int>(r), fails);
        return false;
    }
    amf::AMFDataPtr nv12;
    r = QueryOutputBlocking(s.converter, nv12);
    if (r != AMF_OK) {
        static unsigned long long fails = 0;
        if (LogThisTime(fails))
            Log("AMF: converter output failed (%d, %llu times)", static_cast<int>(r), fails);
        return false;
    }
    nv12->SetPts(static_cast<amf_pts>(frameId) * frameDuration);
    nv12->SetDuration(frameDuration);
    if (forceKeyframe) {
        nv12->SetProperty(AMF_VIDEO_ENCODER_HEVC_FORCE_PICTURE_TYPE, amf_int64(AMF_VIDEO_ENCODER_HEVC_PICTURE_TYPE_IDR));
        nv12->SetProperty(AMF_VIDEO_ENCODER_HEVC_INSERT_HEADER, true);
    }

    r = s.encoder->SubmitInput(nv12);
    if (r == AMF_INPUT_FULL) {
        // Shouldn't happen with one frame in flight; drain whatever is stuck and retry once.
        amf::AMFDataPtr stale;
        QueryOutputBlocking(s.encoder, stale);
        r = s.encoder->SubmitInput(nv12);
    }
    if (r != AMF_OK && r != AMF_NEED_MORE_INPUT) {
        static unsigned long long fails = 0;
        if (LogThisTime(fails))
            Log("AMF: encoder submit failed (%d, %llu times)", static_cast<int>(r), fails);
        return false;
    }

    amf::AMFDataPtr data;
    r = QueryOutputBlocking(s.encoder, data);
    if (r != AMF_OK) {
        static unsigned long long fails = 0;
        if (LogThisTime(fails))
            Log("AMF: frame didn't finish encoding (%d, %llu times)", static_cast<int>(r), fails);
        return false;
    }
    amf::AMFBufferPtr buffer(data);
    if (!buffer) {
        Log("AMF: encoder output isn't a buffer");
        return false;
    }

    const auto* bytes = static_cast<const uint8_t*>(buffer->GetNative());
    out.data.assign(bytes, bytes + buffer->GetSize());
    amf_int64 type = AMF_VIDEO_ENCODER_HEVC_OUTPUT_DATA_TYPE_P;
    buffer->GetProperty(AMF_VIDEO_ENCODER_HEVC_OUTPUT_DATA_TYPE, &type);
    out.isKeyframe = type == AMF_VIDEO_ENCODER_HEVC_OUTPUT_DATA_TYPE_IDR || type == AMF_VIDEO_ENCODER_HEVC_OUTPUT_DATA_TYPE_I;
    out.frameId = frameId; // one frame in, one frame out: this is the frame just submitted
    out.averageQp = 0;     // (AMF only reports it with statistics feedback on; nothing reads it)
    return true;
}

void AmfEncoder::SetBitrate(uint32_t bitsPerSecond)
{
    if (!IsReady() || bitsPerSecond == m_settings.bitrateBps)
        return;
    // Dynamic properties: applied before the next submitted frame, no keyframe.
    amf::AMFComponent* enc = m_state->encoder;
    bool ok = Set(enc, AMF_VIDEO_ENCODER_HEVC_TARGET_BITRATE, amf_int64(bitsPerSecond), true);
    ok = Set(enc, AMF_VIDEO_ENCODER_HEVC_PEAK_BITRATE, amf_int64(bitsPerSecond), true) && ok;
    ok = Set(enc, AMF_VIDEO_ENCODER_HEVC_VBV_BUFFER_SIZE, amf_int64(2ull * bitsPerSecond / m_settings.fps), true) && ok;
    if (ok) {
        // (The frame budget changes it several times a second while a game runs slow, and logs its own
        // decisions: at most one line every 10 s here.)
        static ULONGLONG lastLog = 0;
        if (GetTickCount64() - lastLog >= 10000) {
            lastLog = GetTickCount64();
            Log("AMF: bitrate now %.0f Mbps", bitsPerSecond / 1e6);
        }
        m_settings.bitrateBps = bitsPerSecond;
    }
}

void AmfEncoder::Shutdown()
{
    if (m_state) {
        m_state->registered.clear();
        if (m_state->encoder) {
            m_state->encoder->Terminate();
            m_state->encoder.Release();
        }
        if (m_state->converter) {
            m_state->converter->Terminate();
            m_state->converter.Release();
        }
        if (m_state->context) {
            m_state->context->Terminate();
            m_state->context.Release();
        }
        m_state.reset();
    }
    if (m_dll) {
        FreeLibrary(m_dll);
        m_dll = nullptr;
    }
}

} // namespace fvr
