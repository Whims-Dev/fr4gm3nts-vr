#include "nvenc_encoder.h"

#include "log.h"

#include <ffnvcodec/nvEncodeAPI.h>


namespace fvr {

struct NvencEncoder::SessionParams
{
    NV_ENC_INITIALIZE_PARAMS init{};
    NV_ENC_CONFIG config{};
};

namespace {

using PfnCreateInstance = NVENCSTATUS(NVENCAPI*)(NV_ENCODE_API_FUNCTION_LIST*);
using PfnGetMaxVersion = NVENCSTATUS(NVENCAPI*)(uint32_t*);

GUID PresetGuid(uint32_t preset)
{
    switch (preset) {
    case 1: return NV_ENC_PRESET_P1_GUID;
    case 2: return NV_ENC_PRESET_P2_GUID;
    case 3: return NV_ENC_PRESET_P3_GUID;
    case 4: return NV_ENC_PRESET_P4_GUID;
    case 5: return NV_ENC_PRESET_P5_GUID;
    case 6: return NV_ENC_PRESET_P6_GUID;
    default: return NV_ENC_PRESET_P7_GUID;
    }
}

} // namespace

NvencEncoder::NvencEncoder() = default;

NvencEncoder::~NvencEncoder()
{
    Shutdown();
}

const char* NvencEncoder::LastError() const
{
    if (m_api && m_encoder && m_api->nvEncGetLastErrorString)
        return m_api->nvEncGetLastErrorString(m_encoder);
    return "";
}

bool NvencEncoder::LoadLibraryAndApi()
{
    // Ships with the NVIDIA display driver; load only from System32.
    m_dll = LoadLibraryExW(L"nvEncodeAPI64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!m_dll) {
        Log("NVENC: nvEncodeAPI64.dll not found (is this an NVIDIA GPU with current drivers?)");
        return false;
    }

    auto getMax = reinterpret_cast<PfnGetMaxVersion>(GetProcAddress(m_dll, "NvEncodeAPIGetMaxSupportedVersion"));
    auto create = reinterpret_cast<PfnCreateInstance>(GetProcAddress(m_dll, "NvEncodeAPICreateInstance"));
    if (!getMax || !create) {
        Log("NVENC: entry points missing from nvEncodeAPI64.dll");
        return false;
    }

    uint32_t maxVersion = 0;
    getMax(&maxVersion);
    const uint32_t needed = (NVENCAPI_MAJOR_VERSION << 4) | NVENCAPI_MINOR_VERSION;
    if (maxVersion < needed) {
        Log("NVENC: driver supports API %u.%u, need %u.%u - update the NVIDIA driver",
            maxVersion >> 4, maxVersion & 0xF, NVENCAPI_MAJOR_VERSION, NVENCAPI_MINOR_VERSION);
        return false;
    }

    m_api = new NV_ENCODE_API_FUNCTION_LIST{};
    m_api->version = NV_ENCODE_API_FUNCTION_LIST_VER;
    if (create(m_api) != NV_ENC_SUCCESS) {
        Log("NVENC: NvEncodeAPICreateInstance failed");
        return false;
    }
    return true;
}

bool NvencEncoder::Init(ID3D11Device* device, const EncoderSettings& settings)
{
    Shutdown();
    m_settings = settings;

    if (!LoadLibraryAndApi()) {
        Shutdown();
        return false;
    }

    NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open{};
    open.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
    open.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX;
    open.device = device;
    open.apiVersion = NVENCAPI_VERSION;
    NVENCSTATUS st = m_api->nvEncOpenEncodeSessionEx(&open, &m_encoder);
    if (st != NV_ENC_SUCCESS) {
        Log("NVENC: open session failed (%d)", st);
        m_encoder = nullptr;
        Shutdown();
        return false;
    }

    const GUID preset = PresetGuid(settings.preset);
    NV_ENC_PRESET_CONFIG presetConfig{};
    presetConfig.version = NV_ENC_PRESET_CONFIG_VER;
    presetConfig.presetCfg.version = NV_ENC_CONFIG_VER;
    st = m_api->nvEncGetEncodePresetConfigEx(m_encoder, NV_ENC_CODEC_HEVC_GUID, preset,
        NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY, &presetConfig);
    if (st != NV_ENC_SUCCESS) {
        Log("NVENC: preset query failed (%d): %s", st, LastError());
        Shutdown();
        return false;
    }

    m_params = std::make_unique<SessionParams>();
    NV_ENC_CONFIG& cfg = m_params->config;
    cfg = presetConfig.presetCfg;
    cfg.version = NV_ENC_CONFIG_VER;
    cfg.profileGUID = NV_ENC_HEVC_PROFILE_MAIN_GUID;
    cfg.gopLength = NVENC_INFINITE_GOPLENGTH; // keyframes only when requested
    cfg.frameIntervalP = 1;                   // IPPP..., no B-frames (they add a frame of delay)

    NV_ENC_RC_PARAMS& rc = cfg.rcParams;
    rc.rateControlMode = NV_ENC_PARAMS_RC_CBR;
    rc.averageBitRate = settings.bitrateBps;
    rc.maxBitRate = settings.bitrateBps;
    // Two frames' worth of VBV. One frame (the strictest) starves slowly-changing dark
    // areas: the encoder skips their blocks, stale colour lingers and smears outward.
    // Two frames gives it room for those small changes at ~one frame of extra burst.
    rc.vbvBufferSize = static_cast<uint32_t>(2ull * settings.bitrateBps / settings.fps); // (64-bit: twice 3 Gbps would wrap)
    rc.vbvInitialDelay = rc.vbvBufferSize;
    rc.zeroReorderDelay = 1;
    rc.enableAQ = 1; // spend bits where the eye notices (flat areas, text)

    NV_ENC_CONFIG_HEVC& hevc = cfg.encodeCodecConfig.hevcConfig;
    hevc.idrPeriod = NVENC_INFINITE_GOPLENGTH;
    hevc.repeatSPSPPS = 1; // every keyframe is self-contained, so a receiver can join at any keyframe
    // Intra refresh: each frame re-encodes a band of the picture from scratch, sweeping the
    // whole image once a second. Without it, P-frame-only video never fully refreshes, and
    // small errors (skipped blocks in dark gradients) accumulate and spread indefinitely.
    hevc.enableIntraRefresh = 1;
    hevc.intraRefreshPeriod = settings.fps;          // one full sweep per second
    hevc.intraRefreshCnt = settings.fps / 3;         // spread over a third of a second
    hevc.chromaFormatIDC = 1; // 4:2:0
    // Tag the stream so the Quest's decoder converts colors back the same way NVENC
    // converted them: BT.709 primaries/matrix, sRGB transfer, limited range.
    NV_ENC_CONFIG_HEVC_VUI_PARAMETERS& vui = hevc.hevcVUIParameters;
    vui.videoSignalTypePresentFlag = 1;
    vui.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED;
    vui.videoFullRangeFlag = 0;
    vui.colourDescriptionPresentFlag = 1;
    vui.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
    vui.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_SRGB;
    vui.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;

    NV_ENC_INITIALIZE_PARAMS& init = m_params->init;
    init = {};
    init.version = NV_ENC_INITIALIZE_PARAMS_VER;
    init.encodeGUID = NV_ENC_CODEC_HEVC_GUID;
    init.presetGUID = preset;
    init.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
    init.encodeWidth = settings.width;
    init.encodeHeight = settings.height;
    init.darWidth = settings.width;
    init.darHeight = settings.height;
    init.frameRateNum = settings.fps;
    init.frameRateDen = 1;
    init.enablePTD = 1;
    // Async mode: wait for each frame on a Windows event instead of inside NVENC. The
    // synchronous wait sits on the D3D11 device that SteamVR's frame handoff (Present) also
    // uses, so a 6 ms encode could hold up the handoff and make SteamVR drop frames.
    NV_ENC_CAPS_PARAM asyncCap{};
    asyncCap.version = NV_ENC_CAPS_PARAM_VER;
    asyncCap.capsToQuery = NV_ENC_CAPS_ASYNC_ENCODE_SUPPORT;
    int asyncSupported = 0;
    m_api->nvEncGetEncodeCaps(m_encoder, NV_ENC_CODEC_HEVC_GUID, &asyncCap, &asyncSupported);
    init.enableEncodeAsync = asyncSupported ? 1 : 0;
    init.encodeConfig = &cfg;

    st = m_api->nvEncInitializeEncoder(m_encoder, &init);
    if (st != NV_ENC_SUCCESS) {
        Log("NVENC: initialize failed (%d): %s", st, LastError());
        Shutdown();
        return false;
    }

    NV_ENC_CREATE_BITSTREAM_BUFFER bs{};
    bs.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
    st = m_api->nvEncCreateBitstreamBuffer(m_encoder, &bs);
    if (st != NV_ENC_SUCCESS) {
        Log("NVENC: bitstream buffer failed (%d): %s", st, LastError());
        Shutdown();
        return false;
    }
    m_bitstream = bs.bitstreamBuffer;

    if (init.enableEncodeAsync) {
        m_doneEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        auto* ev = new NV_ENC_EVENT_PARAMS{}; // ~1.3 KB: off the stack
        ev->version = NV_ENC_EVENT_PARAMS_VER;
        ev->completionEvent = m_doneEvent;
        st = m_api->nvEncRegisterAsyncEvent(m_encoder, ev);
        delete ev;
        if (st != NV_ENC_SUCCESS) {
            Log("NVENC: async event registration failed (%d): %s", st, LastError());
            Shutdown();
            return false;
        }
    }

    Log("NVENC: HEVC %ux%u @ %u fps, %.0f Mbps CBR, preset P%u, ultra-low-latency, %s",
        settings.width, settings.height, settings.fps, settings.bitrateBps / 1e6, settings.preset,
        init.enableEncodeAsync ? "async" : "sync");
    return true;
}

bool NvencEncoder::RegisterTexture(ID3D11Texture2D* texture)
{
    if (!m_encoder)
        return false;

    D3D11_TEXTURE2D_DESC desc;
    texture->GetDesc(&desc);

    NV_ENC_BUFFER_FORMAT fmt;
    switch (desc.Format) {
    case DXGI_FORMAT_R8G8B8A8_UNORM: fmt = NV_ENC_BUFFER_FORMAT_ABGR; break; // NVENC names by word order
    case DXGI_FORMAT_B8G8R8A8_UNORM: fmt = NV_ENC_BUFFER_FORMAT_ARGB; break;
    default:
        Log("NVENC: can't encode texture format %d", static_cast<int>(desc.Format));
        return false;
    }
    if (desc.Width != m_settings.width || desc.Height != m_settings.height) {
        Log("NVENC: texture %ux%u doesn't match encoder %ux%u", desc.Width, desc.Height,
            m_settings.width, m_settings.height);
        return false;
    }

    NV_ENC_REGISTER_RESOURCE reg{};
    reg.version = NV_ENC_REGISTER_RESOURCE_VER;
    reg.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX;
    reg.width = desc.Width;
    reg.height = desc.Height;
    reg.pitch = 0;
    reg.resourceToRegister = texture;
    reg.bufferFormat = fmt;
    reg.bufferUsage = NV_ENC_INPUT_IMAGE;
    NVENCSTATUS st = m_api->nvEncRegisterResource(m_encoder, &reg);
    if (st != NV_ENC_SUCCESS) {
        Log("NVENC: register texture failed (%d): %s", st, LastError());
        return false;
    }
    m_registered.push_back({ texture, reg.registeredResource, static_cast<uint32_t>(fmt) });
    return true;
}

bool NvencEncoder::Encode(ID3D11Texture2D* texture, uint64_t frameId, bool forceKeyframe, EncodedFrame& out)
{
    if (!m_encoder)
        return false;

    const Registered* reg = nullptr;
    for (const Registered& r : m_registered) {
        if (r.texture == texture) {
            reg = &r;
            break;
        }
    }
    if (!reg)
        return false;

    NV_ENC_MAP_INPUT_RESOURCE map{};
    map.version = NV_ENC_MAP_INPUT_RESOURCE_VER;
    map.registeredResource = reg->handle;
    NVENCSTATUS st = m_api->nvEncMapInputResource(m_encoder, &map);
    if (st != NV_ENC_SUCCESS) {
        static unsigned long long fails = 0;
        if (LogThisTime(fails))
            Log("NVENC: map failed (%d): %s (%llu times)", st, LastError(), fails);
        return false;
    }

    NV_ENC_PIC_PARAMS pic{};
    pic.version = NV_ENC_PIC_PARAMS_VER;
    pic.inputWidth = m_settings.width;
    pic.inputHeight = m_settings.height;
    pic.inputPitch = 0;
    pic.inputBuffer = map.mappedResource;
    pic.bufferFmt = map.mappedBufferFmt;
    pic.outputBitstream = m_bitstream;
    pic.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
    pic.inputTimeStamp = frameId;
    pic.completionEvent = m_doneEvent;
    if (forceKeyframe)
        pic.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;

    if (m_doneEvent)
        ResetEvent(m_doneEvent); // (a frame that finished late must not answer for this one)
    st = m_api->nvEncEncodePicture(m_encoder, &pic);
    bool ok = (st == NV_ENC_SUCCESS);
    static unsigned long long encodeFails = 0;
    if (!ok && LogThisTime(encodeFails))
        Log("NVENC: encode failed (%d): %s (%llu times)", st, LastError(), encodeFails);

    // A slow frame is still waited for (up to 5 s): unmapping its input or reusing the one bitstream while NVENC
    // still works on them corrupts the next frames.
    if (ok && m_doneEvent && WaitForSingleObject(m_doneEvent, 500) != WAIT_OBJECT_0) {
        const bool late = WaitForSingleObject(m_doneEvent, 4500) == WAIT_OBJECT_0;
        Log("NVENC: frame didn't finish encoding in 500 ms (%s)", late ? "it did later" : "gave up after 5 s");
        ok = late;
    }
    if (ok) {
        NV_ENC_LOCK_BITSTREAM lock{};
        lock.version = NV_ENC_LOCK_BITSTREAM_VER;
        lock.outputBitstream = m_bitstream;
        st = m_api->nvEncLockBitstream(m_encoder, &lock); // blocks until the frame is done
        if (st == NV_ENC_SUCCESS) {
            const auto* bytes = static_cast<const uint8_t*>(lock.bitstreamBufferPtr);
            out.data.assign(bytes, bytes + lock.bitstreamSizeInBytes);
            out.isKeyframe = (lock.pictureType == NV_ENC_PIC_TYPE_IDR || lock.pictureType == NV_ENC_PIC_TYPE_I);
            out.frameId = lock.outputTimeStamp;
            out.averageQp = lock.frameAvgQP;
            m_api->nvEncUnlockBitstream(m_encoder, m_bitstream);
        } else {
            Log("NVENC: lock bitstream failed (%d): %s", st, LastError());
            ok = false;
        }
    }

    m_api->nvEncUnmapInputResource(m_encoder, map.mappedResource);
    return ok;
}

void NvencEncoder::SetBitrate(uint32_t bitsPerSecond)
{
    if (!m_encoder || !m_params || bitsPerSecond == m_settings.bitrateBps)
        return;
    NV_ENC_RC_PARAMS& rc = m_params->config.rcParams;
    rc.averageBitRate = bitsPerSecond;
    rc.maxBitRate = bitsPerSecond;
    rc.vbvBufferSize = static_cast<uint32_t>(2ull * bitsPerSecond / m_settings.fps);
    rc.vbvInitialDelay = rc.vbvBufferSize;

    NV_ENC_RECONFIGURE_PARAMS re{};
    re.version = NV_ENC_RECONFIGURE_PARAMS_VER;
    re.reInitEncodeParams = m_params->init;
    re.reInitEncodeParams.encodeConfig = &m_params->config;
    const NVENCSTATUS st = m_api->nvEncReconfigureEncoder(m_encoder, &re);
    if (st == NV_ENC_SUCCESS) {
        // (The frame budget changes it several times a second while a game runs slow, and logs its own
        // decisions: at most one line every 10 s here.)
        static ULONGLONG lastLog = 0;
        if (GetTickCount64() - lastLog >= 10000) {
            lastLog = GetTickCount64();
            Log("NVENC: bitrate now %.0f Mbps", bitsPerSecond / 1e6);
        }
        m_settings.bitrateBps = bitsPerSecond;
    } else {
        Log("NVENC: bitrate change failed (%d): %s", st, LastError());
    }
}

void NvencEncoder::Shutdown()
{
    if (m_api && m_encoder) {
        for (const Registered& r : m_registered)
            m_api->nvEncUnregisterResource(m_encoder, r.handle);
        if (m_bitstream)
            m_api->nvEncDestroyBitstreamBuffer(m_encoder, m_bitstream);
        if (m_doneEvent) {
            auto* ev = new NV_ENC_EVENT_PARAMS{};
            ev->version = NV_ENC_EVENT_PARAMS_VER;
            ev->completionEvent = m_doneEvent;
            m_api->nvEncUnregisterAsyncEvent(m_encoder, ev);
            delete ev;
        }
        m_api->nvEncDestroyEncoder(m_encoder);
    }
    if (m_doneEvent) {
        CloseHandle(m_doneEvent);
        m_doneEvent = nullptr;
    }
    m_registered.clear();
    m_params.reset();
    m_bitstream = nullptr;
    m_encoder = nullptr;

    delete m_api;
    m_api = nullptr;
    if (m_dll) {
        FreeLibrary(m_dll);
        m_dll = nullptr;
    }
}

} // namespace fvr
