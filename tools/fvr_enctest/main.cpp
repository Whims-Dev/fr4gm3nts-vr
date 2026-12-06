// fvr_enctest: checks the PC's hardware video encoder without SteamVR or a headset.
//
// Encodes a few seconds of synthetic frames with the same encoder classes the driver uses
// (NVENC on NVIDIA, AMF on AMD), then checks the stream: keyframes only where asked, each
// with VPS/SPS/PPS in front, a bitrate change taking effect, and how long frames take.
//
//   fvr_enctest.exe [--encoder auto|nvenc|amf] [--size 2880x1536] [--fps 90] [--seconds 3]
//                   [--mbps 100] [--preset 3] [--out <file.h265>]
//
// Exit code 0 = a working encoder was found. Writes fvr_enctest.log + the .h265 to
// %TEMP%\FragmentsVR-enctest (open the .h265 in VLC to eyeball it).

#include "log.h"
#include "video_encoder.h"

#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

FILE* g_log = nullptr;

void Out(const char* fmt, ...)
{
    char buf[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    printf("%s\n", buf);
    if (g_log) {
        fprintf(g_log, "%s\n", buf);
        fflush(g_log);
    }
}

void LogSink(const char* line)
{
    Out("  [encoder] %s", line);
}

struct Options
{
    std::string encoder = "auto";
    uint32_t width = 2880;
    uint32_t height = 1536;
    uint32_t fps = 90;
    uint32_t seconds = 3;
    uint32_t mbps = 100;
    uint32_t preset = 3;
    std::string out;
};

bool ParseArgs(int argc, char** argv, Options& o)
{
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const char* v = (i + 1 < argc) ? argv[i + 1] : nullptr;
        if (a == "--encoder" && v) { o.encoder = v; ++i; }
        else if (a == "--size" && v) {
            if (sscanf_s(v, "%ux%u", &o.width, &o.height) != 2) return false;
            ++i;
        }
        else if (a == "--fps" && v) { o.fps = static_cast<uint32_t>(atoi(v)); ++i; }
        else if (a == "--seconds" && v) { o.seconds = static_cast<uint32_t>(atoi(v)); ++i; }
        else if (a == "--mbps" && v) { o.mbps = static_cast<uint32_t>(atoi(v)); ++i; }
        else if (a == "--preset" && v) { o.preset = static_cast<uint32_t>(atoi(v)); ++i; }
        else if (a == "--out" && v) { o.out = v; ++i; }
        else return false;
    }
    o.width &= ~1u;
    o.height &= ~1u;
    return o.width >= 256 && o.height >= 256 && o.fps >= 10 && o.seconds >= 1 && o.mbps >= 1 && o.preset >= 1 && o.preset <= 7;
}

// A frame with detail and motion: a scrolling gradient, moving bars and a block grid,
// so the encoder has real work (a flat colour would encode to almost nothing).
void FillFrame(std::vector<uint32_t>& px, uint32_t w, uint32_t h, uint32_t frame)
{
    const float t = static_cast<float>(frame);
    for (uint32_t y = 0; y < h; ++y) {
        uint32_t* row = px.data() + static_cast<size_t>(y) * w;
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t r = (x + frame * 4) & 0xFF;
            uint32_t g = (y + frame * 2) & 0xFF;
            uint32_t b = static_cast<uint32_t>(128 + 127 * std::sin((x + y) * 0.01f + t * 0.1f));
            if (((x + frame * 8) / 64) % 7 == 0)
                r = g = b = 255;
            if (((x / 32) ^ (y / 32)) & 1)
                g = 255 - g;
            row[x] = 0xFF000000u | (b << 16) | (g << 8) | r; // RGBA8 in memory: R, G, B, A
        }
    }
}

struct NalSummary
{
    bool vps = false, sps = false, pps = false, idr = false, other = false;
    bool startsWithStartCode = false;
};

NalSummary ScanNals(const std::vector<uint8_t>& d)
{
    NalSummary s;
    s.startsWithStartCode = d.size() > 4 && ((d[0] == 0 && d[1] == 0 && d[2] == 1) || (d[0] == 0 && d[1] == 0 && d[2] == 0 && d[3] == 1));
    for (size_t i = 0; i + 3 < d.size(); ++i) {
        if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
            const int type = (d[i + 3] >> 1) & 0x3F;
            if (type == 32) s.vps = true;
            else if (type == 33) s.sps = true;
            else if (type == 34) s.pps = true;
            else if (type == 19 || type == 20 || type == 21) s.idr = true; // IDR_W_RADL, IDR_N_LP, CRA
            else if (type < 32) s.other = true;
            i += 3;
        }
    }
    return s;
}

const char* KindName(fvr::EncoderKind k)
{
    return k == fvr::EncoderKind::Amf ? "AMF" : "NVENC";
}

