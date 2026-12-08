// --vrview: a desktop window mirroring the headset (SteamVR's own VR View stays black with our headset).

#include "panel.h"
#include "notify.h"

namespace panel {

//
// SteamVR's own VR View stays black with our direct-mode headset, but the compositor's
// mirror textures (IVRCompositor::GetMirrorTextureD3D11) are fine, so this window shows
// those. It costs only its own swap chain, and only while it is open.

constexpr wchar_t kVrViewClass[] = L"FragmentsVRView";
static int g_viewMode = 3; // 0 left, 1 right, 2 both, 3 steadycam

const char kVrViewShader[] = R"(
cbuffer C : register(b0)
{
    float4 rect;           // eye modes: the part of the eye image to show
    float4 eyeRows[6];     // steadycam: camera -> left eye rotation (rows 0-2), right eye (3-5)
    float4 eyeTan[2];      // each eye's image edges as OpenVR raw tangents: left, right, top (= the downward edge), bottom (= upward)
    float4 view;           // steadycam: tan of half the view's width, height
};
Texture2D tex : register(t0);
Texture2D texRight : register(t1);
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

// Where a view direction (eye space: x right, y up, -z ahead) lands in an eye's image, and how
// far inside its edges it is (0 outside, fading to 1 just inside).
float2 Project(float3 d, float4 t, out float weight)
{
    weight = 0;
    if (d.z > -1e-4)
        return float2(0, 0);
    const float2 tanXY = float2(d.x / -d.z, d.y / d.z); // (right, down)
    // (OpenVR's "top" (t.z) is the DOWNWARD edge and "bottom" (t.w) the upward one, so the
    // picture's top row is t.w.)
    const float2 uv = float2((tanXY.x - t.x) / (t.y - t.x), (tanXY.y + t.w) / (t.w - t.z));
    const float2 edge = min(uv, 1 - uv);
    weight = saturate(min(edge.x, edge.y) / 0.03);
    return uv;
}
float4 psSteady(V i) : SV_Target
{
    const float2 ndc = i.uv * 2 - 1;
    const float3 dc = float3(ndc.x * view.x, -ndc.y * view.y, -1);
    float wl, wr;
    const float3 dl = float3(dot(eyeRows[0].xyz, dc), dot(eyeRows[1].xyz, dc), dot(eyeRows[2].xyz, dc));
    const float3 dr = float3(dot(eyeRows[3].xyz, dc), dot(eyeRows[4].xyz, dc), dot(eyeRows[5].xyz, dc));
    const float2 uvl = Project(dl, eyeTan[0], wl), uvr = Project(dr, eyeTan[1], wr);
    // the left eye's picture, filled in from the right eye where the left doesn't reach
    const float3 l = tex.SampleLevel(smp, uvl, 0).rgb, r = texRight.SampleLevel(smp, uvr, 0).rgb;
    return float4(l * wl + r * wr * (1 - wl), 1);
}
)";

