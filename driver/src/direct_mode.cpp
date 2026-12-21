#include "direct_mode.h"

#include "frame_sink.h"
#include "log.h"
#include "vsync_clock.h"

#include <d3dcompiler.h>
#include <dxgi.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>

using Microsoft::WRL::ComPtr;

namespace fvr {

namespace {

const char* kShader = R"(
Texture2D layerTexture : register(t0);
SamplerState linearSampler : register(s0);
cbuffer Constants : register(b0)
{
    float4 uvRect;   // xy = top-left uv, zw = size
    float4 options;  // x = 1 to re-encode linear samples as sRGB; zw = the layer texture's size in pixels
    float4 fovX;     // foveation, x axis: srcStart, srcEnd, encStart, encEnd
    float4 fovY;     // same for y
};
struct VSOut { float4 pos : SV_Position; float2 enc : TEXCOORD0; };

// Encoded position -> real view position (fvr::proto::UnfoveateAxis).
float Unfoveate(float e, float4 f)
{
    if (e < f.z) return f.z > 0.0 ? e * (f.x / f.z) : f.x;
    if (e <= f.w) return f.x + (e - f.z) * ((f.y - f.x) / (f.w - f.z));
    return f.w < 1.0 ? f.y + (e - f.w) * ((1.0 - f.y) / (1.0 - f.w)) : f.y;
}

VSOut VS(uint id : SV_VertexID)
{
    // One triangle covering the eye's viewport; p = 0..1 across it.
    float2 p = float2((id << 1) & 2, id & 2);
    VSOut o;
    o.pos = float4(p.x * 2.0 - 1.0, 1.0 - p.y * 2.0, 0.0, 1.0);
    o.enc = p;
    return o;
}

float4 PS(VSOut i) : SV_Target
{
    // Each output pixel is a spot in the (foveated) video; find which part of the
    // eye's real view belongs there, then sample the layer at that spot.
    float2 view = float2(Unfoveate(i.enc.x, fovX), Unfoveate(i.enc.y, fovY));
    float2 uv = uvRect.xy + view * uvRect.zw;
    // Catmull-Rom (bicubic) instead of one bilinear read: in the sharp area the video is
    // about as dense as SteamVR's picture, and bilinear at a fractional offset blends each
    // pixel half into its neighbor there, softening text. 9 bilinear reads (the weights of
    // the middle two taps per axis folded into one read).
    float2 size = options.zw;
    float2 lo = uvRect.xy + 0.5 / size, hi = uvRect.xy + uvRect.zw - 0.5 / size; // this eye's part
    float2 sp = uv * size;
    float2 t1 = floor(sp - 0.5) + 0.5;
    float2 f = sp - t1;
    float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    float2 w3 = f * f * (-0.5 + 0.5 * f);
    float2 w12 = w1 + w2;
    float2 p0 = clamp((t1 - 1.0) / size, lo, hi);
    float2 p12 = clamp((t1 + w2 / w12) / size, lo, hi);
    float2 p3 = clamp((t1 + 2.0) / size, lo, hi);
    float4 c = layerTexture.SampleLevel(linearSampler, float2(p0.x, p0.y), 0) * (w0.x * w0.y)
             + layerTexture.SampleLevel(linearSampler, float2(p12.x, p0.y), 0) * (w12.x * w0.y)
             + layerTexture.SampleLevel(linearSampler, float2(p3.x, p0.y), 0) * (w3.x * w0.y)
             + layerTexture.SampleLevel(linearSampler, float2(p0.x, p12.y), 0) * (w0.x * w12.y)
             + layerTexture.SampleLevel(linearSampler, float2(p12.x, p12.y), 0) * (w12.x * w12.y)
             + layerTexture.SampleLevel(linearSampler, float2(p3.x, p12.y), 0) * (w3.x * w12.y)
             + layerTexture.SampleLevel(linearSampler, float2(p0.x, p3.y), 0) * (w0.x * w3.y)
             + layerTexture.SampleLevel(linearSampler, float2(p12.x, p3.y), 0) * (w12.x * w3.y)
             + layerTexture.SampleLevel(linearSampler, float2(p3.x, p3.y), 0) * (w3.x * w3.y);
    c = saturate(c); // (its small overshoot at hard edges)
    if (options.x > 0.5)
    {
        float3 lo = c.rgb * 12.92;
        float3 hi = 1.055 * pow(max(c.rgb, 0.0), 1.0 / 2.4) - 0.055;
        c.rgb = lerp(lo, hi, step(0.0031308, c.rgb));
    }
    return c;
}
)";

struct Constants
{
    float uvRect[4];
    float options[4];
    float fovX[4];
    float fovY[4];
};

// Which view to sample a layer texture through, and whether the result is linear
// (needs sRGB re-encoding, since the encoder expects sRGB-encoded 8-bit values).
void ViewFormatFor(DXGI_FORMAT f, DXGI_FORMAT* view, bool* encode)
{
    switch (f) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        *view = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB; *encode = true; return;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        *view = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB; *encode = true; return;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
        *view = DXGI_FORMAT_R16G16B16A16_FLOAT; *encode = true; return;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        *view = DXGI_FORMAT_R10G10B10A2_UNORM; *encode = false; return;
    default:
        *view = f; *encode = false; return; // plain UNORM: already sRGB-encoded values
    }
}

} // namespace

