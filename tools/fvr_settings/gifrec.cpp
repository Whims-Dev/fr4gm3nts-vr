#include "gifrec.h"

#include <windows.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>

using Microsoft::WRL::ComPtr;

namespace gifrec {

namespace {

// ---------------------------------------------------------------- colors

constexpr size_t kMaxBytes = 9500u * 1024; // a file bigger than this is made again smaller (Discord's free uploads stop at 10 MB)

struct Bin { uint32_t n = 0, r = 0, g = 0, b = 0; }; // the pixels of one 6-bit-per-channel color, summed
constexpr int kBins = 1 << 18; // (5 bits were too coarse for dark scenes)

int Key(int r, int g, int b) { return (r >> 2) << 12 | (g >> 2) << 6 | b >> 2; }

// The picture's 256 colors (median cut) and which of them each pixel is. A light ordered dither
// hides the steps in smooth gradients; being the same every frame, it doesn't shimmer.
void Quantize(const std::vector<uint32_t>& px, int w, int h, Frame& out, size_t most = 256)
{
    thread_local std::vector<Bin> bins;
    bins.assign(kBins, {});
    for (const uint32_t c : px) {
        const int r = c & 0xff, g = c >> 8 & 0xff, b = c >> 16 & 0xff;
        Bin& k = bins[Key(r, g, b)];
        ++k.n, k.r += r, k.g += g, k.b += b;
    }
    struct Color { int c[3]; uint32_t n; };
    std::vector<Color> colors;
    for (const Bin& k : bins)
        if (k.n)
            colors.push_back({ { static_cast<int>(k.r / k.n), static_cast<int>(k.g / k.n), static_cast<int>(k.b / k.n) }, k.n });
    struct Box { size_t a, b; uint64_t n; int axis, range; };
    auto measure = [&](size_t a, size_t b) {
        Box x{ a, b, 0, 0, 0 };
        int lo[3] = { 255, 255, 255 }, hi[3] = {};
        for (size_t i = a; i < b; ++i) {
            x.n += colors[i].n;
            for (int k = 0; k < 3; ++k)
                lo[k] = std::min(lo[k], colors[i].c[k]), hi[k] = std::max(hi[k], colors[i].c[k]);
        }
        for (int k = 0; k < 3; ++k)
            if (hi[k] - lo[k] > x.range)
                x.range = hi[k] - lo[k], x.axis = k;
        return x;
    };
    std::vector<Box> boxes;
    if (!colors.empty())
        boxes.push_back(measure(0, colors.size()));
    while (boxes.size() < most) { // split the one with the most to gain, at its middle pixel
        size_t best = boxes.size();
        uint64_t score = 0;
        for (size_t i = 0; i < boxes.size(); ++i) {
            const uint64_t s = boxes[i].b - boxes[i].a > 1 ? boxes[i].n * boxes[i].range : 0;
            if (s > score)
                score = s, best = i;
        }
        if (best == boxes.size())
            break;
        const Box x = boxes[best];
        std::sort(colors.begin() + x.a, colors.begin() + x.b, [&](const Color& p, const Color& q) { return p.c[x.axis] < q.c[x.axis]; });
        uint64_t sum = 0;
        size_t cut = x.a;
        while (cut < x.b - 1 && sum < x.n / 2)
            sum += colors[cut++].n;
        cut = std::clamp(cut, x.a + 1, x.b - 1);
        boxes[best] = measure(x.a, cut);
        boxes.push_back(measure(cut, x.b));
    }
    int pal[256][3] = {};
    for (size_t i = 0; i < boxes.size(); ++i) {
        uint64_t s[3] = {};
        for (size_t k = boxes[i].a; k < boxes[i].b; ++k)
            for (int c = 0; c < 3; ++c)
                s[c] += static_cast<uint64_t>(colors[k].c[c]) * colors[k].n;
        for (int c = 0; c < 3; ++c)
            pal[i][c] = static_cast<int>(s[c] / std::max<uint64_t>(1, boxes[i].n));
    }
    const int count = std::max<int>(1, static_cast<int>(boxes.size()));
    for (int i = 0; i < 256; ++i)
        out.palette[i] = 0xff000000u | pal[i][0] | pal[i][1] << 8 | pal[i][2] << 16;

    static constexpr int kBayer[4][4] = { { -8, 0, -6, 2 }, { 4, -4, 6, -2 }, { -5, 3, -7, 1 }, { 7, -1, 5, -3 } };
    thread_local std::vector<int16_t> nearest;
    nearest.assign(kBins, -1);
    out.index.resize(px.size());
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const size_t i = static_cast<size_t>(y) * w + x;
            const int d = kBayer[y & 3][x & 3] / 2;
            const uint32_t c = px[i];
            const int r = std::clamp<int>((c & 0xff) + d, 0, 255), g = std::clamp<int>((c >> 8 & 0xff) + d, 0, 255), b = std::clamp<int>((c >> 16 & 0xff) + d, 0, 255);
            int16_t& n = nearest[Key(r, g, b)];
            if (n < 0) { // (worked out once per color)
                const int cr = (r & ~3) | 2, cg = (g & ~3) | 2, cb = (b & ~3) | 2;
                int least = 1 << 30;
                for (int k = 0; k < count; ++k) {
                    const int dr = pal[k][0] - cr, dg = pal[k][1] - cg, db = pal[k][2] - cb, e = 3 * dr * dr + 6 * dg * dg + db * db;
                    if (e < least)
                        least = e, n = static_cast<int16_t>(k);
                }
            }
            out.index[i] = static_cast<uint8_t>(n);
        }
}

// ---------------------------------------------------------------- the GIF format

// GIF's LZW for 8-bit pixels, as its image data: the code size, then blocks of up to 255 bytes.
std::string Lzw(const std::vector<uint8_t>& px)
{
    constexpr int kClear = 256, kEnd = 257, kSlots = 1 << 14;
    std::string out(1, static_cast<char>(8)), block;
    uint32_t bits = 0;
    int have = 0, size = 9, next = 258;
    auto emit = [&](int code) {
        bits |= static_cast<uint32_t>(code) << have;
        have += size;
        while (have >= 8) {
            block.push_back(static_cast<char>(bits & 0xff));
            bits >>= 8, have -= 8;
            if (block.size() == 255) {
                out.push_back(static_cast<char>(255));
                out += block;
                block.clear();
            }
        }
    };
    thread_local std::vector<uint32_t> keys; // (prefix code, next pixel) + 1, 0 = free
    thread_local std::vector<uint16_t> codes;
    keys.assign(kSlots, 0);
    codes.resize(kSlots);
    emit(kClear);
    int prefix = px.empty() ? 0 : px[0];
    for (size_t i = 1; i < px.size(); ++i) {
        const uint32_t key = (static_cast<uint32_t>(prefix) << 8 | px[i]) + 1;
        uint32_t at = key * 2654435761u >> 18;
        while (keys[at] && keys[at] != key)
            at = (at + 1) & (kSlots - 1);
        if (keys[at]) {
            prefix = codes[at];
            continue;
        }
        emit(prefix);
        if (next == 4096) { // full: start over
            emit(kClear);
            std::fill(keys.begin(), keys.end(), 0u);
            next = 258, size = 9;
        } else {
            keys[at] = key;
            codes[at] = static_cast<uint16_t>(next);
            if (next == 1 << size)
                ++size;
            ++next;
        }
        prefix = px[i];
    }
    emit(prefix);
    if (next == 1 << size && size < 12)
        ++size;
    emit(kEnd);
    if (have > 0)
        block.push_back(static_cast<char>(bits & 0xff));
    if (!block.empty()) { // (up to 255 + the last partial byte can't happen: emit empties a full one)
        out.push_back(static_cast<char>(block.size()));
        out += block;
    }
    out.push_back('\0');
    return out;
}

void Put16(std::string& s, int v)
{
    s.push_back(static_cast<char>(v & 0xff));
    s.push_back(static_cast<char>(v >> 8 & 0xff));
}

} // namespace

