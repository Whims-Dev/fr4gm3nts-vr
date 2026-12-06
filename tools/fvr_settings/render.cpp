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

void LoadLogo(ID3D11Device* device, Ui& ui)
{
    static ComPtr<ID3D11ShaderResourceView> keep; // lives as long as the app
    keep = LoadTexture(device, ExeDir() / L"fvr_settings_logo.png", &ui.logoSize);
    ui.logo = keep ? reinterpret_cast<ImTextureID>(keep.Get()) : 0;
}

// One ImGui frame: the panel (into `rtv`, if given) and the wrist display (into `hudRtv`, if
// given). `drawPanel` false skips the panel's UI when only the wrist display needs drawing.
void RenderTo(ID3D11DeviceContext* context, ID3D11RenderTargetView* rtv, DriverLink& link, Ui& ui,
    ID3D11RenderTargetView* hudRtv, bool drawPanel, ID3D11RenderTargetView* const* cardRtvs)
{
    ImGui_ImplDX11_NewFrame();
    ImGui::NewFrame();
    if (drawPanel)
        DrawPanel(link, ui);
    ui.addonButtons.clear(); // re-recorded as the wrist display and cards draw
    DrawHudWindow(ui);
    for (int k = 0; k < kCardCount; ++k)
        DrawCardWindow(ui, k);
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
