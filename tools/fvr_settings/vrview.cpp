// --vrview: a desktop window mirroring the headset (SteamVR's own VR View stays black with our headset).

#include "panel.h"

namespace panel {

//
// SteamVR's own VR View stays black with our direct-mode headset, but the compositor's
// mirror textures (IVRCompositor::GetMirrorTextureD3D11) are fine, so this window shows
// those. It costs only its own swap chain, and only while it is open.

constexpr wchar_t kVrViewClass[] = L"FragmentsVRView";
static int g_viewMode = 2; // 0 left, 1 right, 2 both

const char kVrViewShader[] = R"(
cbuffer C : register(b0) { float4 rect; };
Texture2D tex : register(t0);
SamplerState smp : register(s0);
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V vs(uint id : SV_VertexID)
{
    V o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float4 ps(V i) : SV_Target { return float4(tex.Sample(smp, rect.xy + i.uv * rect.zw).rgb, 1); }
)";

static LRESULT CALLBACK VrViewProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_KEYDOWN) {
        if (wp == 'L') g_viewMode = 0;
        if (wp == 'R') g_viewMode = 1;
        if (wp == 'B') g_viewMode = 2;
    }
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int RunVrView(HINSTANCE inst)
{
    if (HWND existing = FindWindowW(kVrViewClass, nullptr)) { // one at a time
        ShowWindow(existing, SW_RESTORE);
        SetForegroundWindow(existing);
        return 0;
    }
    if (!InitVr(vr::VRApplication_Overlay, 1) || !vr::VRCompositor()) {
        MessageBoxW(nullptr, L"SteamVR isn't running.", L"FragmentsVR View", MB_ICONINFORMATION);
        return 1;
    }

    WNDCLASSEXW wc{ sizeof(wc), CS_CLASSDC, VrViewProc, 0, 0, inst, nullptr, LoadCursorW(nullptr, IDC_ARROW), nullptr, nullptr,
        kVrViewClass, nullptr };
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowW(kVrViewClass, L"FragmentsVR View   (B both eyes \xb7 L left \xb7 R right)", WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 1280, 720, nullptr, nullptr, inst, nullptr);

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    ComPtr<IDXGISwapChain> swap;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0 };
    if (FAILED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 1, D3D11_SDK_VERSION, &sd, &swap,
            &device, nullptr, &context)))
        return 1;

    ComPtr<ID3DBlob> vsb, psb, errors;
    D3DCompile(kVrViewShader, sizeof(kVrViewShader) - 1, nullptr, nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vsb, &errors);
    D3DCompile(kVrViewShader, sizeof(kVrViewShader) - 1, nullptr, nullptr, nullptr, "ps", "ps_5_0", 0, 0, &psb, &errors);
    if (!vsb || !psb) {
        Log("vr view shader: %s", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
        return 1;
    }
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs);
    device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps);
    D3D11_BUFFER_DESC bd{ 16, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE };
    ComPtr<ID3D11Buffer> cb;
    device->CreateBuffer(&bd, nullptr, &cb);
    D3D11_SAMPLER_DESC smp{};
    smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    ComPtr<ID3D11SamplerState> sampler;
    device->CreateSamplerState(&smp, &sampler);

    ShowWindow(hwnd, SW_SHOWDEFAULT);

    ID3D11ShaderResourceView* mirror[2] = {};
    bool srgb = false;
    ComPtr<ID3D11RenderTargetView> rtv;
    UINT rtvW = 0, rtvH = 0;
    bool running = true;
    while (running) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT)
                running = false;
        }
        vr::VREvent_t ev;
        while (vr::VRSystem()->PollNextEvent(&ev, sizeof(ev))) {
            if (ev.eventType == vr::VREvent_Quit) {
                vr::VRSystem()->AcknowledgeQuit_Exiting();
                running = false;
            }
        }
        if (!running)
            break;

        if (!mirror[0]) {
            for (int eye = 0; eye < 2; ++eye)
                vr::VRCompositor()->GetMirrorTextureD3D11(static_cast<vr::EVREye>(eye), device.Get(), reinterpret_cast<void**>(&mirror[eye]));
            if (mirror[0]) {
                D3D11_SHADER_RESOURCE_VIEW_DESC d;
                mirror[0]->GetDesc(&d);
                srgb = d.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || d.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
                Log("vr view: mirror format %d", d.Format);
            }
        }

        RECT rc;
        GetClientRect(hwnd, &rc);
        const UINT w = std::max<LONG>(rc.right - rc.left, 1), h = std::max<LONG>(rc.bottom - rc.top, 1);
        static bool rtvSrgb = false;
        if (w != rtvW || h != rtvH || srgb != rtvSrgb) {
            rtvSrgb = srgb;
            rtv.Reset();
            swap->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0);
            ComPtr<ID3D11Texture2D> back;
            swap->GetBuffer(0, IID_PPV_ARGS(&back));
            // Sampling an sRGB view gives linear values, so write through an sRGB view too.
            D3D11_RENDER_TARGET_VIEW_DESC rd{ srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM,
                D3D11_RTV_DIMENSION_TEXTURE2D };
            device->CreateRenderTargetView(back.Get(), &rd, &rtv);
            rtvW = w;
            rtvH = h;
        }

        const float black[4] = { 0, 0, 0, 1 };
        ID3D11RenderTargetView* target = rtv.Get();
        context->OMSetRenderTargets(1, &target, nullptr);
        context->ClearRenderTargetView(target, black);
        if (mirror[0] && mirror[1]) {
            context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            context->IASetInputLayout(nullptr);
            context->VSSetShader(vs.Get(), nullptr, 0);
            context->PSSetShader(ps.Get(), nullptr, 0);
            ID3D11SamplerState* s = sampler.Get();
            context->PSSetSamplers(0, 1, &s);
            ID3D11Buffer* c = cb.Get();
            context->PSSetConstantBuffers(0, 1, &c);

            ComPtr<ID3D11Resource> res;
            mirror[0]->GetResource(&res);
            D3D11_TEXTURE2D_DESC td;
            static_cast<ID3D11Texture2D*>(res.Get())->GetDesc(&td);
            const float texAspect = static_cast<float>(td.Width) / td.Height;

            const int first = g_viewMode == 1 ? 1 : 0, count = g_viewMode == 2 ? 2 : 1;
            for (int i = 0; i < count; ++i) {
                const int eye = first + i;
                const float vpW = static_cast<float>(w) / count, vpH = static_cast<float>(h);
                // Show the middle of each eye (the edges are mostly lens periphery), cropped to fit.
                float fh = 0.78f, fw = fh * (vpW / vpH) / texAspect;
                if (fw > 0.9f) {
                    fh *= 0.9f / fw;
                    fw = 0.9f;
                }
                D3D11_MAPPED_SUBRESOURCE m;
                if (SUCCEEDED(context->Map(cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
                    const float rect[4] = { 0.5f - fw * 0.5f, 0.5f - fh * 0.5f, fw, fh };
                    memcpy(m.pData, rect, sizeof(rect));
                    context->Unmap(cb.Get(), 0);
                }
                D3D11_VIEWPORT vp{ vpW * i, 0, vpW, vpH, 0, 1 };
                context->RSSetViewports(1, &vp);
                ID3D11ShaderResourceView* srv = mirror[eye];
                context->PSSetShaderResources(0, 1, &srv);
                context->Draw(3, 0);
            }
            ID3D11ShaderResourceView* none = nullptr;
            context->PSSetShaderResources(0, 1, &none);
        }
        swap->Present(1, 0); // vsync-paced
        if (!mirror[0])
            Sleep(500); // SteamVR not ready yet; retry slowly
    }
    for (ID3D11ShaderResourceView* m : mirror) {
        if (m)
            vr::VRCompositor()->ReleaseMirrorTextureD3D11(m);
    }
    vr::VR_Shutdown();
    return 0;
}

} // namespace panel