std::string Pack(const std::vector<uint8_t>& px) { return Lzw(px); }

std::string EncodeUnderBar(const std::vector<uint32_t>& rgba, int w, int h, const std::vector<uint8_t>& bar, int barH)
{
    constexpr int kGrays = 16;
    Frame f;
    Quantize(rgba, w, h, f, 256 - kGrays);
    for (int i = 0; i < kGrays; ++i) {
        const uint32_t v = 255 - 229 * i / (kGrays - 1);
        f.palette[256 - kGrays + i] = 0xff000000u | v << 16 | v << 8 | v;
    }
    std::vector<uint8_t> all(static_cast<size_t>(w) * barH);
    for (size_t i = 0; i < all.size(); ++i)
        all[i] = static_cast<uint8_t>(256 - kGrays + (bar[i] * (kGrays - 1) + 127) / 255);
    all.insert(all.end(), f.index.begin(), f.index.end());
    std::string s;
    for (const uint32_t c : f.palette)
        for (int k = 0; k < 24; k += 8)
            s.push_back(static_cast<char>(c >> k & 0xff));
    return s + Lzw(all);
}

// ---------------------------------------------------------------- Clip

std::shared_ptr<Clip> Clip::Start(int w, int h, std::function<void(const std::string&)> done)
{
    auto clip = std::make_shared<Clip>();
    clip->m_w = w, clip->m_h = h;
    clip->m_done = std::move(done);
    std::thread([clip] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); // (the game first)
        clip->Run();
    }).detach();
    return clip;
}

