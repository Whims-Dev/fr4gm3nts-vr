// Setup shared by every mode (D3D11 device, SteamVR init, the logo) and one ImGui frame (RenderTo).

#include "panel.h"
#include "imgui_internal.h"
#include "thumbs.h"

#include <map>

namespace panel {

bool CreateDevice(ComPtr<ID3D11Device>* device, ComPtr<ID3D11DeviceContext>* context)
{
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0 };
    return SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 1, D3D11_SDK_VERSION,
        device->GetAddressOf(), nullptr, context->GetAddressOf()));
}

bool InitVr(vr::EVRApplicationType type, int attempts)
{
    for (int i = 0; i < attempts; ++i) {
        vr::EVRInitError err = vr::VRInitError_None;
        vr::VR_Init(&err, type);
        if (err == vr::VRInitError_None)
            return true;
        if (i + 1 < attempts)
            Sleep(1000);
    }
    return false;
}

// A small RGBA texture from pixels (0xAABBGGRR).
static ComPtr<ID3D11ShaderResourceView> MakeTexture(ID3D11Device* device, int w, int h, const std::vector<uint32_t>& pixels)
{
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{ pixels.data(), static_cast<UINT>(w * 4), 0 };
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    if (SUCCEEDED(device->CreateTexture2D(&td, &init, tex.GetAddressOf())))
        device->CreateShaderResourceView(tex.Get(), nullptr, srv.GetAddressOf());
    return srv;
}

// ---- Icons computed from shapes (signed distances on a 24-unit grid, like the mockups' SVGs),
// rendered once into small white textures and drawn tinted. Unlike ImDrawList strokes they get
// round joins, smooth knobs and real cut-outs (the soundboard icon's mask).
ImTextureID g_iconSoundboard = 0, g_iconSoundboardBig = 0, g_iconControllers = 0, g_iconAddons = 0;

namespace {

struct V2
{
    float x, y;
};
float Len(float x, float y) { return std::sqrt(x * x + y * y); }
float SdCircle(V2 p, V2 c, float r) { return Len(p.x - c.x, p.y - c.y) - r; }
float SdBox(V2 p, V2 a, V2 b, float r) // rounded box from corner a to corner b
{
    const float cx = (a.x + b.x) * 0.5f, cy = (a.y + b.y) * 0.5f, hx = (b.x - a.x) * 0.5f - r, hy = (b.y - a.y) * 0.5f - r;
    const float qx = std::fabs(p.x - cx) - hx, qy = std::fabs(p.y - cy) - hy;
    return Len(std::max(qx, 0.0f), std::max(qy, 0.0f)) + std::min(std::max(qx, qy), 0.0f) - r;
}
float SdSeg(V2 p, V2 a, V2 b)
{
    const float bx = b.x - a.x, by = b.y - a.y, px = p.x - a.x, py = p.y - a.y;
    const float t = std::clamp((px * bx + py * by) / (bx * bx + by * by), 0.0f, 1.0f);
    return Len(px - bx * t, py - by * t);
}
float SdArc(V2 p, V2 c, float r, float a0, float a1) // distance to an arc (angles in screen space, a0 < a1)
{
    const float a = std::atan2(p.y - c.y, p.x - c.x);
    if (a >= a0 && a <= a1)
        return std::fabs(Len(p.x - c.x, p.y - c.y) - r);
    return std::min(Len(p.x - c.x - r * std::cos(a0), p.y - c.y - r * std::sin(a0)), Len(p.x - c.x - r * std::cos(a1), p.y - c.y - r * std::sin(a1)));
}
float SdPoly(V2 p, const V2* v, int n) // signed distance to a polygon (negative inside)
{
    float d = 1e9f;
    bool inside = false;
    for (int i = 0, j = n - 1; i < n; j = i++) {
        d = std::min(d, SdSeg(p, v[j], v[i]));
        if ((v[i].y > p.y) != (v[j].y > p.y) && p.x < (v[j].x - v[i].x) * (p.y - v[i].y) / (v[j].y - v[i].y) + v[i].x)
            inside = !inside;
    }
    return inside ? -d : d;
}
float SMin(float a, float b, float k) // smooth union
{
    const float h = std::clamp(0.5f + 0.5f * (b - a) / k, 0.0f, 1.0f);
    return b + (a - b) * h - k * h * (1 - h);
}
float SMax(float a, float b, float k) { return -SMin(-a, -b, k); }

// Renders alpha(p, unitsPerPixel) over a size x size texture of the 24-unit grid.
template <class F>
ImTextureID MakeIcon(ID3D11Device* device, int size, F alpha)
{
    static std::vector<ComPtr<ID3D11ShaderResourceView>> keep; // live as long as the app
    std::vector<uint32_t> px(static_cast<size_t>(size) * size);
    const float upp = 24.0f / size;
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x) {
            const float a = std::clamp(alpha(V2{ (x + 0.5f) * upp, (y + 0.5f) * upp }, upp), 0.0f, 1.0f);
            px[static_cast<size_t>(y) * size + x] = (static_cast<uint32_t>(a * 255.0f + 0.5f) << 24) | 0x00FFFFFF;
        }
    keep.push_back(MakeTexture(device, size, size, px));
    return keep.back() ? reinterpret_cast<ImTextureID>(keep.back().Get()) : 0;
}
// Coverage of a shape with signed distance d (antialiased over one pixel).
float Cover(float d, float upp) { return std::clamp(0.5f - d / upp, 0.0f, 1.0f); }