bool DirectModeCompositor::Init(FrameSink* sink, uint32_t outputWidth, uint32_t outputHeight)
{
    m_sink = sink;
    m_device = sink->Device();
    m_context = sink->Context();
    m_width = outputWidth & ~1u;
    m_height = outputHeight;
    for (SnapMemo& m : m_snapMemo) // (made for the old size)
        m.valid = false;
    return CreatePipeline();
}

void DirectModeCompositor::Shutdown()
{
    std::lock_guard l(m_mutex);
    m_textures.clear();
    m_sets.clear();
    m_layers.clear();
    m_syncTextures.clear();
    m_backbuffers.clear();
    m_targets.clear();
}

bool DirectModeCompositor::CreatePipeline()
{
    ComPtr<ID3DBlob> vsBlob, psBlob, errors;
    if (FAILED(D3DCompile(kShader, std::strlen(kShader), "compositor", nullptr, nullptr, "VS", "vs_5_0", 0, 0,
            &vsBlob, &errors)) ||
        FAILED(D3DCompile(kShader, std::strlen(kShader), "compositor", nullptr, nullptr, "PS", "ps_5_0", 0, 0,
            &psBlob, &errors))) {
        Log("compositor shader compile failed: %s", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
        return false;
    }
    m_device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_vs);
    m_device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &m_ps);

    D3D11_BUFFER_DESC cb{ sizeof(Constants), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE };
    m_device->CreateBuffer(&cb, nullptr, &m_constants);

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    m_device->CreateSamplerState(&sd, &m_sampler);

    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    m_device->CreateBlendState(&bd, &m_opaque);
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    m_device->CreateBlendState(&bd, &m_alphaBlend);

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    m_device->CreateRasterizerState(&rd, &m_raster);

    return m_vs && m_ps && m_constants && m_sampler && m_opaque && m_alphaBlend && m_raster;
}

void DirectModeCompositor::SetFoveation(float size, float density, FoveaSource source)
{
    std::lock_guard l(m_mutex); // Present reads these under the same lock
    m_fovSize = size;
    m_fovDensity = density;
    m_foveaSource = std::move(source);
}

// ---- swap texture sets (SteamVR renders into these) ----