void Clip::Push(std::vector<uint32_t> rgba, int startCs)
{
    {
        std::lock_guard l(m_lock);
        if (m_ended || m_queue.size() >= 20) // (the thread can't keep up: the frame before shows longer)
            return;
        m_queue.push_back({ std::move(rgba), startCs });
    }
    m_wake.notify_one();
}

void Clip::Finish(int endCs)
{
    {
        std::lock_guard l(m_lock);
        m_endCs = endCs;
        m_ended = true;
    }
    m_wake.notify_one();
}

void Clip::Cancel()
{
    {
        std::lock_guard l(m_lock);
        m_ended = m_cancelled = true;
        m_queue.clear();
    }
    m_wake.notify_one();
}

int Clip::LengthCs() const
{
    std::lock_guard l(m_lock);
    return m_endCs;
}

std::shared_ptr<const Frame> Clip::At(int cs) const
{
    std::lock_guard l(m_lock);
    if (m_frames.empty())
        return nullptr;
    if (m_endCs > 0)
        cs %= m_endCs;
    auto it = std::upper_bound(m_frames.begin(), m_frames.end(), cs, [](int t, const auto& f) { return t < f->startCs; });
    return it == m_frames.begin() ? *it : *std::prev(it);
}

void Clip::Run()
{
    for (;;) {
        Raw raw;
        {
            std::unique_lock l(m_lock);
            m_wake.wait(l, [&] { return m_ended || !m_queue.empty(); });
            if (m_cancelled)
                return;
            if (m_queue.empty())
                break;
            raw = std::move(m_queue.front());
            m_queue.pop_front();
        }
        auto f = std::make_shared<Frame>();
        f->startCs = raw.startCs;
        Quantize(raw.rgba, m_w, m_h, *f);
        f->lzw = Lzw(f->index);
        std::lock_guard l(m_lock);
        m_frames.push_back(std::move(f));
    }
    std::string file = File();
    if (file.size() > kMaxBytes) {
        ShrinkTo(kMaxBytes);
        file = m_small.empty() ? file : std::move(m_small);
    }
    if (m_done)
        m_done(file);
}