void MakeIcons(ID3D11Device* device)
{
    // Soundboard: the 2x2 pad grid at 55%, cut out 2.5 units around a speaker and two sound
    // waves drawn over the whole of it (soundboard mockup: mask stroke 5).
    auto soundboard = [](V2 p, float upp) {
        const V2 speaker[] = { { 5, 9.4f }, { 8, 9.4f }, { 12.2f, 5.8f }, { 12.2f, 18.2f }, { 8, 14.6f }, { 5, 14.6f } };
        const float dSpeaker = SdPoly(p, speaker, 6);
        const float dWaves = std::min(SdArc(p, { 12.5f, 12 }, 4.1f, -0.785f, 0.785f), SdArc(p, { 12.59f, 12 }, 8.0f, -0.775f, 0.775f));
        float grid = 1e9f;
        for (int i = 0; i < 4; ++i) {
            const float x = i % 2 ? 13.0f : 1.5f, y = i / 2 ? 13.0f : 1.5f;
            grid = std::min(grid, SdBox(p, { x, y }, { x + 9.5f, y + 9.5f }, 2.5f));
        }
        const float cut = std::min(dSpeaker - 2.5f, dWaves - 2.5f); // inside the cut-out where < 0
        const float gridA = 0.55f * Cover(grid, upp) * (1.0f - Cover(cut, upp));
        const float front = std::max(Cover(dSpeaker - 0.6f, upp), Cover(dWaves - 1.0f, upp));
        return std::max(front, gridA);
    };
    g_iconSoundboard = MakeIcon(device, 64, soundboard);
    g_iconSoundboardBig = MakeIcon(device, 128, soundboard); // its tile on the Buttons card
    // Controllers: a Quest-style motion controller (no ring, like the Quest Pro's / Quest 3's),
    // solid: a rounded head with the thumbstick and two buttons cut out, on an angled handle.
    g_iconControllers = MakeIcon(device, 64, [](V2 p, float upp) {
        constexpr float kScale = 1.15f; // drawn a bit bigger than its 24-unit design, to match the other tabs' weight
        p = { 12.3f + (p.x - 12.0f) / kScale, 13.0f + (p.y - 12.0f) / kScale }; // (and centered)
        upp /= kScale;
        const float k = Len((p.x - 13.2f) / 6.2f, (p.y - 8.4f) / 4.6f);
        const float head = (k - 1.0f) * 4.6f; // (an ellipse, near enough)
        const float handle = SdSeg(p, { 11.2f, 11.0f }, { 8.0f, 20.0f }) - 2.6f;
        const float body = SMin(head, handle, 2.2f);
        // The thumbstick and buttons are on the head's face, seen at an angle: foreshortened
        // ellipses tilted with it, not circles.
        auto face = [&](V2 c, float r, float squash) {
            constexpr float kFaceTilt = -0.25f;
            const float dx = p.x - c.x, dy = p.y - c.y, cs = std::cos(kFaceTilt), sn = std::sin(kFaceTilt);
            const float u = dx * cs + dy * sn, v = -dx * sn + dy * cs;
            return (Len(u / r, v / (r * squash)) - 1.0f) * r * squash;
        };
        // (the stick only a little: squashed harder it looked stretched)
        const float holes = std::min({ std::fabs(face({ 12.5f, 8.4f }, 1.7f, 0.85f)) - 0.55f, face({ 16.0f, 7.1f }, 1.2f, 0.75f),
            face({ 16.5f, 10.0f }, 1.2f, 0.75f) });
        return Cover(std::max(body, -holes), upp);
    });
    // Add-ons: a solid puzzle piece (an outline pinches the knobs off at this size): round knobs
    // on top and right with smooth necks, a matching notch on the left.
    g_iconAddons = MakeIcon(device, 64, [](V2 p, float upp) {
        p.x += 0.6f; // center it
        p.y += 0.4f;
        float piece = SdBox(p, { 4.0f, 8.5f }, { 17.0f, 21.0f }, 2.0f);
        piece = SMin(piece, SdCircle(p, { 10.5f, 6.4f }, 3.0f), 0.9f);
        piece = SMin(piece, SdCircle(p, { 19.1f, 14.75f }, 3.0f), 0.9f);
        piece = SMax(piece, -SdCircle(p, { 4.0f, 14.75f }, 2.6f), 0.9f);
        return Cover(piece, upp);
    });
}

} // namespace