bool RunOne(fvr::EncoderKind kind, ID3D11Device* device, ID3D11DeviceContext* ctx, const Options& o,
    const std::filesystem::path& outPath)
{
    Out("");
    Out("== %s ==", KindName(kind));
    auto enc = fvr::CreateEncoder(kind);
    fvr::EncoderSettings es;
    es.width = o.width;
    es.height = o.height;
    es.fps = o.fps;
    es.bitrateBps = o.mbps * 1'000'000u;
    es.preset = o.preset;
    if (!enc->Init(device, es)) {
        Out("RESULT %s: FAILED to start (see the encoder lines above)", KindName(kind));
        return false;
    }

    // Frames are drawn once up front and cycled: drawing on the CPU every frame (~30 ms)
    // would leave the GPU idle and down-clocked between encodes, and time that instead.
    constexpr uint32_t kFrames = 8;
    ComPtr<ID3D11Texture2D> tex[kFrames];
    for (auto& t : tex) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = o.width;
        d.Height = o.height;
        d.MipLevels = 1;
        d.ArraySize = 1;
        d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device->CreateTexture2D(&d, nullptr, &t)) || !enc->RegisterTexture(t.Get())) {
            Out("RESULT %s: FAILED to register a %ux%u RGBA texture", KindName(kind), o.width, o.height);
            return false;
        }
    }

    FILE* f = nullptr;
    _wfopen_s(&f, outPath.c_str(), L"wb");

    const uint32_t total = o.fps * o.seconds;
    const uint32_t secondKey = total / 2;     // a requested keyframe mid-stream
    const uint32_t bitrateChange = total / 3; // halve the bitrate a third of the way in
    fvr::EncodedFrame frame;
    {
        std::vector<uint32_t> px(static_cast<size_t>(o.width) * o.height);
        for (uint32_t k = 0; k < kFrames; ++k) {
            FillFrame(px, o.width, o.height, k);
            ctx->UpdateSubresource(tex[k].Get(), 0, nullptr, px.data(), o.width * 4, 0);
        }
        ComPtr<ID3D11Query> uploaded;
        D3D11_QUERY_DESC qd{ D3D11_QUERY_EVENT, 0 };
        device->CreateQuery(&qd, &uploaded);
        ctx->End(uploaded.Get());
        ctx->Flush();
        while (ctx->GetData(uploaded.Get(), nullptr, 0, 0) == S_FALSE)
            SwitchToThread();
    }

    uint32_t ok = 0, keyframes = 0, unexpectedKeys = 0, missingKeys = 0, badHeaders = 0, badStart = 0;
    double encodeMsTotal = 0, encodeMsMax = 0;
    uint64_t bytesBefore = 0, bytesAfter = 0;
    uint32_t framesBefore = 0, framesAfter = 0;

    for (uint32_t i = 0; i < total; ++i) {
        ID3D11Texture2D* t = tex[i % kFrames].Get();
        if (i == bitrateChange)
            enc->SetBitrate(es.bitrateBps / 2);
        const bool wantKey = (i == 0 || i == secondKey);

        const auto t0 = std::chrono::steady_clock::now();
        const bool good = enc->Encode(t, i, wantKey, frame);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (!good) {
            Out("frame %u: encode FAILED", i);
            if (i == 0)
                break;
            continue;
        }
        ++ok;
        // The first few frames include warm-up; leave them out of the timing.
        if (i >= 5) {
            encodeMsTotal += ms;
            encodeMsMax = std::max(encodeMsMax, ms);
        }
        if (f)
            fwrite(frame.data.data(), 1, frame.data.size(), f);

        const NalSummary n = ScanNals(frame.data);
        if (!n.startsWithStartCode)
            ++badStart;
        if (frame.isKeyframe) {
            ++keyframes;
            if (!wantKey)
                ++unexpectedKeys;
            if (!(n.vps && n.sps && n.pps && n.idr)) {
                ++badHeaders;
                Out("frame %u: keyframe without VPS/SPS/PPS/IDR (vps %d sps %d pps %d idr %d)", i, n.vps, n.sps, n.pps, n.idr);
            }
        } else if (wantKey) {
            ++missingKeys;
            Out("frame %u: asked for a keyframe, got a normal frame", i);
        }

        // Compare frame sizes away from keyframes and the change itself.
        if (i > 10 && i < bitrateChange && i != secondKey) {
            bytesBefore += frame.data.size();
            ++framesBefore;
        } else if (i > bitrateChange + 10 && i != secondKey && !(i > secondKey && i < secondKey + 5)) {
            bytesAfter += frame.data.size();
            ++framesAfter;
        }
    }
    if (f)
        fclose(f);

    const uint32_t timed = ok > 5 ? ok - 5 : 0;
    const double avgMs = timed ? encodeMsTotal / timed : 0;
    const double mbpsBefore = framesBefore ? bytesBefore * 8.0 * o.fps / framesBefore / 1e6 : 0;
    const double mbpsAfter = framesAfter ? bytesAfter * 8.0 * o.fps / framesAfter / 1e6 : 0;
    Out("%u/%u frames encoded, %u keyframes (asked for 2), encode %.2f ms avg / %.2f ms max (budget %.1f ms at %u fps)",
        ok, total, keyframes, avgMs, encodeMsMax, 1000.0 / o.fps, o.fps);
    Out("bitrate: %.0f Mbps before the change (target %u), %.0f Mbps after (target %u)", mbpsBefore, o.mbps,
        mbpsAfter, o.mbps / 2);
    Out("stream written to %ls", outPath.c_str());

    std::vector<std::string> problems;
    if (ok != total) problems.push_back("some frames failed");
    if (badStart) problems.push_back("output isn't Annex-B");
    if (missingKeys) problems.push_back("a requested keyframe was missing");
    if (unexpectedKeys) problems.push_back("keyframes appeared on their own");
    if (badHeaders) problems.push_back("a keyframe lacked VPS/SPS/PPS");
    if (framesAfter && framesBefore && mbpsAfter > mbpsBefore * 0.8) problems.push_back("bitrate change had little effect");
    if (avgMs > 1000.0 / o.fps) problems.push_back("too slow for this frame rate");

    if (problems.empty()) {
        Out("RESULT %s: OK", KindName(kind));
    } else {
        std::string all;
        for (const std::string& p : problems)
            all += (all.empty() ? "" : "; ") + p;
        Out("RESULT %s: PROBLEMS: %s", KindName(kind), all.c_str());
    }
    // A stream that works but has a quirk still counts as working; the log tells us which.
    return ok == total && !badStart && !missingKeys && !badHeaders;
}

} // namespace