// The frames stay as they are (the card may be playing them): smaller copies go into m_small's file.
void Clip::ShrinkTo(size_t bytes)
{
    Clip tiny;
    tiny.m_endCs = m_endCs;
    double scale = 1;
    size_t now = File().size();
    for (int tries = 0; tries < 3 && now > bytes; ++tries) {
        scale *= std::sqrt(static_cast<double>(bytes) / now) * 0.97; // (the size goes with the pixels; a little under)
        tiny.m_w = std::max(32, static_cast<int>(m_w * scale)), tiny.m_h = std::max(32, static_cast<int>(m_h * scale));
        tiny.m_frames.clear();
        const int w = tiny.m_w, h = tiny.m_h;
        std::vector<uint32_t> px(static_cast<size_t>(w) * h);
        for (const auto& f : m_frames) {
            auto at = [&](int x, int y) { return f->palette[f->index[static_cast<size_t>(std::min(y, m_h - 1)) * m_w + std::min(x, m_w - 1)]]; };
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) { // bilinear (it's never much smaller)
                    const float fx = std::max(0.0f, (x + 0.5f) * m_w / w - 0.5f), fy = std::max(0.0f, (y + 0.5f) * m_h / h - 0.5f);
                    const int x0 = static_cast<int>(fx), y0 = static_cast<int>(fy);
                    const float ax = fx - x0, ay = fy - y0;
                    const uint32_t c[4] = { at(x0, y0), at(x0 + 1, y0), at(x0, y0 + 1), at(x0 + 1, y0 + 1) };
                    const float wt[4] = { (1 - ax) * (1 - ay), ax * (1 - ay), (1 - ax) * ay, ax * ay };
                    uint32_t out = 0xff000000u;
                    for (int s = 0; s < 24; s += 8) {
                        float v = 0.5f;
                        for (int k = 0; k < 4; ++k)
                            v += static_cast<float>(c[k] >> s & 0xff) * wt[k];
                        out |= static_cast<uint32_t>(v) << s;
                    }
                    px[static_cast<size_t>(y) * w + x] = out;
                }
            auto n = std::make_shared<Frame>();
            n->startCs = f->startCs;
            Quantize(px, w, h, *n);
            n->lzw = Lzw(n->index);
            n->index = {}; // (only the file is wanted)
            tiny.m_frames.push_back(std::move(n));
        }
        m_small = tiny.File();
        now = m_small.size();
    }
}

std::string Clip::File() const // (only its own thread adds frames, and it's done with that)
{
    if (m_frames.empty())
        return {};
    std::string s = "GIF89a";
    Put16(s, m_w);
    Put16(s, m_h);
    s += std::string("\x70\0\0", 3);                                      // no shared palette: each frame has its own
    s += std::string("\x21\xFF\x0BNETSCAPE2.0\x03\x01\0\0\0", 19);       // plays forever
    for (size_t i = 0; i < m_frames.size(); ++i) {
        const Frame& f = *m_frames[i];
        const int until = i + 1 < m_frames.size() ? m_frames[i + 1]->startCs : m_endCs;
        s += std::string("\x21\xF9\x04\x04", 4);
        Put16(s, std::max(2, until - f.startCs)); // (players treat less than 2 as "slow")
        s += std::string("\0\0", 2);
        s.push_back('\x2C');
        Put16(s, 0);
        Put16(s, 0);
        Put16(s, m_w);
        Put16(s, m_h);
        s.push_back(static_cast<char>(0x87)); // its own 256 colors
        for (const uint32_t c : f.palette) {
            s.push_back(static_cast<char>(c & 0xff));
            s.push_back(static_cast<char>(c >> 8 & 0xff));
            s.push_back(static_cast<char>(c >> 16 & 0xff));
        }
        s += f.lzw;
    }
    s.push_back('\x3B');
    return s;
}