void LoadLogo(ID3D11Device* device, Ui& ui)
{
    static ComPtr<ID3D11ShaderResourceView> keep; // lives as long as the app
    keep = LoadTexture(device, ExeDir() / L"fvr_settings_logo.png", &ui.logoSize);
    ui.logo = keep ? reinterpret_cast<ImTextureID>(keep.Get()) : 0;

    // The two tiles behind the wrist look: 576 bytes of halftone dot, 64 KB of static.
    static ComPtr<ID3D11ShaderResourceView> dots, noise;
    std::vector<uint32_t> px(12 * 12);
    for (int y = 0; y < 12; ++y)
        for (int x = 0; x < 12; ++x) {
            const float d = std::hypot(x - 5.5f, y - 5.5f);
            const uint32_t a = static_cast<uint32_t>(std::clamp((2.5f - d) / 1.2f, 0.0f, 1.0f) * 255.0f);
            px[y * 12 + x] = (a << 24) | 0x00FFFFFF;
        }
    dots = MakeTexture(device, 12, 12, px);
    ui.texDots = dots ? reinterpret_cast<ImTextureID>(dots.Get()) : 0;
    px.assign(128 * 128, 0);
    uint32_t seed = 12345;
    for (uint32_t& p : px) {
        seed = seed * 1664525u + 1013904223u;
        const uint32_t g = seed >> 24;
        seed = seed * 1664525u + 1013904223u;
        const uint32_t v = seed >> 24; // speckle: more than half the texels are see-through, the rest are gray specks
        const uint32_t a = v > 120 ? std::min<uint32_t>(255, (v - 120) * 255 / 135 + 40) : 0;
        p = (a << 24) | (g << 16) | (g << 8) | g;
    }
    noise = MakeTexture(device, 128, 128, px);
    ui.texNoise = noise ? reinterpret_cast<ImTextureID>(noise.Get()) : 0;
    MakeIcons(device);
}

void SetMediaArt(ID3D11Device* device, Ui& ui, const std::shared_ptr<const media::Art>& art)
{
    static ComPtr<ID3D11ShaderResourceView> keep; // one cover at a time (64 KB)
    static std::shared_ptr<const media::Art> shown; // held, so a new cover can't reuse its address
    if (art == shown)
        return;
    shown = art;
    keep = art && device ? MakeTexture(device, media::kArtSize, media::kArtSize, art->pixels) : nullptr;
    ui.texArt = keep ? reinterpret_cast<ImTextureID>(keep.Get()) : 0;
}