int main(int argc, char** argv)
{
    Options o;
    if (!ParseArgs(argc, argv, o)) {
        printf("usage: fvr_enctest [--encoder auto|nvenc|amf] [--size WxH] [--fps N] [--seconds N] [--mbps N] [--preset 1-7] [--out file.h265]\n");
        return 2;
    }

    wchar_t tmp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmp);
    const std::filesystem::path dir = std::filesystem::path(tmp) / L"FragmentsVR-enctest";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    _wfopen_s(&g_log, (dir / L"fvr_enctest.log").c_str(), L"w");
    fvr::g_logSink = LogSink;

    Out("FragmentsVR encoder test: %ux%u @ %u fps, %u s, %u Mbps, quality %u", o.width, o.height, o.fps, o.seconds, o.mbps, o.preset);

    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        Out("CreateDXGIFactory1 failed");
        return 1;
    }
    // Same choice as the driver: the first hardware GPU.
    ComPtr<IDXGIAdapter1> adapter;
    DXGI_ADAPTER_DESC1 desc{};
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        adapter->GetDesc1(&desc);
        char name[128]{};
        WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof(name) - 1, nullptr, nullptr);
        Out("GPU %u: %s (vendor 0x%04x)%s", i, name, static_cast<unsigned>(desc.VendorId),
            (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) ? " [software, skipped]" : "");
        if (!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
            break;
        adapter.Reset();
    }
    if (!adapter) {
        Out("no hardware GPU found");
        return 1;
    }

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            levels, 2, D3D11_SDK_VERSION, &device, nullptr, &ctx))) {
        Out("D3D11CreateDevice failed");
        return 1;
    }
    ComPtr<ID3D11Multithread> mt;
    if (SUCCEEDED(ctx.As(&mt)))
        mt->SetMultithreadProtected(TRUE);

    bool anyWorks = false;
    for (fvr::EncoderKind kind : fvr::EncodersFor(desc.VendorId, o.encoder.c_str())) {
        const std::filesystem::path out = o.out.empty()
            ? dir / (std::wstring(L"fvr_enctest_") + (kind == fvr::EncoderKind::Amf ? L"amf" : L"nvenc") + L".h265")
            : std::filesystem::path(o.out);
        if (RunOne(kind, device.Get(), ctx.Get(), o, out)) {
            anyWorks = true;
            break; // same as the driver: the first one that works is used
        }
    }

    Out("");
    Out(anyWorks ? "This PC can stream with FragmentsVR." : "No working hardware encoder: FragmentsVR can't stream from this PC.");
    Out("Log: %ls", (dir / L"fvr_enctest.log").c_str());
    if (g_log)
        fclose(g_log);

    // Started by double-click: keep the window open so the result can be read.
    DWORD procs[2];
    if (GetConsoleProcessList(procs, 2) == 1) {
        printf("\nPress Enter to close.");
        (void)getchar();
    }
    return anyWorks ? 0 : 1;
}