// ---------------------------------------------------------------- Grabber

// The same picture as photo.cpp's Capture: the left eye's image, and where that doesn't reach, the
// right eye's along the left eye's line of sight, blended over the last 3% of the left one.
static const char kShader[] = R"(
Texture2D eyeL : register(t0);
Texture2D eyeR : register(t1);
SamplerState smp : register(s0);
cbuffer P : register(b0) {
    float4 rect;      // x0, y1 (top), width, height (tangents)
    float4 size;      // output w h, depth, 1 = there's a right eye
    float4 toL[3];    // head -> left eye
    float4 turn[3];   // left eye -> right eye, turn only
    float4 projL, projR; // raw left right top bottom
};
float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
float look(float3 q, float4 p, out float2 uv) {
    float2 t = q.xy / max(-q.z, 1e-3);
    uv = float2((t.x - p.x) / (p.y - p.x), (p.w - t.y) / (p.w - p.z));
    float2 e = min(uv, 1 - uv);
    return q.z > -1e-3 ? 0 : saturate(min(e.x, e.y) / 0.03);
}
float4 ps(float4 pos : SV_Position) : SV_Target {
    float3 sum = 0;
    for (int i = 0; i < 4; ++i) { // four spots per pixel (it's smaller than the eye's image)
        float2 f = (pos.xy + float2(i & 1 ? 0.25 : -0.25, i & 2 ? 0.25 : -0.25)) / size.xy;
        float4 h = float4((rect.x + f.x * rect.z) * size.z, (rect.y - f.y * rect.w) * size.z, -size.z, 1);
        float3 l = float3(dot(toL[0], h), dot(toL[1], h), dot(toL[2], h));
        float2 uv;
        float wl = look(l, projL, uv);
        float3 c = eyeL.SampleLevel(smp, uv, 0).rgb * wl;
        if (size.w > 0 && wl < 1) {
            float3 r = float3(dot(turn[0].xyz, l), dot(turn[1].xyz, l), dot(turn[2].xyz, l));
            float wr = look(r, projR, uv);
            c += eyeR.SampleLevel(smp, uv, 0).rgb * wr * (1 - wl);
        }
        sum += c;
    }
    return float4(sum * 0.25, 1);
}
)";

bool Grabber::Init(ID3D11Device* device)
{
    ComPtr<ID3DBlob> vsb, psb, errors;
    if (FAILED(D3DCompile(kShader, sizeof(kShader) - 1, nullptr, nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vsb, &errors)) ||
        FAILED(D3DCompile(kShader, sizeof(kShader) - 1, nullptr, nullptr, nullptr, "ps", "ps_5_0", 0, 0, &psb, &errors)))
        return false;
    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = 10 * 16;
    cb.Usage = D3D11_USAGE_DEFAULT;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    return SUCCEEDED(device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &m_vs)) &&
           SUCCEEDED(device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &m_ps)) &&
           SUCCEEDED(device->CreateBuffer(&cb, nullptr, &m_cb)) && SUCCEEDED(device->CreateSamplerState(&sd, &m_sampler));
}

bool Grabber::Start(ID3D11Device* device, const View& v, int w, int h)
{
    Stop();
    ID3D11ShaderResourceView* eye = v.eye[0] ? v.eye[0] : v.eye[1];
    if (!m_ps || !m_sampler || !eye)
        return false;
    D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
    eye->GetDesc(&vd);
    // Reading an sRGB view gives linear light; an sRGB target turns it back into what was stored.
    const bool srgb = vd.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || vd.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w, td.Height = h;
    td.MipLevels = td.ArraySize = 1;
    td.Format = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    bool ok = SUCCEEDED(device->CreateTexture2D(&td, nullptr, &m_target)) && SUCCEEDED(device->CreateRenderTargetView(m_target.Get(), nullptr, &m_rtv));
    td.BindFlags = 0;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    for (auto& r : m_read)
        ok = ok && SUCCEEDED(device->CreateTexture2D(&td, nullptr, &r));
    m_w = w, m_h = h;
    if (!ok)
        Stop();
    return ok;
}