void DirectModeCompositor::CreateSwapTextureSet(uint32_t pid, const SwapTextureSetDesc_t* desc, SwapTextureSet_t* out)
{
    std::lock_guard l(m_mutex);
    *out = {};
    const auto format = static_cast<DXGI_FORMAT>(desc->nFormat);
    DXGI_FORMAT viewFormat;
    bool encode;
    ViewFormatFor(format, &viewFormat, &encode);

    SwapSet set;
    set.pid = pid;
    // One of the three failing: the ones made so far go again (no set holds them) and the game gets no handles.
    auto undo = [&] {
        for (int j = 0; j < 3; ++j) {
            if (set.handles[j])
                m_textures.erase(set.handles[j]);
            out->rSharedTextureHandles[j] = 0;
        }
    };
    for (int i = 0; i < 3; ++i) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = desc->nWidth;
        td.Height = desc->nHeight;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = format;
        td.SampleDesc.Count = desc->nSampleCount ? desc->nSampleCount : 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        td.MiscFlags = D3D11_RESOURCE_MISC_SHARED;

        SwapTexture tex;
        HRESULT hr = m_device->CreateTexture2D(&td, nullptr, &tex.texture);
        if (FAILED(hr)) {
            Log("direct mode: swap texture %ux%u format %d failed (0x%08lx)", td.Width, td.Height, format,
                static_cast<unsigned long>(hr));
            undo();
            return;
        }
        if (td.SampleDesc.Count == 1) {
            D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
            sv.Format = viewFormat;
            sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            sv.Texture2D.MipLevels = 1;
            m_device->CreateShaderResourceView(tex.texture.Get(), &sv, &tex.srv);
        }
        tex.encodeToSrgb = encode;

        ComPtr<IDXGIResource> res;
        HANDLE shared = nullptr;
        tex.texture.As(&res);
        if (!res || FAILED(res->GetSharedHandle(&shared))) {
            undo();
            return;
        }
        const auto handle = reinterpret_cast<vr::SharedTextureHandle_t>(shared);
        set.handles[i] = handle;
        out->rSharedTextureHandles[i] = handle;
        m_textures.emplace(handle, std::move(tex));
    }
    m_sets.push_back(set);
    Log("direct mode: texture set for pid %u: %ux%u format %d x%u", pid, desc->nWidth, desc->nHeight, format,
        desc->nSampleCount);
}

void DirectModeCompositor::DestroySwapTextureSet(vr::SharedTextureHandle_t handle)
{
    std::lock_guard l(m_mutex);
    for (auto it = m_sets.begin(); it != m_sets.end(); ++it) {
        if (std::find(std::begin(it->handles), std::end(it->handles), handle) != std::end(it->handles)) {
            for (auto h : it->handles)
                m_textures.erase(h);
            m_sets.erase(it);
            return;
        }
    }
}

void DirectModeCompositor::DestroyAllSwapTextureSets(uint32_t pid)
{
    std::lock_guard l(m_mutex);
    for (auto it = m_sets.begin(); it != m_sets.end();) {
        if (it->pid == pid) {
            for (auto h : it->handles)
                m_textures.erase(h);
            it = m_sets.erase(it);
        } else {
            ++it;
        }
    }
}

void DirectModeCompositor::GetNextSwapTextureSetIndex(vr::SharedTextureHandle_t handles[2], uint32_t (*indices)[2])
{
    std::lock_guard l(m_mutex);
    for (int eye = 0; eye < 2; ++eye) {
        (*indices)[eye] = 0;
        for (const SwapSet& s : m_sets) {
            for (uint32_t i = 0; i < 3; ++i) {
                if (s.handles[i] == handles[eye])
                    (*indices)[eye] = (i + 1) % 3;
            }
        }
    }
}

// ---- per-frame composition ----

void DirectModeCompositor::SubmitLayer(const SubmitLayerPerEye_t (&perEye)[2])
{
    std::lock_guard l(m_mutex);
    if (m_layers.size() >= 16)
        return;
    Layer layer;
    for (int eye = 0; eye < 2; ++eye) {
        layer.texture[eye] = perEye[eye].hTexture;
        layer.bounds[eye] = perEye[eye].bounds;
    }
    layer.pose = perEye[0].mHmdPose;
    m_layers.push_back(layer);
}