// Thumbnails (thumbs.h) as textures, made on first use and let go when not drawn for a while.
static ComPtr<ID3D11Device> g_thumbDevice;

namespace {
struct ThumbTex { std::shared_ptr<const media::Picture> pic; ComPtr<ID3D11ShaderResourceView> srv; double used = 0; int frame = -1; };
std::map<std::string, ThumbTex> g_thumbCache;
} // namespace

// Lets go of thumbnails not drawn lately. From the main loop (it used to run only when some thumbnail had
// loaded and was drawn, so a big photo or GIF could stay in memory, with its texture, after its card closed).
void SweepThumbTextures()
{
    const double now = media::SteadyNow();
    for (auto it = g_thumbCache.begin(); it != g_thumbCache.end();)
        it = now - it->second.used > (it->first.rfind("big:", 0) == 0 ? 10.0 : it->first.rfind("web:", 0) == 0 ? 60.0 : 30.0) ? g_thumbCache.erase(it) : std::next(it);
}

ImTextureID ThumbTexture(const std::string& url, const media::Picture** picture)
{
    if (picture)
        *picture = nullptr;
    auto& cache = g_thumbCache;
    const double now = media::SteadyNow();
    const std::shared_ptr<const media::Picture> pic = thumbs::Get(url);
    if (!pic || !g_thumbDevice)
        return 0;
    ThumbTex& t = cache[url];
    if (t.pic != pic) {
        t.pic = pic;
        t.frame = -1;
        if (pic->frames.empty()) {
            t.srv = MakeTexture(g_thumbDevice.Get(), pic->width, pic->height, pic->pixels);
        } else { // animated: one texture, its pixels swapped as the frames go by
            D3D11_TEXTURE2D_DESC td{};
            td.Width = pic->width;
            td.Height = pic->height;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA init{ pic->frames[0].data(), static_cast<UINT>(pic->width * 4), 0 };
            ComPtr<ID3D11Texture2D> tex;
            t.srv = nullptr;
            if (SUCCEEDED(g_thumbDevice->CreateTexture2D(&td, &init, tex.GetAddressOf())))
                g_thumbDevice->CreateShaderResourceView(tex.Get(), nullptr, t.srv.GetAddressOf());
            t.frame = 0;
        }
    }
    if (!pic->frames.empty() && pic->totalMs > 0 && t.srv) { // which frame now (looping), put in if it changed
        int at = static_cast<int>(std::fmod(now * 1000.0, static_cast<double>(pic->totalMs))), f = 0;
        while (f + 1 < static_cast<int>(pic->delaysMs.size()) && at >= pic->delaysMs[f])
            at -= pic->delaysMs[f++];
        if (f != t.frame) {
            t.frame = f;
            ComPtr<ID3D11Resource> res;
            ComPtr<ID3D11DeviceContext> ctx;
            t.srv->GetResource(res.GetAddressOf());
            g_thumbDevice->GetImmediateContext(ctx.GetAddressOf());
            ctx->UpdateSubresource(res.Get(), 0, nullptr, pic->frames[f].data(), static_cast<UINT>(pic->width * 4), 0);
        }
    }
    t.used = now;
    if (picture)
        *picture = pic.get();
    return t.srv ? reinterpret_cast<ImTextureID>(t.srv.Get()) : 0;
}

static ID3D11DeviceContext* g_tileContext = nullptr;
static ComPtr<ID3D11SamplerState> g_wrapSampler;

void UseWrapSampler(const ImDrawList*, const ImDrawCmd*)
{
    if (g_tileContext && g_wrapSampler)
        g_tileContext->PSSetSamplers(0, 1, g_wrapSampler.GetAddressOf());
}

bool TilingReady()
{
    return g_wrapSampler != nullptr;
}