static LRESULT CALLBACK VrViewProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_KEYDOWN) {
        if (wp == 'L') g_viewMode = 0;
        if (wp == 'R') g_viewMode = 1;
        if (wp == 'B') g_viewMode = 2;
        if (wp == 'S') g_viewMode = 3;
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

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); // (for the icon)
    const std::filesystem::path iconFile = ExeDir() / "fvr_settings_icon.png";
    HICON bigIcon = notify::IconFromPng(iconFile, false), smallIcon = notify::IconFromPng(iconFile, true);
    WNDCLASSEXW wc{ sizeof(wc), CS_CLASSDC, VrViewProc, 0, 0, inst, bigIcon, LoadCursorW(nullptr, IDC_ARROW), nullptr, nullptr,
        kVrViewClass, smallIcon };
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowW(kVrViewClass, L"FragmentsVR View   (S steady \xb7 B both eyes \xb7 L left \xb7 R right)", WS_OVERLAPPEDWINDOW,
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
    ComPtr<ID3D11PixelShader> ps, psSteady;
    device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs);
    device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps);
    ComPtr<ID3DBlob> pssb;
    D3DCompile(kVrViewShader, sizeof(kVrViewShader) - 1, nullptr, nullptr, nullptr, "psSteady", "ps_5_0", 0, 0, &pssb, &errors);
    if (!pssb) {
        Log("vr view steady shader: %s", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
        return 1;
    }
    device->CreatePixelShader(pssb->GetBufferPointer(), pssb->GetBufferSize(), nullptr, &psSteady);
    struct Constants
    {
        float rect[4];
        float eyeRows[6][4];
        float eyeTan[2][4];
        float view[4];
    };
    D3D11_BUFFER_DESC bd{ sizeof(Constants), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE };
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
    // Steadycam: a camera that follows the head slowly (smoothed turning and tilt).
    vr::HmdMatrix34_t camera{};
    bool haveCamera = false;
    LARGE_INTEGER freq, lastTick;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&lastTick);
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

            LARGE_INTEGER tick;
            QueryPerformanceCounter(&tick);
            const float dt = std::clamp(static_cast<float>(tick.QuadPart - lastTick.QuadPart) / freq.QuadPart, 0.0f, 0.25f);
            lastTick = tick;
            if (g_viewMode == 3) {
                // The head pose of the frame being mirrored (the one the game last rendered for).
                vr::TrackedDevicePose_t poses[1];
                if (vr::VRCompositor()->GetLastPoses(poses, 1, nullptr, 0) != vr::VRCompositorError_None || !poses[0].bPoseIsValid)
                    vr::VRSystem()->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding, 0, poses, 1);
                const vr::HmdMatrix34_t head = poses[0].mDeviceToAbsoluteTracking;
                // Turn toward the head with a ~0.3 s lag: small shakes are smoothed away, turns follow.
                camera = haveCamera ? Blend(camera, head, 1.0f - std::exp(-dt / 0.3f), 0.0f) : head;
                haveCamera = true;
                // Its whole smoothed turn, tilt included (the head's roll follows with the same lag).
                float C[3][3]; // camera -> world
                for (int r = 0; r < 3; ++r)
                    for (int col = 0; col < 3; ++col)
                        C[r][col] = camera.m[r][col];
                Constants k{};
                for (int eye = 0; eye < 2; ++eye) {
                    const vr::HmdMatrix34_t eyeWorld = Mul(head, vr::VRSystem()->GetEyeToHeadTransform(static_cast<vr::EVREye>(eye)));
                    for (int r = 0; r < 3; ++r) // (eye rotation)^T * C
                        for (int col = 0; col < 3; ++col)
                            k.eyeRows[eye * 3 + r][col] = eyeWorld.m[0][r] * C[0][col] + eyeWorld.m[1][r] * C[1][col] + eyeWorld.m[2][r] * C[2][col];
                    vr::VRSystem()->GetProjectionRaw(static_cast<vr::EVREye>(eye), &k.eyeTan[eye][0], &k.eyeTan[eye][1], &k.eyeTan[eye][2],
                        &k.eyeTan[eye][3]);
                }
                k.view[0] = 0.9f; // ~84 degrees across
                k.view[1] = k.view[0] * static_cast<float>(h) / static_cast<float>(w);
                D3D11_MAPPED_SUBRESOURCE m;
                if (SUCCEEDED(context->Map(cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
                    memcpy(m.pData, &k, sizeof(k));
                    context->Unmap(cb.Get(), 0);
                }
                D3D11_VIEWPORT vp{ 0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1 };
                context->RSSetViewports(1, &vp);
                context->PSSetShader(psSteady.Get(), nullptr, 0);
                ID3D11ShaderResourceView* both[2] = { mirror[0], mirror[1] };
                context->PSSetShaderResources(0, 2, both);
                context->Draw(3, 0);
                ID3D11ShaderResourceView* none2[2] = {};
                context->PSSetShaderResources(0, 2, none2);
            } else
                haveCamera = false; // (start from the head again next time)
            const int first = g_viewMode == 1 ? 1 : 0, count = g_viewMode == 2 ? 2 : 1;
            for (int i = 0; i < count && g_viewMode != 3; ++i) {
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
                    Constants k{ { 0.5f - fw * 0.5f, 0.5f - fh * 0.5f, fw, fh } };
                    memcpy(m.pData, &k, sizeof(k));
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
    if (bigIcon)
        DestroyIcon(bigIcon);
    if (smallIcon)
        DestroyIcon(smallIcon);
    return 0;
}

} // namespace panel