void DirectModeCompositor::DrawLayerEye(const SwapTexture& tex, const vr::VRTextureBounds_t& b, int eye, bool blend)
{
    if (!tex.srv)
        return;

    D3D11_MAPPED_SUBRESOURCE mapped;
    if (SUCCEEDED(m_context->Map(m_constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        const proto::EyeFoveation& f = m_foveation[eye == 0 ? 0 : 1];
        D3D11_TEXTURE2D_DESC td{};
        if (tex.texture)
            tex.texture->GetDesc(&td);
        Constants c{ { b.uMin, b.vMin, b.uMax - b.uMin, b.vMax - b.vMin },
            { tex.encodeToSrgb ? 1.0f : 0.0f, 0, static_cast<float>(std::max(1u, td.Width)), static_cast<float>(std::max(1u, td.Height)) },
            { f.srcStartX, f.srcEndX, f.encStartX, f.encEndX }, { f.srcStartY, f.srcEndY, f.encStartY, f.encEndY } };
        std::memcpy(mapped.pData, &c, sizeof(c));
        m_context->Unmap(m_constants.Get(), 0);
    }

    D3D11_VIEWPORT vp{};
    vp.TopLeftX = eye == 0 ? 0.0f : static_cast<float>(m_width / 2);
    vp.Width = static_cast<float>(m_width / 2);
    vp.Height = static_cast<float>(m_height);
    vp.MaxDepth = 1.0f;
    m_context->RSSetViewports(1, &vp);
    m_context->OMSetBlendState(blend ? m_alphaBlend.Get() : m_opaque.Get(), nullptr, 0xFFFFFFFF);
    ID3D11ShaderResourceView* srv = tex.srv.Get();
    m_context->PSSetShaderResources(0, 1, &srv);
    m_context->Draw(3, 0);
}

void DirectModeCompositor::Present(vr::SharedTextureHandle_t syncTexture)
{
    const double entered = VsyncClock::Now();
    std::lock_guard l(m_mutex);
    thread_local std::vector<Layer> layers; // (kept: its storage goes back to m_layers, no allocation per frame)
    layers.clear();
    layers.swap(m_layers);

    // SteamVR signals "all layers finished rendering" through this texture's keyed mutex.
    ComPtr<IDXGIKeyedMutex> sync;
    if (syncTexture) {
        auto it = m_syncTextures.find(syncTexture);
        if (it == m_syncTextures.end()) {
            ComPtr<ID3D11Texture2D> t;
            if (SUCCEEDED(m_device->OpenSharedResource(reinterpret_cast<HANDLE>(syncTexture), IID_PPV_ARGS(&t))))
                it = m_syncTextures.emplace(syncTexture, t).first;
        }
        if (it != m_syncTextures.end())
            it->second.As(&sync);
    }
    const double acquireStart = VsyncClock::Now();
    if (sync && sync->AcquireSync(0, 100) != S_OK)
        return;
    const double acquired = VsyncClock::Now();

    uint16_t centers[4] = {};
    int slot = -1;
    ID3D11Texture2D* target = BeginPacking(&slot, centers);
    const double setUp = VsyncClock::Now();
    double drawn = setUp;
    if (target) {
        // First layer is the scene; later ones (dashboard, overlays) blend on top.
        for (size_t i = 0; i < layers.size(); ++i) {
            for (int eye = 0; eye < 2; ++eye) {
                auto tex = m_textures.find(layers[i].texture[eye]);
                if (tex != m_textures.end())
                    DrawLayerEye(tex->second, layers[i].bounds[eye], eye, i > 0);
            }
        }
        drawn = VsyncClock::Now();
        EndPacking();
    }
    if (sync)
        sync->ReleaseSync(0);
    // How long SteamVR's frame handoff took on our side (logged with PostPresent's stats).
    const double released = VsyncClock::Now();
    m_timing.lockWait = std::max(m_timing.lockWait, acquireStart - entered);
    m_timing.acquire = std::max(m_timing.acquire, acquired - acquireStart);
    // Which part of a long hold was slow (fovea + slot, the draw calls, or letting go), and how
    // often it happens: the worst case alone can't tell one bad frame in 900 from many.
    const double hold = released - acquired;
    if (hold > m_timing.hold) {
        m_timing.hold = hold;
        m_timing.holdSetup = setUp - acquired;
        m_timing.holdDraw = drawn - setUp;
        m_timing.holdEnd = released - drawn;
    }
    constexpr double kLongHold = 0.005;
    if (hold > kLongHold)
        ++m_timing.longHolds;
    if (m_timing.lastPresent > 0)
        m_timing.gap = std::max(m_timing.gap, entered - m_timing.lastPresent);
    m_timing.lastPresent = entered;

    if (!m_loggedFormats && !layers.empty()) {
        m_loggedFormats = true;
        Log("direct mode: first frame with %zu layer(s)", layers.size());
    }

    if (target) {
        uint64_t trackingTime = 0;
        if (!layers.empty() && m_matchPose)
            trackingTime = m_matchPose(layers[0].pose);
        // (Not counted while nothing is encoded: with no headset there are no samples to match.)
        if (trackingTime == 0 && !m_sink->Paused() && ++m_unmatchedFrames % 300 == 1)
            Log("direct mode: couldn't match a frame's render pose to a headset sample (%llu so far)",
                static_cast<unsigned long long>(m_unmatchedFrames));
        m_sink->EndFrame(slot, ++m_frameCounter, trackingTime, centers);
    }
}

// The headset draws its eye picture (eyeDisplay pixels across) from the video (eyeW pixels
// across) with bilinear filtering. In the sharp area the two are 1:1, so if the headset's
// pixel centers land on the video's pixel centers that copy is lossless; half a pixel off,
// it blurs every pixel into its neighbor. Moves the center by up to ~1/1000 (under a pixel
// of the headset's picture) to the quantized value that lines them up where the eye looks.
uint16_t DirectModeCompositor::SnapCenter(uint16_t q, bool xAxis) const
{
    if (m_fovDensity <= 1.0f)
        return q;
    for (const SnapMemo& m : m_snapMemo)
        if (m.valid && m.q == q && m.x == xAxis && m.size == m_fovSize && m.density == m_fovDensity)
            return m.out;
    const uint16_t found = SnapSearch(q, xAxis);
    m_snapMemo[m_snapNext] = { q, found, xAxis, true, m_fovSize, m_fovDensity };
    m_snapNext = (m_snapNext + 1) % 4;
    return found;
}

uint16_t DirectModeCompositor::SnapSearch(uint16_t q, bool xAxis) const
{
    const float enc = static_cast<float>(xAxis ? m_width / 2 : m_height);
    const float disp = static_cast<float>((static_cast<uint32_t>(enc * m_fovDensity) + 1) & ~1u); // as BuildStreamConfig
    const float gaze = std::floor(proto::DequantizeCenter(q) * disp) + 0.5f; // the headset pixel looked at
    uint16_t best = q;
    float bestErr = 1.0f;
    for (int d = -90; d <= 90; ++d) {
        const int cand = static_cast<int>(q) + d;
        if (cand < 0 || cand > 65535)
            continue;
        float s0, s1, e0, e1;
        proto::MakeFoveationAxis(proto::DequantizeCenter(static_cast<uint16_t>(cand)), m_fovSize, m_fovDensity, &s0, &s1, &e0, &e1);
        const float x = proto::FoveateAxis(gaze / disp, s0, s1, e0, e1) * enc - 0.5f; // in video pixels, 0 = a pixel center
        const float err = std::abs(x - std::round(x));
        if (err < bestErr - 1e-4f) {
            bestErr = err;
            best = static_cast<uint16_t>(cand);
        }
    }
    return best;
}

ID3D11Texture2D* DirectModeCompositor::BeginPacking(int* slot, uint16_t centers[4])
{
    // Where this frame's sharp area goes. Quantized first: the headset rebuilds the exact
    // same packing from the numbers in the video packets.
    if (m_foveaSource) {
        float c[4];
        m_foveaSource(c);
        for (int i = 0; i < 4; ++i)
            centers[i] = SnapCenter(proto::QuantizeCenter(c[i]), i % 2 == 0);
        for (int eye = 0; eye < 2; ++eye)
            m_foveation[eye] = proto::MakeEyeFoveation(proto::DequantizeCenter(centers[eye * 2]),
                proto::DequantizeCenter(centers[eye * 2 + 1]), m_fovSize, m_fovDensity);
    }

    ID3D11Texture2D* target = m_sink->BeginFrame(m_width, m_height, slot);
    if (target) {
        auto rt = m_targets.find(target);
        if (rt == m_targets.end()) {
            ComPtr<ID3D11RenderTargetView> rtv;
            m_device->CreateRenderTargetView(target, nullptr, &rtv);
            rt = m_targets.emplace(target, rtv).first;
        }
        const float black[4] = { 0, 0, 0, 1 };
        ID3D11RenderTargetView* rtv = rt->second.Get();
        m_context->ClearRenderTargetView(rtv, black);
        m_context->OMSetRenderTargets(1, &rtv, nullptr);
        m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        m_context->IASetInputLayout(nullptr);
        m_context->VSSetShader(m_vs.Get(), nullptr, 0);
        m_context->PSSetShader(m_ps.Get(), nullptr, 0);
        ID3D11Buffer* cb = m_constants.Get();
        m_context->VSSetConstantBuffers(0, 1, &cb);
        m_context->PSSetConstantBuffers(0, 1, &cb);
        ID3D11SamplerState* s = m_sampler.Get();
        m_context->PSSetSamplers(0, 1, &s);
        m_context->RSSetState(m_raster.Get());
    }
    return target;
}

void DirectModeCompositor::EndPacking()
{
    ID3D11ShaderResourceView* none = nullptr;
    m_context->PSSetShaderResources(0, 1, &none);
    m_context->OMSetRenderTargets(0, nullptr, nullptr);
}

void DirectModeCompositor::PresentComposited(vr::SharedTextureHandle_t backbuffer, uint64_t trackingTime)
{
    std::lock_guard l(m_mutex);
    auto it = m_backbuffers.find(backbuffer);
    if (it == m_backbuffers.end()) {
        // SteamVR cycles through a few backbuffers; open each once.
        Backbuffer bb;
        if (FAILED(m_device->OpenSharedResource(reinterpret_cast<HANDLE>(backbuffer), IID_PPV_ARGS(&bb.tex.texture)))) {
            Log("virtual display: couldn't open SteamVR's backbuffer");
            return;
        }
        D3D11_TEXTURE2D_DESC desc;
        bb.tex.texture->GetDesc(&desc);
        DXGI_FORMAT viewFormat;
        ViewFormatFor(desc.Format, &viewFormat, &bb.tex.encodeToSrgb);
        D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = viewFormat;
        sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sv.Texture2D.MipLevels = 1;
        m_device->CreateShaderResourceView(bb.tex.texture.Get(), &sv, &bb.tex.srv);
        bb.tex.texture.As(&bb.mutex);
        Log("virtual display: backbuffer %ux%u format %d%s", desc.Width, desc.Height, static_cast<int>(desc.Format),
            bb.mutex ? ", keyed mutex" : "");
        it = m_backbuffers.emplace(backbuffer, std::move(bb)).first;
    }
    Backbuffer& bb = it->second;
    if (bb.mutex && bb.mutex->AcquireSync(0, 10) != S_OK) {
        if (++m_backbufferBusy % 90 == 1)
            Log("virtual display: backbuffer still busy, skipped %llu frame(s)", static_cast<unsigned long long>(m_backbufferBusy));
        return;
    }
    uint16_t centers[4] = {};
    int slot = -1;
    ID3D11Texture2D* target = BeginPacking(&slot, centers);
    if (target) {
        // Side by side: left eye in the left half, right eye in the right half.
        const vr::VRTextureBounds_t half[2] = { { 0.0f, 0.0f, 0.5f, 1.0f }, { 0.5f, 0.0f, 1.0f, 1.0f } };
        for (int eye = 0; eye < 2; ++eye)
            DrawLayerEye(bb.tex, half[eye], eye, false);
        EndPacking();
    }
    if (bb.mutex)
        bb.mutex->ReleaseSync(0);
    if (target)
        m_sink->EndFrame(slot, ++m_frameCounter, trackingTime, centers);
}

void DirectModeCompositor::PostPresent(const Throttling_t*)
{
    // Pace SteamVR to the (simulated) display refresh. A frame that came in late isn't held
    // back to the vsync after: SteamVR is already handing over the next one.
    if (m_pace && !m_pace())
        ++m_lateFrames;
    if (++m_pacedFrames % 900 == 0) { // ~10 s
        std::lock_guard l(m_mutex);
        Log("direct mode, last 900 frames: %llu handed over early in the vsync interval; worst case: "
            "%.1f ms waiting for our lock, %.1f ms to take the frame, %.1f ms holding it (%.1f setting up, %.1f drawing, "
            "%.1f letting go), %.1f ms between frames; %u frames held over 5 ms",
            static_cast<unsigned long long>(m_lateFrames), m_timing.lockWait * 1e3, m_timing.acquire * 1e3,
            m_timing.hold * 1e3, m_timing.holdSetup * 1e3, m_timing.holdDraw * 1e3, m_timing.holdEnd * 1e3,
            m_timing.gap * 1e3, m_timing.longHolds);
        m_lateFrames = 0;
        const double last = m_timing.lastPresent;
        m_timing = {};
        m_timing.lastPresent = last;
    }
}

} // namespace fvr