// Thumbstick scrolling: the nearest window under the laser that scrolls (cards and tiles pass it
// on to the page), by the same step as ImGui's wheel, keeping the part of a pixel ImGui would round
// away (the stick sends tiny steps; rounded each frame, slow scrolling never moved).
static void ScrollUnderPointer(float wheel)
{
    static ImGuiID lastWindow = 0;
    static float remainder = 0;
    if (wheel == 0)
        return;
    ImGuiWindow* w = GImGui->HoveredWindow;
    while (w && (w->Flags & ImGuiWindowFlags_ChildWindow) && (w->ScrollMax.y <= 0 || (w->Flags & ImGuiWindowFlags_NoScrollWithMouse)))
        w = w->ParentWindow;
    if (!w || w->ScrollMax.y <= 0 || (w->Flags & ImGuiWindowFlags_NoScrollWithMouse))
        return;
    if (w->ID != lastWindow) {
        lastWindow = w->ID;
        remainder = 0;
    }
    const float step = ImTrunc(ImMin(5 * w->FontRefSize, w->InnerRect.GetHeight() * 0.67f));
    const float target = ImClamp(w->Scroll.y + remainder - wheel * step, 0.0f, w->ScrollMax.y);
    ImGui::SetScrollY(w, target);
    remainder = target - std::round(target);
}