void Grabber::Stop()
{
    m_rtv.Reset();
    m_target.Reset();
    for (auto& r : m_read)
        r.Reset();
    m_put = m_got = 0;
}

bool Grabber::Grab(ID3D11DeviceContext* ctx, const View& v, int startCs)
{
    if (!m_rtv || m_put - m_got >= 3)
        return false;
    const int a = v.eye[0] ? 0 : 1; // the eye the picture is from; the other one fills in
    const bool both = v.eye[0] && v.eye[1];
    if (!v.eye[a])
        return false;
    float p[10][4] = {};
    p[0][0] = v.x0, p[0][1] = v.y1, p[0][2] = v.x1 - v.x0, p[0][3] = v.y1 - v.y0;
    p[1][0] = static_cast<float>(m_w), p[1][1] = static_cast<float>(m_h), p[1][2] = v.depth, p[1][3] = both ? 1.0f : 0.0f;
    std::memcpy(p[2], v.toEye[a], sizeof(v.toEye[a]));
    for (int i = 0; i < 3; ++i) // turn = right * left^-1 (turns only, so the inverse is the transpose)
        for (int j = 0; j < 3; ++j)
            for (int k = 0; k < 3; ++k)
                p[5 + i][j] += v.toEye[1][i][k] * v.toEye[0][j][k];
    std::memcpy(p[8], v.proj[a], 16);
    std::memcpy(p[9], v.proj[1], 16);
    ctx->UpdateSubresource(m_cb.Get(), 0, nullptr, p, 0, 0);
    ID3D11RenderTargetView* rtv = m_rtv.Get();
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->OMSetBlendState(nullptr, nullptr, 0xffffffff);
    ctx->OMSetDepthStencilState(nullptr, 0);
    ctx->RSSetState(nullptr);
    const D3D11_VIEWPORT vp{ 0, 0, static_cast<float>(m_w), static_cast<float>(m_h), 0, 1 };
    ctx->RSSetViewports(1, &vp);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(m_vs.Get(), nullptr, 0);
    ctx->PSSetShader(m_ps.Get(), nullptr, 0);
    ID3D11ShaderResourceView* srv[2] = { v.eye[a], both ? v.eye[1] : nullptr };
    ctx->PSSetShaderResources(0, 2, srv);
    ID3D11SamplerState* smp = m_sampler.Get();
    ctx->PSSetSamplers(0, 1, &smp);
    ID3D11Buffer* cb = m_cb.Get();
    ctx->PSSetConstantBuffers(0, 1, &cb);
    ctx->Draw(3, 0);
    ID3D11ShaderResourceView* none[2] = {};
    ctx->PSSetShaderResources(0, 2, none);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    ctx->CopyResource(m_read[m_put % 3].Get(), m_target.Get());
    ctx->Flush(); // (so it's under way now, not with our next drawing)
    m_time[m_put % 3] = startCs;
    ++m_put;
    return true;
}

bool Grabber::Poll(ID3D11DeviceContext* ctx, std::vector<uint32_t>* rgba, int* startCs)
{
    if (m_got == m_put)
        return false;
    ID3D11Texture2D* t = m_read[m_got % 3].Get();
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx->Map(t, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m)))
        return false;
    rgba->resize(static_cast<size_t>(m_w) * m_h);
    for (int y = 0; y < m_h; ++y)
        std::memcpy(rgba->data() + static_cast<size_t>(y) * m_w, static_cast<const uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch, static_cast<size_t>(m_w) * 4);
    ctx->Unmap(t, 0);
    *startCs = m_time[m_got % 3];
    ++m_got;
    return true;
}

} // namespace gifrec
