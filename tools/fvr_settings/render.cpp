// Setup shared by every mode (D3D11 device, SteamVR init, the logo) and one ImGui frame (RenderTo).

#include "panel.h"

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

// One ImGui frame: the panel (into `rtv`, if given) and the wrist display (into `hudRtv`, if
// given). `drawPanel` false skips the panel's UI when only the wrist display needs drawing.
void RenderTo(ID3D11DeviceContext* context, ID3D11RenderTargetView* rtv, DriverLink& link, Ui& ui,
    ID3D11RenderTargetView* hudRtv, bool drawPanel, ID3D11RenderTargetView* const* cardRtvs)
{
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
    if (drawPanel)
        DrawPanel(link, ui);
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
            if (list != ui.hudList && std::none_of(std::begin(ui.cards), std::end(ui.cards), [&](const Ui::CardView& c) { return c.list == list; }))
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
        cardData.DisplaySize = ImVec2(static_cast<float>(kStatsWidth), static_cast<float>(kStatsHeight));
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
    // Submit now. Without this the commands can sit in our queue while we idle, and
    // SteamVR (another process) sees each update up to a second late.
    context->Flush();
}

} // namespace panel