// One ImGui frame: the panel (into `rtv`, if given) and the wrist display (into `hudRtv`, if
// given). `drawPanel` false skips the panel's UI when only the wrist display needs drawing.
void RenderTo(ID3D11DeviceContext* context, ID3D11RenderTargetView* rtv, DriverLink& link, Ui& ui,
    ID3D11RenderTargetView* hudRtv, bool drawPanel, ID3D11RenderTargetView* const* cardRtvs, ID3D11RenderTargetView* pullRtv)
{
    if (!g_thumbDevice)
        context->GetDevice(g_thumbDevice.GetAddressOf());
    if (!g_wrapSampler) {
        ComPtr<ID3D11Device> device;
        context->GetDevice(device.GetAddressOf());
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
        sd.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (device)
            device->CreateSamplerState(&sd, g_wrapSampler.GetAddressOf());
    }
    g_tileContext = context;
    ImGui_ImplDX11_NewFrame();
    ImGui::NewFrame();
    if (drawPanel) {
        ScrollUnderPointer(ui.wheel);
        ui.wheel = 0;
        DrawPanel(link, ui);
    }
    ui.buttonTiles.clear();
    ui.addonButtons.clear(); // re-recorded as the wrist display and cards draw
    // FVR_DRAWSTATS=1: log what building the wrist display and cards costs (CPU time, vertices, draw calls).
    static const bool drawStats = std::getenv("FVR_DRAWSTATS") != nullptr;
    LARGE_INTEGER t0{}, t1{}, freq{};
    if (drawStats) {
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&t0);
    }
    DrawHudWindow(ui);
    for (int k = 0; k < kCardCount; ++k)
        DrawCardWindow(ui, k);
    DrawPullWindow(ui);
    DrawExtraWindows(ui);
    if (drawStats) {
        QueryPerformanceCounter(&t1);
        int vtx = 0, idx = 0, cmds = 0;
        auto count = [&](const ImDrawList* l) {
            if (l) {
                vtx += l->VtxBuffer.Size;
                idx += l->IdxBuffer.Size;
                cmds += l->CmdBuffer.Size;
            }
        };
        count(ui.hudList);
        for (const Ui::CardView& c : ui.cards)
            count(c.list);
        Log("drawstats: build %.3f ms, wrist+cards %d vertices %d indices %d draw calls", (t1.QuadPart - t0.QuadPart) * 1000.0 / freq.QuadPart, vtx, idx, cmds);
    }
    ImGui::Render();
    ImDrawData* all = ImGui::GetDrawData();
    if (rtv) {
        ImDrawData panelData; // everything but the wrist display
        panelData.Valid = true;
        panelData.DisplayPos = all->DisplayPos;
        panelData.DisplaySize = all->DisplaySize;
        panelData.FramebufferScale = all->FramebufferScale;
        panelData.OwnerViewport = all->OwnerViewport;
        panelData.Textures = all->Textures;
        for (ImDrawList* list : all->CmdLists)
            if (list != ui.hudList && list != ui.pull.list && std::none_of(ui.extras.begin(), ui.extras.end(), [&](const Extra& e) { return e.list == list; }) && std::none_of(std::begin(ui.cards), std::end(ui.cards), [&](const Ui::CardView& c) { return c.list == list; }))
                panelData.AddDrawList(list);
        const float clear[4] = { col::Bg.x, col::Bg.y, col::Bg.z, 1.0f };
        context->OMSetRenderTargets(1, &rtv, nullptr);
        context->ClearRenderTargetView(rtv, clear);
        ImGui_ImplDX11_RenderDrawData(&panelData);
    }
    if (hudRtv) {
        ImDrawData hudData;
        hudData.Valid = true;
        hudData.DisplayPos = ImVec2(kHudX, 0);
        hudData.DisplaySize = ImVec2(static_cast<float>(kHudWidth), static_cast<float>(kHudHeight));
        hudData.FramebufferScale = ImVec2(1, 1);
        hudData.OwnerViewport = all->OwnerViewport;
        hudData.Textures = all->Textures;
        if (ui.hudList)
            hudData.AddDrawList(ui.hudList);
        const float clear[4] = { 0, 0, 0, 0 }; // transparent around the card
        context->OMSetRenderTargets(1, &hudRtv, nullptr);
        context->ClearRenderTargetView(hudRtv, clear);
        ImGui_ImplDX11_RenderDrawData(&hudData);
    }
    for (int k = 0; cardRtvs && k < kCardCount; ++k) {
        ID3D11RenderTargetView* target = cardRtvs[k];
        if (!target)
            continue;
        ImDrawData cardData;
        cardData.Valid = true;
        cardData.DisplayPos = ImVec2(kCardX[k], kCardY[k]);
        cardData.DisplaySize = ImVec2(static_cast<float>(CardW(k)), static_cast<float>(CardH(k)));
        cardData.FramebufferScale = ImVec2(1, 1);
        cardData.OwnerViewport = all->OwnerViewport;
        cardData.Textures = all->Textures;
        if (ui.cards[k].list)
            cardData.AddDrawList(ui.cards[k].list);
        const float clear[4] = { 0, 0, 0, 0 };
        context->OMSetRenderTargets(1, &target, nullptr);
        context->ClearRenderTargetView(target, clear);
        ImGui_ImplDX11_RenderDrawData(&cardData);
    }
    if (pullRtv) {
        ImDrawData pullData;
        pullData.Valid = true;
        pullData.DisplayPos = ImVec2(0, 0);
        pullData.DisplaySize = ImVec2(static_cast<float>(kPullWidth), static_cast<float>(kPullHeight));
        pullData.FramebufferScale = ImVec2(1, 1);
        pullData.OwnerViewport = all->OwnerViewport;
        pullData.Textures = all->Textures;
        if (ui.pull.list)
            pullData.AddDrawList(ui.pull.list);
        const float clear[4] = { 0, 0, 0, 0 };
        context->OMSetRenderTargets(1, &pullRtv, nullptr);
        context->ClearRenderTargetView(pullRtv, clear);
        ImGui_ImplDX11_RenderDrawData(&pullData);
    }
    for (const Extra& e : ui.extras) {
        if (!e.list || !e.rtv)
            continue;
        ImDrawData data;
        data.Valid = true;
        data.DisplayPos = ImVec2(0, 0);
        data.DisplaySize = ImVec2(static_cast<float>(e.w), static_cast<float>(e.h));
        data.FramebufferScale = ImVec2(1, 1);
        data.OwnerViewport = all->OwnerViewport;
        data.Textures = all->Textures;
        data.AddDrawList(e.list);
        const float clear[4] = { 0, 0, 0, 0 };
        context->OMSetRenderTargets(1, &e.rtv, nullptr);
        context->ClearRenderTargetView(e.rtv, clear);
        ImGui_ImplDX11_RenderDrawData(&data);
    }
    // Submit now. Without this the commands can sit in our queue while we idle, and
    // SteamVR (another process) sees each update up to a second late.
    context->Flush();
}

} // namespace panel
