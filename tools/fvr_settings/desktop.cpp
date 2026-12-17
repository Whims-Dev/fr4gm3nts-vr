// --desktop: the panel in a desktop window.

#include "panel.h"
#include "alerts.h"

namespace panel {

static ComPtr<IDXGISwapChain> g_swap;
static ComPtr<ID3D11RenderTargetView> g_backbuffer;
static ComPtr<ID3D11Device> g_device;

static void CreateBackbuffer()
{
    ComPtr<ID3D11Texture2D> back;
    g_swap->GetBuffer(0, IID_PPV_ARGS(&back));
    g_device->CreateRenderTargetView(back.Get(), nullptr, &g_backbuffer);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp))
        return 1;
    if (msg == WM_SIZE && g_swap && wp != SIZE_MINIMIZED) {
        g_backbuffer.Reset();
        g_swap->ResizeBuffers(0, LOWORD(lp), HIWORD(lp), DXGI_FORMAT_UNKNOWN, 0);
        CreateBackbuffer();
        return 0;
    }
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int RunDesktop(HINSTANCE inst)
{
    WNDCLASSEXW wc{ sizeof(wc), CS_CLASSDC, WndProc, 0, 0, inst, nullptr, LoadCursorW(nullptr, IDC_ARROW), nullptr, nullptr,
        L"FragmentsVRSettings", nullptr };
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowW(wc.lpszClassName, L"FragmentsVR", WS_OVERLAPPEDWINDOW, 100, 100, 1100, 760, nullptr, nullptr, inst, nullptr);

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    ComPtr<ID3D11DeviceContext> context;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0 };
    if (FAILED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 1, D3D11_SDK_VERSION, &sd,
            &g_swap, &g_device, nullptr, &context)))
        return 1;
    CreateBackbuffer();
    ShowWindow(hwnd, SW_SHOWDEFAULT);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    SetupStyle(18.0f);
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_device.Get(), context.Get());
    Ui ui;
    LoadLogo(g_device.Get(), ui);

    const bool vr = InitVr(vr::VRApplication_Background, 1); // never starts SteamVR itself
    DriverLink link;
    if (vr) {
        link.SetWanted(true);
        link.Start();
    }
    addons::Host addonHost;
    addonHost.SetLogger([](const std::string& line) { Log("%s", line.c_str()); });
    addonHost.Start(ExeDir() / "addons");
    ui.addons = &addonHost;
    ui.wrist = LoadWrist(addonHost.Folder());
    alerts::Store alertStore;
    alertStore.Start(addonHost.Folder());
    ui.alerts = &alertStore;
    bool running = true;
    while (running) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT)
                running = false;
        }
        if (!running)
            break;
        link.Sync();
        addonHost.Update();
        TakeAddonNotifications(addonHost, alertStore);
        alertStore.Update();
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        DrawPanel(link, ui);
        ImGui::Render();
        const float clear[4] = { col::Bg.x, col::Bg.y, col::Bg.z, 1.0f };
        ID3D11RenderTargetView* target = g_backbuffer.Get();
        context->OMSetRenderTargets(1, &target, nullptr);
        context->ClearRenderTargetView(target, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_swap->Present(1, 0); // vsync: ~display rate, low CPU
    }
    link.Stop();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    if (vr)
        vr::VR_Shutdown();
    return 0;
}

} // namespace panel
