#include "desk.h"
#include "text.h"

#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <dwmapi.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Graphics.DirectX.h>

#include <algorithm>
#include <cmath>

namespace panel::desk {

namespace wgc = winrt::Windows::Graphics::Capture;
namespace wgd = winrt::Windows::Graphics::DirectX;

struct Capture
{
    wgc::GraphicsCaptureItem item{ nullptr };
    wgd::Direct3D11::IDirect3DDevice device{ nullptr };
    wgc::Direct3D11CaptureFramePool pool{ nullptr };
    wgc::GraphicsCaptureSession session{ nullptr };
    wgc::Direct3D11CaptureFrame last{ nullptr }; // kept: the pointer moving over a still window draws it again
    ComPtr<ID3D11ShaderResourceView> view;
    winrt::Windows::Graphics::SizeInt32 size{};
    int texW = 1, texH = 1; // the frame's texture (the content can be smaller)
    ~Capture()
    {
        try {
            view.Reset();
            if (last)
                last.Close();
            if (session)
                session.Close();
            if (pool)
                pool.Close();
        } catch (const winrt::hresult_error&) {
        }
    }
};

Window::Window() = default;
Window::~Window() = default;

namespace {

constexpr float kPi = 3.14159265f;
constexpr float kMargin = 10;       // see-through pixels around a picture (its edge's wobble)
constexpr float kRange = 5;         // meters: windows can be pointed at from this far
constexpr float kAhead = 1.3f;      // how far from you they line up
constexpr float kFly = 0.35f;       // seconds to a new place
constexpr float kLongest = 1920, kTallest = 1200;

struct Constants
{
    float size[2], uvScale[2];
    float edge[4];
    float dots[2][4]; // x, y, on, pressed
    float seed, radius, margin, pad;
};

const char kShader[] = R"(
cbuffer C : register(b0) { float2 size; float2 uvScale; float4 edge; float4 dots[2]; float seed; float radius; float margin; float pad; };
Texture2D tex : register(t0);
SamplerState smp : register(s0);
float4 VS(uint id : SV_VertexID) : SV_Position { float2 p = float2((id << 1) & 2, id & 2); return float4(p * float2(2, -2) + float2(-1, 1), 0, 1); }
float4 PS(float4 pos : SV_Position) : SV_Target
{
    float2 p = pos.xy;
    // The inked edge's wobble, like the cards'.
    float wob = (sin(p.x * 0.051 + seed) + sin(p.y * 0.047 + seed * 2.1) + sin((p.x - p.y) * 0.019 + seed * 0.7)) * 0.75;
    float2 q = abs(p - size * 0.5) - (size * 0.5 - margin - radius);
    float d = length(max(q, 0)) + min(max(q.x, q.y), 0) - radius + wob;
    float3 c = tex.Sample(smp, saturate((p - margin) / (size - 2 * margin)) * uvScale).rgb;
    float a = saturate(0.5 - d);
    c = lerp(c, edge.rgb, saturate(d + edge.a + 0.5));
    [unroll] for (int i = 0; i < 2; ++i)
        if (dots[i].z > 0)
        {
            float r = distance(p, dots[i].xy), ring = lerp(17, 12, dots[i].w);
            c = lerp(c, float3(0.051, 0.039, 0.094), 0.6 * saturate(5 - abs(r - ring)));
            c = lerp(c, edge.rgb, saturate(2.6 - abs(r - ring)));
            c = lerp(c, float3(0.94, 0.93, 1), saturate(3.5 + 2 * dots[i].w - r));
        }
    return float4(c, a);
}
)";

float Length3(const float v[3]) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }

float Wrap(float a)
{
    while (a > kPi)
        a -= 2 * kPi;
    while (a < -kPi)
        a += 2 * kPi;
    return a;
}

// Where a window at `angle` to the right (and `up` meters above your eyes) sits around the middle, turned to face it.
vr::HmdMatrix34_t Spot(float angle, float up, float ahead)
{
    const float y = -angle, p = std::atan2(up, ahead), cy = std::cos(y), sy = std::sin(y), cp = std::cos(p), sp = std::sin(p);
    return { { { cy, sy * sp, sy * cp, ahead * std::sin(angle) }, { 0, cp, -sp, up }, { -sy, cy * sp, cy * cp, -ahead * std::cos(angle) } } };
}

// How wide a window opens: 1 m, or less if that makes it taller than 70 cm.
float StartWidth(float aspect) { return std::min(1.0f, 0.7f * aspect); }

float AspectOf(const Window& w)
{
    if (w.w > 0 && w.h > 0)
        return static_cast<float>(w.w) / w.h;
    return 16 / 9.0f;
}

RECT FrameOf(HWND hwnd) // what's captured: the window without the invisible borders Windows 10 and 11 add
{
    RECT r{};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r))))
        GetWindowRect(hwnd, &r);
    return r;
}

RECT ScreenOf(HMONITOR m)
{
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(m, &mi);
    return mi.rcMonitor;
}

// "Firefox", from the program's own description (or its file's name).
std::string AppName(HWND hwnd)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return {};
    wchar_t path[MAX_PATH * 2];
    DWORD n = static_cast<DWORD>(std::size(path));
    const bool ok = QueryFullProcessImageNameW(process, 0, path, &n);
    CloseHandle(process);
    if (!ok)
        return {};
    std::string name;
    DWORD unused = 0;
    if (const DWORD size = GetFileVersionInfoSizeW(path, &unused)) {
        std::vector<uint8_t> data(size);
        struct Lang { WORD language, codepage; }* lang = nullptr;
        UINT bytes = 0;
        if (GetFileVersionInfoW(path, 0, size, data.data()) && VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&lang), &bytes) && bytes >= sizeof(Lang)) {
            wchar_t key[64], *text = nullptr;
            swprintf(key, std::size(key), L"\\StringFileInfo\\%04x%04x\\FileDescription", lang->language, lang->codepage);
            if (VerQueryValueW(data.data(), key, reinterpret_cast<void**>(&text), &bytes) && bytes > 1)
                name = Utf8(text);
        }
    }
    if (name.empty() || name.size() > 40)
        name = Utf8(std::filesystem::path(path).stem().c_str());
    if (name == "Application Frame Host") // (a Store app's frame: its title says what it is)
        name.clear();
    return name;
}

// "Boss guide - Mozilla Firefox" under "Firefox" is just "Boss guide".
std::string ShortTitle(std::string title, const std::string& app)
{
    for (const char* dash : { " - ", " \xE2\x80\x94 ", " \xE2\x80\x93 " })
        if (const size_t at = title.rfind(dash); at != std::string::npos && at > 0 && !app.empty()) {
            std::string end = title.substr(at + std::strlen(dash)), want = app;
            for (std::string* s : { &end, &want })
                for (char& c : *s)
                    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (end.find(want) != std::string::npos || want.find(end) != std::string::npos)
                return title.substr(0, at);
        }
    return title;
}

bool Pickable(HWND hwnd)
{
    if (!IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER) || (GetWindowLongW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) || GetWindowTextLengthW(hwnd) == 0)
        return false;
    DWORD cloaked = 0, pid = 0; // (Store apps sleeping in the background, other virtual desktops)
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
        return false;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == GetCurrentProcessId() || hwnd == GetShellWindow())
        return false;
    if (IsIconic(hwnd))
        return true;
    const RECT r = FrameOf(hwnd);
    return r.right - r.left >= 120 && r.bottom - r.top >= 80;
}

} // namespace

// ---------------------------------------------------------------- start and stop

void Desk::Start(ID3D11Device* device, ID3D11DeviceContext* context, bool overlays)
{
    m_device = device;
    m_context = context;
    m_overlays = overlays && vr::VROverlay();
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
    } catch (const winrt::hresult_error&) { // (it has one already)
    }
    // Windows writes the captured pictures with this device from its own threads.
    if (ComPtr<ID3D11Multithread> mt; SUCCEEDED(m_context.As(&mt)))
        mt->SetMultithreadProtected(TRUE);
    ComPtr<ID3DBlob> vs, ps, err;
    const bool compiled = SUCCEEDED(D3DCompile(kShader, sizeof(kShader) - 1, nullptr, nullptr, nullptr, "VS", "vs_4_0", 0, 0, &vs, &err)) &&
                          SUCCEEDED(D3DCompile(kShader, sizeof(kShader) - 1, nullptr, nullptr, nullptr, "PS", "ps_4_0", 0, 0, &ps, &err));
    if (!compiled || FAILED(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &m_vs)) ||
        FAILED(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &m_ps))) {
        Log("windows: the shader didn't build%s%s", err ? ": " : "", err ? static_cast<const char*>(err->GetBufferPointer()) : "");
        return;
    }
    D3D11_BUFFER_DESC bd{ sizeof(Constants), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
    device->CreateBuffer(&bd, nullptr, &m_constants);
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    device->CreateSamplerState(&sd, &m_sampler);
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    device->CreateRasterizerState(&rd, &m_raster);
    D3D11_BLEND_DESC ld{};
    ld.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    device->CreateBlendState(&ld, &m_blend);
    D3D11_DEPTH_STENCIL_DESC dd{};
    device->CreateDepthStencilState(&dd, &m_depth);
    m_bar.Create(device, kBarW, kBarH);
    if (m_overlays) {
        vr::VROverlay()->CreateOverlay("fragmentsvr.desk.bar", "FragmentsVR window buttons", &m_barOverlay);
        if (m_barOverlay != vr::k_ulOverlayHandleInvalid)
            vr::VROverlay()->SetOverlaySortOrder(m_barOverlay, 1);
    }
    m_started = true;
    m_run = true;
    m_thread = std::thread([this] { Worker(); });
}

void Desk::Stop()
{
    if (m_thread.joinable()) {
        {
            std::lock_guard l(m_mutex);
            m_run = false;
        }
        m_wake.notify_all();
        m_thread.join();
    }
    ReleaseMouse();
    m_started = false; // (first: nothing fades out on the way down)
    while (!m_windows.empty())
        Remove(m_windows.size() - 1);
    for (const Leaving& l : m_leaving)
        if (vr::VROverlay())
            vr::VROverlay()->DestroyOverlay(l.overlay);
    m_leaving.clear();
}

// ---------------------------------------------------------------- what's on the PC

void Desk::WantList(bool wanted)
{
    std::lock_guard l(m_mutex);
    if (wanted == m_wanted)
        return;
    m_wanted = wanted;
    m_wake.notify_all();
}

void Desk::Worker()
{
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); // (real pixels on every screen)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    std::unique_lock l(m_mutex);
    while (m_run) {
        if (!m_wanted) {
            m_wake.wait(l);
            continue;
        }
        l.unlock();
        std::vector<Shot> shots;
        struct Found { std::vector<HMONITOR> screens; std::vector<HWND> windows; } found;
        EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM p) -> BOOL {
            reinterpret_cast<Found*>(p)->screens.push_back(m);
            return TRUE;
        }, reinterpret_cast<LPARAM>(&found));
        EnumWindows([](HWND h, LPARAM p) -> BOOL {
            if (Pickable(h))
                reinterpret_cast<Found*>(p)->windows.push_back(h);
            return TRUE;
        }, reinterpret_cast<LPARAM>(&found));
        std::stable_sort(found.screens.begin(), found.screens.end(), [](HMONITOR a, HMONITOR b) { // the main one first, then left to right
            MONITORINFO x{ sizeof(x) }, y{ sizeof(y) };
            GetMonitorInfoW(a, &x);
            GetMonitorInfoW(b, &y);
            if ((x.dwFlags ^ y.dwFlags) & MONITORINFOF_PRIMARY)
                return (x.dwFlags & MONITORINFOF_PRIMARY) != 0;
            return x.rcMonitor.left < y.rcMonitor.left;
        });

        const HDC screen = GetDC(nullptr);
        // `from` (w x h at x, y) made small, into the shot.
        auto shrink = [&](Shot& s, HDC from, int x, int y, int w, int h, int longest) {
            const float k = std::min(1.0f, static_cast<float>(longest) / std::max(w, h));
            s.w = std::max(1, static_cast<int>(w * k));
            s.h = std::max(1, static_cast<int>(h * k));
            BITMAPINFO bi{};
            bi.bmiHeader = { sizeof(BITMAPINFOHEADER), s.w, -s.h, 1, 32, BI_RGB, 0, 0, 0, 0, 0 };
            void* bits = nullptr;
            const HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
            const HDC to = CreateCompatibleDC(screen);
            const HGDIOBJ was = SelectObject(to, bmp);
            SetStretchBltMode(to, HALFTONE);
            SetBrushOrgEx(to, 0, 0, nullptr);
            StretchBlt(to, 0, 0, s.w, s.h, from, x, y, w, h, SRCCOPY);
            GdiFlush();
            if (bits) {
                const uint32_t* px = static_cast<const uint32_t*>(bits);
                s.pixels.resize(static_cast<size_t>(s.w) * s.h);
                for (size_t i = 0; i < s.pixels.size(); ++i) // BGRX to RGBA
                    s.pixels[i] = 0xFF000000u | ((px[i] & 0xFF) << 16) | (px[i] & 0xFF00) | ((px[i] >> 16) & 0xFF);
            }
            SelectObject(to, was);
            DeleteObject(bmp);
            DeleteDC(to);
        };
        int number = 0;
        for (const HMONITOR m : found.screens) {
            Shot s;
            s.source.monitor = m;
            s.source.screen = ++number;
            s.source.title = number == 1 ? "Main screen" : number == 2 ? "Second screen" : "Screen " + std::to_string(number);
            const RECT r = ScreenOf(m);
            s.source.app = std::to_string(r.right - r.left) + " x " + std::to_string(r.bottom - r.top);
            shrink(s, screen, r.left, r.top, r.right - r.left, r.bottom - r.top, 560);
            shots.push_back(std::move(s));
        }
        for (const HWND h : found.windows) {
            Shot s;
            s.source.hwnd = h;
            wchar_t title[256];
            title[InternalGetWindowText(h, title, 256)] = 0; // (never waits for a hung program)
            s.source.app = AppName(h);
            s.source.title = ShortTitle(Utf8(title), s.source.app);
            s.source.minimized = IsIconic(h);
            RECT r{};
            GetWindowRect(h, &r);
            const int w = r.right - r.left, hh = r.bottom - r.top;
            if (!s.source.minimized && !IsHungAppWindow(h) && w > 0 && hh > 0 && w <= 8192 && hh <= 8192) {
                const HDC dc = CreateCompatibleDC(screen);
                if (const HBITMAP bmp = CreateCompatibleBitmap(screen, w, hh)) {
                    const HGDIOBJ was = SelectObject(dc, bmp);
                    if (PrintWindow(h, dc, 2 /*PW_RENDERFULLCONTENT*/)) {
                        const RECT f = FrameOf(h); // (without the invisible borders)
                        shrink(s, dc, std::max(0L, f.left - r.left), std::max(0L, f.top - r.top), std::min<int>(w, f.right - f.left), std::min<int>(hh, f.bottom - f.top), 300);
                    }
                    SelectObject(dc, was);
                    DeleteObject(bmp);
                }
                DeleteDC(dc);
            }
            shots.push_back(std::move(s));
        }
        ReleaseDC(nullptr, screen);
        l.lock();
        m_shots = std::move(shots);
        m_fresh = true;
        m_wake.wait_for(l, std::chrono::seconds(3), [&] { return !m_run || !m_wanted; });
    }
}

void Desk::TakeList()
{
    std::vector<Shot> shots;
    {
        std::lock_guard l(m_mutex);
        if (!m_fresh)
            return;
        m_fresh = false;
        shots.swap(m_shots);
    }
    m_list.clear();
    m_oldPictures = std::move(m_pictures); // (one more round: a frame being drawn may still show them)
    m_pictures.clear();
    for (const Shot& s : shots) {
        Entry e{ s.source, 0, ImVec2(static_cast<float>(s.w), static_cast<float>(s.h)) };
        if (!s.pixels.empty()) {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = s.w;
            td.Height = s.h;
            td.MipLevels = td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_IMMUTABLE;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            const D3D11_SUBRESOURCE_DATA data{ s.pixels.data(), static_cast<UINT>(s.w * 4), 0 };
            ComPtr<ID3D11Texture2D> tex;
            ComPtr<ID3D11ShaderResourceView> view;
            if (SUCCEEDED(m_device->CreateTexture2D(&td, &data, &tex)) && SUCCEEDED(m_device->CreateShaderResourceView(tex.Get(), nullptr, &view))) {
                e.picture = reinterpret_cast<ImTextureID>(view.Get());
                m_pictures.push_back(view);
            }
        }
        m_list.push_back(std::move(e));
    }
    Touched();
}

bool Desk::InVr(const Source& s) const
{
    return std::any_of(m_windows.begin(), m_windows.end(), [&](const auto& w) { return w->source.Key() == s.Key(); });
}

int Desk::Shown() const
{
    return static_cast<int>(std::count_if(m_windows.begin(), m_windows.end(), [](const auto& w) { return !w->hidden; }));
}

Window* Desk::Get(int id)
{
    for (const auto& w : m_windows)
        if (w->id == id)
            return w.get();
    return nullptr;
}

const Window* Desk::Find(int id) const { return const_cast<Desk*>(this)->Get(id); }

// ---------------------------------------------------------------- in and out of VR

void Desk::Toggle(const Source& s, bool touch)
{
    if (!m_started)
        return;
    for (size_t i = 0; i < m_windows.size(); ++i)
        if (m_windows[i]->source.Key() == s.Key()) {
            Log("windows: put one away (%zu left)", m_windows.size() - 1);
            Remove(i);
            return;
        }
    auto w = std::make_unique<Window>();
    w->id = m_nextId++;
    w->source = s;
    w->touch = touch;
    w->dot[0] = w->dot[1] = ImVec2(-1, -1);
    const DPI_AWARENESS_CONTEXT dpi = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); // (put back below)
    const RECT r = s.screen ? ScreenOf(s.monitor) : FrameOf(s.hwnd);
    w->source.minimized = !s.screen && IsIconic(s.hwnd);
    const float cw = static_cast<float>(std::max(1L, r.right - r.left)), ch = static_cast<float>(std::max(1L, r.bottom - r.top));
    w->width = StartWidth(w->source.minimized ? 16 / 9.0f : std::clamp(cw / ch, 0.3f, 4.0f));
    if (m_overlays) {
        const std::string key = "fragmentsvr.desk." + std::to_string(w->id);
        const vr::EVROverlayError e = vr::VROverlay()->CreateOverlay(key.c_str(), "FragmentsVR window", &w->overlay);
        if (e != vr::VROverlayError_None)
            Log("windows: no overlay: %s", vr::VROverlay()->GetOverlayErrorNameFromEnum(e));
    }
    if (!Shown() && m_headValid) { // the first one: around where you are now
        m_anchored = false;
    }
    Show(*w);
    PlaceFree(*w);
    w->openedAt = media::SteadyNow();
    w->movedAt = 0;
    Log("windows: %s into VR (%zu now)", s.screen ? "a screen" : "a window", m_windows.size() + 1);
    m_windows.push_back(std::move(w));
    Touched();
    SetThreadDpiAwarenessContext(dpi); // (the panel's own thread: its other Win32 calls expect what it had)
}

void Desk::Remove(size_t index)
{
    Window& w = *m_windows[index];
    if (m_down == w.id)
        ReleaseMouse();
    if (m_held == w.id)
        m_held = m_holder = m_scaler = -1;
    if (m_wantWindow == w.id)
        m_want = 0;
    if (m_barWindow == w.id)
        m_barShown = false, m_barWindow = -1, m_barGone = m_barVisible; // (the bar leaves with it: PlaceOverlays)
    if (w.overlay != vr::k_ulOverlayHandleInvalid && vr::VROverlay()) {
        if (m_started && w.shown && w.alpha > 0) // (fades out first: FadeLeaving)
            m_leaving.push_back({ w.overlay, w.source.minimized ? w.note.texture : w.picture.texture, w.width, w.alpha, media::SteadyNow() });
        else
            vr::VROverlay()->DestroyOverlay(w.overlay);
    }
    m_windows.erase(m_windows.begin() + index);
    Touched();
}

// Closing and hiding: it shrinks a little and fades, speeding up as it goes (opening slows down as it comes).
constexpr double kFadeOut = 0.22;
static float FadeOutAt(double since) { const float s = static_cast<float>(since / kFadeOut); return s * s; }

bool Desk::Busy() const
{
    if (Shown() > 0 || !m_leaving.empty() || m_barVisible)
        return true;
    const double now = media::SteadyNow();
    for (const auto& w : m_windows)
        if (w->hidden && now - w->hiddenAt < kFadeOut)
            return true;
    return false;
}

void Desk::FadeLeaving(const Frame& f)
{
    constexpr double kLeave = kFadeOut;
    vr::IVROverlay* const vo = vr::VROverlay();
    const double now = media::SteadyNow();
    for (size_t i = m_leaving.size(); i-- > 0;) {
        const Leaving& l = m_leaving[i];
        const float s = static_cast<float>((now - l.at) / kLeave);
        if (!vo || s >= 1) {
            if (vo)
                vo->DestroyOverlay(l.overlay);
            m_leaving.erase(m_leaving.begin() + i);
            continue;
        }
        const float e = s * s; // (speeds up as it goes, the way opening slows down)
        vo->SetOverlayWidthInMeters(l.overlay, l.width * (1 - 0.18f * e)); // (the width keeps its middle where it is)
        vo->SetOverlayAlpha(l.overlay, l.alpha * f.alpha * (1 - e));
    }
}

// Its picture starts (Windows keeps sending it as it changes) ...
void Desk::Show(Window& w)
{
    w.hidden = false;
    w.redraw = w.noteStale = true;
    if (w.capture || w.source.minimized)
        return;
    try {
        auto c = std::make_unique<Capture>();
        const auto make = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        const winrt::guid id = winrt::guid_of<wgc::GraphicsCaptureItem>();
        winrt::check_hresult(w.source.screen ? make->CreateForMonitor(w.source.monitor, id, winrt::put_abi(c->item))
                                             : make->CreateForWindow(w.source.hwnd, id, winrt::put_abi(c->item)));
        ComPtr<IDXGIDevice> dxgi;
        winrt::check_hresult(m_device.As(&dxgi));
        winrt::com_ptr<::IInspectable> inspectable;
        winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.Get(), inspectable.put()));
        c->device = inspectable.as<wgd::Direct3D11::IDirect3DDevice>();
        c->size = c->item.Size();
        c->size.Width = std::max(1, c->size.Width);
        c->size.Height = std::max(1, c->size.Height);
        c->pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(c->device, wgd::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, c->size);
        c->session = c->pool.CreateCaptureSession(c->item);
        using winrt::Windows::Foundation::Metadata::ApiInformation;
        if (ApiInformation::IsPropertyPresent(L"Windows.Graphics.Capture.GraphicsCaptureSession", L"IsBorderRequired"))
            c->session.IsBorderRequired(false); // (no yellow frame around it on the PC)
        c->session.StartCapture();
        w.capture = std::move(c);
    } catch (const winrt::hresult_error& e) {
        Log("windows: couldn't capture it: 0x%08X", static_cast<unsigned>(e.code().value));
    }
}

// ... and stops while it's hidden (its last picture stays, for the watch).
void Desk::Hide(Window& w)
{
    if (m_down == w.id)
        ReleaseMouse();
    if (m_held == w.id)
        m_held = m_holder = m_scaler = -1;
    w.hidden = true;
    w.hiddenAt = media::SteadyNow(); // (fades out from its last picture: PlaceOverlays)
    if (m_barWindow == w.id && m_barVisible) { // the bar goes with it (PlaceOverlays)
        m_barGone = true;
        m_barLeaveAt = w.hiddenAt;
    }
    w.capture.reset();
}

void Desk::ToggleHidden(int id)
{
    if (Window* w = Get(id)) {
        if (w->hidden) {
            const bool first = Shown() == 0;
            if (first && m_headValid)
                m_anchored = false;
            Show(*w);
            w->openedAt = media::SteadyNow();
        } else {
            Hide(*w);
        }
        Touched();
    }
}

void Desk::HideAll()
{
    for (const auto& w : m_windows)
        if (!w->hidden)
            Hide(*w);
    Log("windows: all hidden");
    Touched();
}

void Desk::PutAllAway()
{
    Log("windows: all put away");
    while (!m_windows.empty())
        Remove(m_windows.size() - 1);
}

void Desk::BringAll()
{
    if (m_windows.empty())
        return;
    Log("windows: brought all %zu", m_windows.size());
    m_held = m_holder = m_scaler = -1;
    const double now = media::SteadyNow();
    std::vector<std::unique_ptr<Window>> all;
    all.swap(m_windows); // (PlaceFree looks for room among the ones already there)
    m_anchored = false;
    for (auto& w : all) {
        w->from = w->world;
        w->movedAt = w->hidden ? 0 : now;
        if (w->hidden) {
            Show(*w);
            w->openedAt = now;
        }
        PlaceFree(*w);
        m_windows.push_back(std::move(w));
    }
    Touched();
}

// ---------------------------------------------------------------- where they are

vr::HmdMatrix34_t Desk::Anchor() const
{
    const float c = std::cos(m_yaw), s = std::sin(m_yaw);
    return { { { c, 0, s, m_at[0] }, { 0, 1, 0, m_at[1] }, { -s, 0, c, m_at[2] } } };
}

void Desk::SetAnchor()
{
    m_anchored = m_headValid; // (no headset yet: as soon as there is)
    m_gliding = false;
    m_away = 0;
    std::fill(std::begin(m_vel), std::end(m_vel), 0.0f);
    m_yawVel = 0;
    if (!m_headValid)
        return;
    for (int i = 0; i < 3; ++i)
        m_at[i] = m_head.m[i][3];
    m_yaw = std::atan2(m_head.m[0][2], m_head.m[2][2]);
    for (const auto& w : m_windows)
        w->placed = false;
}

// The nearest free spot to where you look: the first in front of you, then beside the ones there; a full circle's front
// half goes on above.
void Desk::PlaceFree(Window& w)
{
    if (!m_anchored)
        SetAnchor();
    const float look = m_headValid ? -Wrap(std::atan2(m_head.m[0][2], m_head.m[2][2]) - m_yaw) : 0.0f;
    const float half = std::atan(w.width * 0.5f / kAhead) + 0.03f;
    for (int row = 0; row < 3; ++row) {
        const float up = -0.08f + row * 0.78f;
        struct Span { float a, b; };
        std::vector<Span> taken;
        for (const auto& o : m_windows) {
            if (o->hidden || std::fabs(o->rel.m[1][3] - up) > 0.5f)
                continue;
            const float x = o->rel.m[0][3], z = -o->rel.m[2][3], at = std::atan2(x, z), r = std::atan(o->width * 0.5f / std::max(0.3f, std::sqrt(x * x + z * z))) + 0.03f;
            taken.push_back({ at - r, at + r });
        }
        auto free = [&](float a) {
            return std::fabs(a) < 1.75f && std::none_of(taken.begin(), taken.end(), [&](const Span& s) { return a + half > s.a + 0.001f && a - half < s.b - 0.001f; });
        };
        float best = 1e9f, bestAngle = 0;
        auto offer = [&](float a) {
            if (free(a) && std::fabs(a - look) < best - 0.01f)
                best = std::fabs(a - look), bestAngle = a;
        };
        offer(look);
        for (const Span& s : taken) {
            offer(s.b + half); // (to the right first when both are as near)
            offer(s.a - half);
        }
        if (best < 1e8f || row == 2) {
            w.rel = Spot(bestAngle, up, kAhead);
            break;
        }
    }
    w.placed = false;
    if (!w.movedAt)
        w.from = Mul(Anchor(), w.rel);
}

// Small looks around leave them be. Turned well past them, or walked off, for a moment: they all glide over together.
void Desk::Glide(const Frame& f)
{
    if (!f.headValid)
        return;
    m_head = f.head;
    m_headValid = true;
    if (!Shown())
        return;
    if (!m_anchored)
        SetAnchor();
    if (!f.follow || m_held >= 0 || m_down >= 0 || m_want || media::SteadyNow() - m_usedAt < 1.5) {
        m_gliding = false;
        m_away = 0;
        return;
    }
    const float yaw = std::atan2(f.head.m[0][2], f.head.m[2][2]), turn = Wrap(yaw - m_yaw);
    const float d[3] = { f.head.m[0][3] - m_at[0], f.head.m[1][3] - m_at[1], f.head.m[2][3] - m_at[2] };
    if (!m_gliding) {
        float lo = -0.35f, hi = 0.35f; // how far around they reach
        for (const auto& w : m_windows) {
            if (w->hidden)
                continue;
            const float x = w->rel.m[0][3], z = -w->rel.m[2][3], at = std::atan2(x, z), r = std::atan(w->width * 0.5f / std::max(0.3f, std::sqrt(x * x + z * z)));
            lo = std::min(lo, at - r);
            hi = std::max(hi, at + r);
        }
        const bool away = -turn < lo - 0.45f || -turn > hi + 0.45f || std::sqrt(d[0] * d[0] + d[2] * d[2]) > 0.6f || std::fabs(d[1]) > 0.32f;
        m_away = away ? m_away + f.dt : 0;
        if (m_away < 0.7f)
            return;
        m_gliding = true;
        m_away = 0;
    }
    constexpr float k = 3.6f; // slows down as it arrives, never past it
    for (int step = 0; step < 4; ++step) {
        const float dt = f.dt / 4;
        for (int i = 0; i < 3; ++i) {
            m_vel[i] += (k * k * (f.head.m[i][3] - m_at[i]) - 2 * k * m_vel[i]) * dt;
            m_at[i] += m_vel[i] * dt;
        }
        m_yawVel += (k * k * Wrap(yaw - m_yaw) - 2 * k * m_yawVel) * dt;
        m_yaw = Wrap(m_yaw + m_yawVel * dt);
    }
    if (Length3(d) < 0.03f && std::fabs(turn) < 0.03f && Length3(m_vel) < 0.05f && std::fabs(m_yawVel) < 0.05f) {
        m_gliding = false;
        std::fill(std::begin(m_vel), std::end(m_vel), 0.0f);
        m_yawVel = 0;
    }
}

// Just under the window, a little nearer to you and the same size to your eyes however far it is.
vr::HmdMatrix34_t Desk::BarPose(const Window& w) const
{
    const float down = w.width / AspectOf(w) * 0.5f + m_barWidth * kBarH / kBarW * 0.5f;
    return Mul(w.world, vr::HmdMatrix34_t{ { { 1, 0, 0, 0 }, { 0, 1, 0, -down }, { 0, 0, 1, 0.03f } } });
}

// ---------------------------------------------------------------- the hands

Desk::Aim Desk::AimOf(const Frame& f, int h) const
{
    Aim best;
    if (!f.hand[h] || f.blocked || f.alpha < 0.5f)
        return best;
    auto cross = [&](const vr::HmdMatrix34_t& world, float width, float texW, float texH, int kind, int id, float slack) {
        const vr::HmdMatrix34_t L = Mul(Inverse(world), f.tip[h]); // the laser, seen from it
        const float oz = L.m[2][3], dz = -L.m[2][2];
        if (oz < 0.01f || dz > -0.05f)
            return;
        const float t = -oz / dz, px = width / texW;
        const float u = (L.m[0][3] - L.m[0][2] * t) / px + texW * 0.5f, v = texH * 0.5f - (L.m[1][3] - L.m[1][2] * t) / px;
        if (t < kRange && t < best.t && u > -slack && u < texW + slack && v > -slack && v < texH + slack)
            best = { kind, id, u, v, t };
    };
    for (const auto& w : m_windows)
        if (!w->hidden && w->w > 0 && w->shown) {
            cross(w->world, w->width, static_cast<float>(w->w), static_cast<float>(w->h), 1, w->id, m_down == w->id && m_mouseHand == h ? 300.0f : 0.0f); // (dragging: a little past its edge)
            if (m_barShown && m_barWindow == w->id)
                cross(BarPose(*w), m_barWidth, kBarW, kBarH, 2, w->id, 0);
        }
    if (best.kind && f.other[h] < best.t)
        return {};
    return best;
}

// One Euro filter (Casiez et al. 2012) on the laser's spot, in the window's pixels. The cutoff rises with how fast the
// hand turns (rad/s), so stillness is smoothed hard and real moves aren't held back. A jump (another window, or over
// ~4 degrees in one frame) starts afresh.
void Desk::Steady(const Frame& f, int h)
{
    Aim& a = m_aim[h];
    struct Steady& s = m_steady[h];
    const Window* w = a.kind == 1 ? Find(a.window) : nullptr;
    if (!w || w->w <= 0) {
        s.on = false;
        return;
    }
    const float radPerPx = (w->width / w->w) / std::max(a.t, 0.1f); // how far the hand turns to move one pixel
    if (!s.on || s.window != a.window || std::hypot(a.u - s.x, a.v - s.y) * radPerPx > 0.07f) {
        s = { true, a.window, a.u, a.v, 0, 0 };
        return;
    }
    const float dt = std::clamp(f.dt, 0.001f, 0.1f);
    auto alpha = [&](float cutoff) { const float tau = 1.0f / (6.2831853f * cutoff); return 1.0f / (1.0f + tau / dt); };
    const float ad = alpha(1.0f); // (the speed itself, smoothed)
    s.dx += ad * ((a.u - s.x) / dt - s.dx);
    s.dy += ad * ((a.v - s.y) / dt - s.dy);
    const float speed = std::hypot(s.dx, s.dy) * radPerPx;
    const bool squeezing = f.trigger[h] > 0.08f && !m_trigWas[h]; // (about to click: hold it steadier)
    const float k = alpha((squeezing ? 0.35f : 1.2f) + 12.0f * speed);
    s.x += k * (a.u - s.x);
    s.y += k * (a.v - s.y);
    a.u = s.x;
    a.v = s.y;
}

// A point in the room from coordinates relative to m.
static void ToWorld(const vr::HmdMatrix34_t& m, const float p[3], float out[3])
{
    for (int r = 0; r < 3; ++r)
        out[r] = m.m[r][0] * p[0] + m.m[r][1] * p[1] + m.m[r][2] * p[2] + m.m[r][3];
}

// Where hand h's laser is on window w, kept in that hand's coordinates (so it moves with the hand).
void Desk::PinSpot(const Frame& f, int h, const Window& w)
{
    const float px = w.width / static_cast<float>(std::max(1, w.w));
    const float local[3] = { (m_aim[h].u - w.w * 0.5f) * px, (w.h * 0.5f - m_aim[h].v) * px, 0.0f };
    float world[3];
    ToWorld(w.world, local, world);
    ToWorld(Inverse(f.pose[h]), world, m_pin[h]);
}

// Both hands on window w: from the window as it was when both gripped, turn by how the line between the two pinned
// spots turned, scale by how much it stretched, and anchor at the holder's spot, so both spots stay under their hands
// (the same as a card held in both hands; see Overlay::Pointers).
void Desk::TwoHands(const Frame& f, Window& w)
{
    const int h = m_holder, g = m_scaler;
    float a[3], b[3];
    ToWorld(f.pose[h], m_pin[h], a);
    ToWorld(f.pose[g], m_pin[g], b);
    const float* a0 = m_pinStart[h];
    const float* b0 = m_pinStart[g];
    float v0[3] = { b0[0] - a0[0], b0[1] - a0[1], b0[2] - a0[2] }, v[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
    const float l0 = Length3(v0), l = Length3(v);
    if (l0 < 0.01f || l < 0.01f)
        return;
    const float stretch = std::clamp(l / l0, 0.25f / m_scaleWidth, 4.0f / m_scaleWidth);
    for (int i = 0; i < 3; ++i) {
        v0[i] /= l0;
        v[i] /= l;
    }
    // The rotation taking v0 onto v (Rodrigues).
    const float axis[3] = { v0[1] * v[2] - v0[2] * v[1], v0[2] * v[0] - v0[0] * v[2], v0[0] * v[1] - v0[1] * v[0] };
    const float sn = Length3(axis), cs = v0[0] * v[0] + v0[1] * v[1] + v0[2] * v[2];
    float R[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
    if (sn > 1e-5f) {
        const float kx = axis[0] / sn, ky = axis[1] / sn, kz = axis[2] / sn;
        const float K[3][3] = { { 0, -kz, ky }, { kz, 0, -kx }, { -ky, kx, 0 } };
        float add[3][3];
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                add[r][c] = sn * K[r][c] + (1 - cs) * (K[r][0] * K[0][c] + K[r][1] * K[1][c] + K[r][2] * K[2][c]);
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                R[r][c] += add[r][c];
    }
    const vr::HmdMatrix34_t P0 = m_scaleStart;
    vr::HmdMatrix34_t P{};
    const float d[3] = { P0.m[0][3] - a0[0], P0.m[1][3] - a0[1], P0.m[2][3] - a0[2] };
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c)
            P.m[r][c] = R[r][0] * P0.m[0][c] + R[r][1] * P0.m[1][c] + R[r][2] * P0.m[2][c];
        P.m[r][3] = a[r] + stretch * (R[r][0] * d[0] + R[r][1] * d[1] + R[r][2] * d[2]);
    }
    w.world = P;
    w.width = m_scaleWidth * stretch;
    m_grab = Mul(Inverse(f.pose[h]), P); // (when one hand lets go, the other carries on from here)
}

void Desk::Hands(const Frame& f, Result& r)
{
    const double now = media::SteadyNow();
    for (int h = 0; h < 2; ++h) {
        m_aim[h] = AimOf(f, h);
        Steady(f, h);
    }

    // Carrying one: the grip. The stick pushes it away or pulls it in; the other hand's grip too, and it grows and shrinks.
    for (int h = 0; h < 2; ++h) {
        const bool grip = f.hand[h] && !f.blocked && f.grip[h] > (m_gripWas[h] ? 0.4f : 0.75f), gripped = grip && !m_gripWas[h];
        m_gripWas[h] = grip;
        const Window* on = m_aim[h].kind ? Find(m_aim[h].window) : nullptr;
        if (gripped && on && m_held < 0 && m_down < 0) {
            m_held = on->id;
            m_holder = h;
            m_scaler = -1;
            m_grab = Mul(Inverse(f.pose[h]), on->world);
            PinSpot(f, h, *on);
            r.buzz[h] = true;
        } else if (gripped && m_held >= 0 && h != m_holder && m_scaler < 0 && on && on->id == m_held) {
            m_scaler = h;
            PinSpot(f, h, *on);
            m_scaleStart = on->world;
            m_scaleWidth = on->width;
            for (int k = 0; k < 2; ++k)
                ToWorld(f.pose[k], m_pin[k], m_pinStart[k]);
            r.buzz[h] = true;
        }
    }
    if (Window* w = m_held >= 0 ? Get(m_held) : nullptr) {
        if (m_scaler >= 0 && !m_gripWas[m_scaler])
            m_scaler = -1;
        if (m_scaler >= 0 && !m_gripWas[m_holder]) { // the first hand let go: the other carries on holding it from here
            m_holder = m_scaler;
            m_scaler = -1;
            m_grab = Mul(Inverse(f.pose[m_holder]), w->world);
        }
        if (!m_gripWas[m_holder]) { // let go: it stays there
            w->rel = Mul(Inverse(Anchor()), w->world);
            w->placed = false;
            m_held = m_holder = m_scaler = -1;
        } else {
            const int h = m_holder;
            if (m_scaler >= 0) {
                TwoHands(f, *w);
                r.hold[m_scaler] |= 4;
            } else if (std::fabs(f.stickY[h]) > 0.15f) { // along the laser
                const vr::HmdMatrix34_t tip = Mul(Inverse(f.pose[h]), f.tip[h]);
                const float rel[3] = { m_grab.m[0][3] - tip.m[0][3], m_grab.m[1][3] - tip.m[1][3], m_grab.m[2][3] - tip.m[2][3] };
                const float far_ = -(rel[0] * tip.m[0][2] + rel[1] * tip.m[1][2] + rel[2] * tip.m[2][2]);
                const float move = std::clamp(far_ + f.stickY[h] * std::max(0.4f, far_) * 1.6f * f.dt, 0.25f, 5.0f) - far_;
                for (int i = 0; i < 3; ++i)
                    m_grab.m[i][3] -= tip.m[i][2] * move;
            }
            r.hold[h] |= 4 | 1;
            if (m_scaler < 0)
                w->world = Mul(f.pose[h], m_grab);
            w->movedAt = 0;
        }
    } else {
        m_held = m_holder = m_scaler = -1;
    }

    // The bar shows under the one you point at, and waits a moment when you leave it.
    int over = m_held;
    for (int h = 0; h < 2; ++h)
        if (m_aim[h].kind && over < 0 && (m_aim[h].window == m_barWindow || !m_aim[1 - h].kind || m_aim[1 - h].window != m_barWindow))
            over = m_aim[h].window;
    if (over >= 0) {
        if (over != m_barWindow)
            m_barWindow = over, ++m_barVersion;
        m_barShown = true;
        m_barSeen = now;
    } else if (m_barShown && now - m_barSeen > 0.6) {
        m_barShown = false;
        barHover = -1;
    }
    if (const Window* w = m_barShown ? Find(m_barWindow) : nullptr) {
        const float d[3] = { w->world.m[0][3] - m_head.m[0][3], w->world.m[1][3] - m_head.m[1][3], w->world.m[2][3] - m_head.m[2][3] };
        if (m_held < 0)
            m_barWidth = std::clamp(0.5f * (m_headValid ? Length3(d) : kAhead), 0.2f, 1.6f);
    }

    // What each laser is on.
    int hover = -1;
    for (int h = 0; h < 2; ++h) {
        const Aim& a = m_aim[h];
        const ImVec2 at = a.kind == 2 ? ImVec2(a.u, a.v) : ImVec2(-1, -1);
        if (std::fabs(at.x - barCursor[h].x) > 1 || std::fabs(at.y - barCursor[h].y) > 1)
            barCursor[h] = at, ++m_barVersion;
        for (int b = 0; a.kind == 2 && b < kBarTargets; ++b) {
            const ImVec4& q = barRects[b];
            if (q.z > q.x && a.u > q.x - 3 && a.u < q.z + 3 && a.v > q.y - 8 && a.v < q.w + 8)
                hover = b;
        }
        for (const auto& w : m_windows) {
            const bool on = a.kind == 1 && a.window == w->id && m_held != w->id;
            const ImVec2 p = on ? ImVec2(a.u, a.v) : ImVec2(-1, -1);
            if (std::fabs(p.x - w->dot[h].x) > 0.7f || std::fabs(p.y - w->dot[h].y) > 0.7f) {
                w->dot[h] = p;
                w->redraw = true;
                w->noteStale |= w->source.minimized;
            }
        }
        if (a.kind)
            r.owns[h] = true;
        if (a.kind == 2)
            r.hold[h] |= 2;
    }
    if (hover != barHover)
        barHover = hover, ++m_barVersion;
    if (barPress >= 0 && now - m_pressedAt > 0.2)
        barPress = -1, ++m_barVersion;
    if (!barMessage.empty() && now - m_saidAt > 3)
        barMessage.clear(), ++m_barVersion;
}

void Desk::Say(const std::string& text)
{
    barMessage = text;
    m_saidAt = media::SteadyNow();
    ++m_barVersion;
}

void Desk::PressBar(int button, int h, Result& r)
{
    Window* w = Get(m_barWindow);
    if (!w)
        return;
    barPress = button;
    m_pressedAt = media::SteadyNow();
    ++m_barVersion;
    r.buzz[h] = true;
    switch (button) {
    case kBarAdd: r.picker = true; break;
    case kBarLook:
    case kBarTouch:
        w->touch = button == kBarTouch;
        w->redraw = true;
        r.save = true;
        r.touch = w->touch;
        break;
    case kBarKeys: r.keyboard = w->id; break;
    case kBarSmaller:
    case kBarBigger:
    {
        const float was = w->width;
        w->width = std::clamp(w->width * (button == kBarBigger ? 1.15f : 1 / 1.15f), 0.25f, 4.0f);
        const float up = (w->width - was) / AspectOf(*w) * 0.5f; // from its bottom edge, so the bar stays under the laser
        w->rel = Mul(w->rel, vr::HmdMatrix34_t{ { { 1, 0, 0, 0 }, { 0, 1, 0, up }, { 0, 0, 1, 0 } } });
        w->placed = false;
        break;
    }
    case kBarAway:
        for (size_t i = 0; i < m_windows.size(); ++i)
            if (m_windows[i].get() == w) {
                Log("windows: put one away (%zu left)", m_windows.size() - 1);
                Remove(i);
                break;
            }
        break;
    default: break;
    }
}

// ---------------------------------------------------------------- the mouse and the keyboard

// A point on the picture as a point on the PC's screens.
bool Desk::ToScreen(const Window& w, ImVec2 px, POINT& at) const
{
    const RECT r = w.source.screen ? ScreenOf(w.source.monitor) : FrameOf(w.source.hwnd);
    const float x = std::clamp((px.x - kMargin) / std::max(1.0f, w.w - 2 * kMargin), 0.0f, 1.0f), y = std::clamp((px.y - kMargin) / std::max(1.0f, w.h - 2 * kMargin), 0.0f, 1.0f);
    const LONG width = r.right - r.left, height = r.bottom - r.top;
    if (width < 2 || height < 2)
        return false;
    at.x = r.left + std::min(width - 1, static_cast<LONG>(x * width));
    at.y = r.top + std::min(height - 1, static_cast<LONG>(y * height));
    return true;
}

// Whether a click there would go to this window (or a menu of its own), not to another one covering it.
bool Desk::OnTop(const Window& w, POINT at) const
{
    if (w.source.screen)
        return true;
    const HWND there = WindowFromPoint(at);
    return there && (GetAncestor(there, GA_ROOT) == w.source.hwnd || GetAncestor(there, GA_ROOTOWNER) == w.source.hwnd);
}

// To the front, without giving it the keyboard: the click does that, as with a real mouse.
void Desk::Raise(const Window& w)
{
    if (w.source.screen || IsHungAppWindow(w.source.hwnd) || dryRun)
        return;
    constexpr UINT kFlags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS;
    const bool always = (GetWindowLongW(w.source.hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    SetWindowPos(w.source.hwnd, HWND_TOPMOST, 0, 0, 0, 0, kFlags);
    if (!always)
        SetWindowPos(w.source.hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, kFlags);
}

void Desk::MoveMouse(POINT at)
{
    if (at.x == m_mouseAt.x && at.y == m_mouseAt.y)
        return;
    m_mouseAt = at;
    if (dryRun) {
        dryRun->push_back("move " + std::to_string(at.x) + " " + std::to_string(at.y));
        return;
    }
    const int x = GetSystemMetrics(SM_XVIRTUALSCREEN), y = GetSystemMetrics(SM_YVIRTUALSCREEN), w = GetSystemMetrics(SM_CXVIRTUALSCREEN), h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dx = static_cast<LONG>((static_cast<double>(at.x - x) + 0.5) * 65536.0 / std::max(1, w));
    in.mi.dy = static_cast<LONG>((static_cast<double>(at.y - y) + 0.5) * 65536.0 / std::max(1, h));
    in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    SendInput(1, &in, sizeof(in));
}

void Desk::Button(DWORD flag, DWORD data)
{
    m_usedAt = media::SteadyNow();
    if (dryRun) {
        dryRun->push_back("button " + std::to_string(flag) + " " + std::to_string(static_cast<int>(data)));
        return;
    }
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = flag;
    in.mi.mouseData = data;
    SendInput(1, &in, sizeof(in));
}

// Windows won't let a program click into one running as administrator (UIPI) unless it runs as administrator itself,
// and says nothing when it drops the click. True if the window at `at` is one of those (its process can't even be
// asked, or it runs at a higher integrity level than the panel).
static DWORD IntegrityOf(HANDLE process)
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token))
        return 0;
    DWORD level = 0, size = 0;
    alignas(TOKEN_MANDATORY_LABEL) BYTE buffer[64];
    if (GetTokenInformation(token, TokenIntegrityLevel, buffer, sizeof(buffer), &size)) {
        PSID sid = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buffer)->Label.Sid;
        level = *GetSidSubAuthority(sid, *GetSidSubAuthorityCount(sid) - 1);
    }
    CloseHandle(token);
    return level;
}

static bool AdminWindowAt(POINT at)
{
    static const DWORD mine = IntegrityOf(GetCurrentProcess());
    HWND hwnd = WindowFromPoint(at);
    DWORD pid = 0;
    if (!hwnd || !GetWindowThreadProcessId(hwnd, &pid) || pid == GetCurrentProcessId())
        return false;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return false; // (can't tell: let the click try)
    const DWORD level = IntegrityOf(process);
    CloseHandle(process);
    return level == 0 ? mine < SECURITY_MANDATORY_HIGH_RID : level > mine; // (no token to read: an elevated one, seen from below)
}

// An administrator program's menu open on the PC: the foreground thread in menu mode, run at a higher level than the panel.
static HWND AdminMenuOwner()
{
    GUITHREADINFO gi{ sizeof(gi) };
    if (!GetGUIThreadInfo(0, &gi) || !(gi.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE)))
        return nullptr;
    HWND owner = gi.hwndMenuOwner ? gi.hwndMenuOwner : gi.hwndActive;
    if (!owner)
        return nullptr;
    static const DWORD mine = IntegrityOf(GetCurrentProcess());
    DWORD pid = 0;
    GetWindowThreadProcessId(owner, &pid);
    HANDLE process = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
    const DWORD level = process ? IntegrityOf(process) : 0;
    if (process)
        CloseHandle(process);
    return (level == 0 ? mine < SECURITY_MANDATORY_HIGH_RID : level > mine) ? owner : nullptr;
}

void Desk::CheckAdminMenu(double now)
{
    if (dryRun || now - m_rightAt > 1.2)
        return;
    HWND owner = AdminMenuOwner();
    if (!owner) {
        if (m_menuSaid) { // it went (the tries below worked, or it was closed on the PC)
            Log("windows: the administrator menu closed");
            m_menuSaid = false;
            m_rightAt = -100;
        }
        return;
    }
    if (m_menuSaid)
        return;
    m_menuSaid = true;
    m_rightAt = now; // (watch it a little longer, to log whether it closed)
    // Windows may let these two through (both are below WM_USER); nothing else from the panel reaches it.
    PostMessageW(owner, WM_CANCELMODE, 0, 0);
    PostMessageW(owner, WM_KEYDOWN, VK_ESCAPE, 0);
    m_adminSpots.push_back(m_rightSpot);
    if (m_adminSpots.size() > 8)
        m_adminSpots.erase(m_adminSpots.begin());
    Log("windows: a right click opened an administrator program's menu; the panel can't move the PC's mouse while it's open");
    Say("It runs as administrator: close its menu with your PC's mouse");
}

void Desk::ReleaseMouse()
{
    if (m_down >= 0) {
        const bool swapped = GetSystemMetrics(SM_SWAPBUTTON) != 0;
        Button(swapped ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_LEFTUP);
        // Pressing on, say, a tray icon can open an administrator program's menu under the cursor; then Windows drops the
        // release and the PC's mouse stays held down. Let go again where the press went in, and come back.
        if (!dryRun && (GetAsyncKeyState(swapped ? VK_RBUTTON : VK_LBUTTON) & 0x8000)) {
            const POINT was = m_mouseAt;
            m_mouseAt = { -1, -1 };
            MoveMouse(m_downAt);
            Button(swapped ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_LEFTUP);
            m_mouseAt = { -1, -1 };
            MoveMouse(was);
            Log("windows: the release was blocked (an administrator window under the cursor); let go where it was pressed");
        }
    }
    if (m_down >= 0 && !m_dragging) { // a click, not a drag: a second one may follow (NearClick)
        m_clickedAt = media::SteadyNow();
        m_clickSpot = m_downAt;
    }
    m_down = -1;
    m_dragging = false;
}

bool Desk::NearClick(POINT at) const
{
    const double window = (dryRun ? 500 : GetDoubleClickTime()) / 1000.0;
    return media::SteadyNow() - m_clickedAt < window && std::hypot(static_cast<float>(at.x - m_clickSpot.x), static_cast<float>(at.y - m_clickSpot.y)) < 12;
}

void Desk::Mouse(const Frame& f, Result& r)
{
    const double now = media::SteadyNow();
    const bool swapped = GetSystemMetrics(SM_SWAPBUTTON) != 0; // (a left-handed mouse: the first button is the right one)
    for (int h = 0; h < 2; ++h) {
        const bool down = f.hand[h] && !f.blocked && f.trigger[h] > (m_trigWas[h] ? 0.3f : 0.7f), pulled = down && !m_trigWas[h];
        const bool click = f.hand[h] && !f.blocked && f.stickClick[h], clicked = click && !m_clickWas[h];
        m_trigWas[h] = down;
        m_clickWas[h] = click;
        const Aim a = m_aim[h];
        if (a.kind == 2) {
            if (pulled && barHover >= 0 && m_down < 0)
                PressBar(barHover, h, r);
            continue;
        }
        Window* w = a.kind == 1 ? Get(a.window) : nullptr;
        if (!w || m_held == w->id)
            continue;
        if (w->source.minimized) {
            r.hold[h] |= 2;
            if (pulled) { // Bring it back
                r.buzz[h] = true;
                Log("windows: bringing back a minimized one");
                if (!dryRun)
                    ShowWindowAsync(w->source.hwnd, SW_SHOWNOACTIVATE);
                m_checkedAt = 0;
            }
            continue;
        }
        if (!w->touch)
            continue; // Look: the game keeps all of it
        r.hold[h] |= 2 | 1 | (click ? 8u : 0u);
        if ((pulled || clicked) && m_down < 0 && !m_want) {
            POINT at;
            if (ToScreen(*w, ImVec2(a.u, a.v), at)) {
                m_mouseHand = h;
                m_want = pulled ? 1 : 2;
                m_wantWindow = w->id;
                m_wantAt = NearClick(at) ? m_clickSpot : at; // (the second of a double click: exactly on the first)
                m_wantSince = now;
                r.buzz[h] = true;
            }
        }
    }

    // A click: once nothing covers the spot.
    if (m_want) {
        Window* w = Get(m_wantWindow);
        if (!w || w->hidden) {
            m_want = 0;
        } else if (!dryRun && AdminWindowAt(m_wantAt)) { // (Windows would drop the click, or keep the button held down)
            Log("windows: not clicking an administrator window");
            Say("It runs as administrator: Windows won't let the panel click it");
            m_want = 0;
        } else if (OnTop(*w, m_wantAt)) {
            m_mouseAt = { -1, -1 }; // (the real mouse may have moved since: put it there again)
            MoveMouse(m_wantAt);
            if (m_want == 1) {
                Button(swapped ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_LEFTDOWN);
                m_down = w->id;
                m_downAt = m_wantAt;
                m_dragging = false;
            } else if (std::any_of(m_adminSpots.begin(), m_adminSpots.end(), [&](POINT p) { return std::abs(p.x - m_wantAt.x) < 14 && std::abs(p.y - m_wantAt.y) < 14; })) {
                Log("windows: not right clicking where an administrator menu opened before");
                Say("Its menu runs as administrator: right click it with your PC's mouse");
            } else {
                Button(swapped ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_RIGHTDOWN);
                Button(swapped ? MOUSEEVENTF_LEFTUP : MOUSEEVENTF_RIGHTUP);
                m_rightAt = now;
                m_rightSpot = m_wantAt;
                m_menuSaid = false;
            }
            m_want = 0;
        } else if (now - m_wantSince > 0.6) {
            Log("windows: a click didn't get through: another window covers it");
            Say("Another window covers it on your PC");
            m_want = 0;
        } else if (now - m_raisedAt > 0.15) {
            Raise(*w);
            m_raisedAt = now;
        }
    }
    CheckAdminMenu(now);
    const int h = m_mouseHand;
    if (m_down >= 0 && !m_trigWas[h])
        ReleaseMouse();

    // The mouse follows the laser. While the button's down it stays where it was pressed until the hand really moves, so a
    // click doesn't turn into a drag.
    for (const int hand : { h, 1 - h }) {
        Window* w = m_aim[hand].kind == 1 ? Get(m_aim[hand].window) : nullptr;
        if (!w || !w->touch || w->source.minimized || m_held >= 0 || m_want || (m_down >= 0 && (m_down != w->id || hand != h)))
            continue;
        POINT to;
        if (!ToScreen(*w, ImVec2(m_aim[hand].u, m_aim[hand].v), to))
            break;
        m_mouseHand = hand;
        const POINT at = NearClick(to) ? m_clickSpot : to; // (already steadied: Steady; just clicked: held on the click)
        if (m_down >= 0 && !m_dragging) {
            if (std::hypot(static_cast<float>(at.x - m_downAt.x), static_cast<float>(at.y - m_downAt.y)) < 14)
                break;
            m_dragging = true;
        }
        const float s = std::fabs(f.stickY[hand]) > 0.2f ? f.stickY[hand] : 0.0f;
        if (!(m_down >= 0 || OnTop(*w, at))) { // covered: left alone until it's clicked or scrolled
            if (s != 0 && now - m_raisedAt > 0.3) {
                Raise(*w);
                m_raisedAt = now;
            }
            break;
        }
        MoveMouse(at);
        m_wheel = s == 0 ? 0 : m_wheel + s * std::fabs(s) * 1900 * f.dt;
        if (std::fabs(m_wheel) >= 40) {
            const int send = static_cast<int>(m_wheel);
            // The wheel goes to whatever is under the real cursor: if the mouse or a game moved it since our last
            // move (which MoveMouse skips when the laser holds still), put it back on this window first.
            POINT real{};
            if (!dryRun && GetCursorPos(&real) && (real.x != m_mouseAt.x || real.y != m_mouseAt.y)) {
                m_mouseAt = { -1, -1 };
                MoveMouse(at);
            }
            Button(MOUSEEVENTF_WHEEL, static_cast<DWORD>(send));
            m_wheel -= send;
        }
        break;
    }
}

bool Desk::Type(int id, int vk, wchar_t character, const Mods& mods)
{
    Window* w = Get(id);
    if (!w || w->hidden || w->source.minimized)
        return false;
    // Only ever into the window it's for: it gets the keyboard first, or nothing is typed.
    if (!w->source.screen && !dryRun) {
        auto has = [&] {
            const HWND fg = GetForegroundWindow();
            return fg && (fg == w->source.hwnd || GetAncestor(fg, GA_ROOTOWNER) == w->source.hwnd);
        };
        if (!has()) {
            const DWORD mine = GetCurrentThreadId(), theirs = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
            const bool joined = theirs && theirs != mine && !IsHungAppWindow(GetForegroundWindow()) && AttachThreadInput(mine, theirs, TRUE);
            SetForegroundWindow(w->source.hwnd);
            if (joined)
                AttachThreadInput(mine, theirs, FALSE);
            if (!has()) {
                Say("Click in the window first");
                return false;
            }
        }
    }
    m_usedAt = media::SteadyNow();
    Mods m = mods;
    if (character && (m.ctrl || m.alt || m.win)) { // a shortcut: the key itself
        const SHORT key = VkKeyScanW(character);
        if (key == -1)
            return false;
        vk = key & 0xFF;
        // ... with the modifiers this PC's layout needs for that character (German Ctrl + "=" is Ctrl+Shift+0)
        m.shift |= (key & 0x100) != 0;
        m.ctrl |= (key & 0x200) != 0;
        m.alt |= (key & 0x400) != 0;
        character = 0;
    }
    if (dryRun) {
        dryRun->push_back("key " + std::to_string(vk) + " " + std::to_string(static_cast<int>(character)) + (m.shift ? " shift" : "") + (m.ctrl ? " ctrl" : "") + (m.alt ? " alt" : "") + (m.win ? " win" : ""));
        return true;
    }
    std::vector<INPUT> in;
    auto key = [&](WORD code, WORD scan, DWORD flags) {
        INPUT i{};
        i.type = INPUT_KEYBOARD;
        i.ki.wVk = code;
        i.ki.wScan = scan;
        i.ki.dwFlags = flags;
        in.push_back(i);
    };
    auto press = [&](int code, bool up) {
        const bool extended = code == VK_LEFT || code == VK_RIGHT || code == VK_UP || code == VK_DOWN || code == VK_PRIOR || code == VK_NEXT || code == VK_END || code == VK_HOME ||
                              code == VK_DELETE || code == VK_LWIN;
        key(static_cast<WORD>(code), static_cast<WORD>(MapVirtualKeyW(code, MAPVK_VK_TO_VSC)), (extended ? KEYEVENTF_EXTENDEDKEY : 0) | (up ? KEYEVENTF_KEYUP : 0));
    };
    if (character) {
        key(0, character, KEYEVENTF_UNICODE);
        key(0, character, KEYEVENTF_UNICODE | KEYEVENTF_KEYUP);
    } else {
        const std::pair<bool, int> held[] = { { m.ctrl, VK_CONTROL }, { m.alt, VK_MENU }, { m.shift, VK_SHIFT }, { m.win, VK_LWIN } };
        for (const auto& [on, code] : held)
            if (on)
                press(code, false);
        press(vk, false);
        press(vk, true);
        for (int i = 3; i >= 0; --i)
            if (held[i].first)
                press(held[i].second, true);
    }
    return SendInput(static_cast<UINT>(in.size()), in.data(), sizeof(INPUT)) == in.size();
}

// ---------------------------------------------------------------- the pictures

bool Desk::Blit(Window& w)
{
    Capture* c = w.capture.get();
    if (!c || !c->view || !w.picture.rtv)
        return false;
    Constants k{};
    k.size[0] = static_cast<float>(w.w);
    k.size[1] = static_cast<float>(w.h);
    k.uvScale[0] = std::min(1.0f, static_cast<float>(c->size.Width) / c->texW);
    k.uvScale[1] = std::min(1.0f, static_cast<float>(c->size.Height) / c->texH);
    const bool hot = w.dot[0].x >= 0 || w.dot[1].x >= 0 || m_held == w.id;
    const ImVec4 edge = hot ? ImVec4(0.84f, 0.61f, 1.0f, 1) : col::Pale;
    k.edge[0] = edge.x, k.edge[1] = edge.y, k.edge[2] = edge.z;
    k.edge[3] = hot ? 4.5f : 3.0f; // how thick
    for (int h = 0; h < 2; ++h) {
        k.dots[h][0] = w.dot[h].x, k.dots[h][1] = w.dot[h].y;
        k.dots[h][2] = w.dot[h].x >= 0 ? 1.0f : 0.0f;
        k.dots[h][3] = m_trigWas[h] && w.touch ? 1.0f : 0.0f;
    }
    k.seed = static_cast<float>(w.id) * 1.7f;
    k.radius = 14;
    k.margin = kMargin;
    ID3D11DeviceContext* x = m_context.Get();
    x->UpdateSubresource(m_constants.Get(), 0, nullptr, &k, 0, 0);
    const D3D11_VIEWPORT vp{ 0, 0, k.size[0], k.size[1], 0, 1 };
    const float clear[4] = {};
    ID3D11RenderTargetView* rtv = w.picture.rtv.Get();
    x->OMSetRenderTargets(1, &rtv, nullptr);
    x->ClearRenderTargetView(rtv, clear);
    x->RSSetViewports(1, &vp);
    x->RSSetState(m_raster.Get());
    x->OMSetBlendState(m_blend.Get(), nullptr, 0xFFFFFFFF);
    x->OMSetDepthStencilState(m_depth.Get(), 0);
    x->IASetInputLayout(nullptr);
    x->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    x->VSSetShader(m_vs.Get(), nullptr, 0);
    x->GSSetShader(nullptr, nullptr, 0);
    x->PSSetShader(m_ps.Get(), nullptr, 0);
    x->PSSetConstantBuffers(0, 1, m_constants.GetAddressOf());
    x->PSSetSamplers(0, 1, m_sampler.GetAddressOf());
    x->PSSetShaderResources(0, 1, c->view.GetAddressOf());
    x->Draw(3, 0);
    ID3D11ShaderResourceView* none = nullptr;
    ID3D11RenderTargetView* noTarget = nullptr;
    x->PSSetShaderResources(0, 1, &none);
    x->OMSetRenderTargets(1, &noTarget, nullptr);
    return true;
}

void Desk::CaptureFrames(const Frame& f)
{
    const double now = media::SteadyNow();
    for (const auto& p : m_windows) {
        Window& w = *p;
        if (w.hidden || w.source.minimized || !w.capture)
            continue;
        // Behind you: nothing is taken, and Windows stops making pictures once its two are full.
        if (f.headValid && w.w > 0) {
            const float d[3] = { w.world.m[0][3] - f.head.m[0][3], w.world.m[1][3] - f.head.m[1][3], w.world.m[2][3] - f.head.m[2][3] };
            const float l = Length3(d), ahead = -(f.head.m[0][2] * d[0] + f.head.m[1][2] * d[1] + f.head.m[2][2] * d[2]) / std::max(0.01f, l);
            if (l > w.width && ahead < 0.2f)
                continue;
        }
        const bool hot = w.dot[0].x >= 0 || w.dot[1].x >= 0;
        Capture& c = *w.capture;
        if (now - w.frameAt > (hot || Shown() == 1 ? 1 / 62.0 : 1 / 31.0)) { // 60 a second for the one you use, 30 for the others
            try {
                wgc::Direct3D11CaptureFrame frame{ nullptr };
                if (c.last && !c.view)
                    c.last = nullptr;
                while (auto next = c.pool.TryGetNextFrame()) { // (the newest of what's waiting)
                    if (frame)
                        frame.Close();
                    frame = next;
                }
                if (frame) {
                    w.frameAt = now;
                    if (c.last)
                        c.last.Close();
                    c.last = frame;
                    const auto size = frame.ContentSize();
                    ComPtr<ID3D11Texture2D> tex;
                    const auto access = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
                    winrt::check_hresult(access->GetInterface(IID_PPV_ARGS(&tex)));
                    D3D11_TEXTURE2D_DESC td{};
                    tex->GetDesc(&td);
                    c.texW = static_cast<int>(td.Width);
                    c.texH = static_cast<int>(td.Height);
                    c.view.Reset();
                    winrt::check_hresult(m_device->CreateShaderResourceView(tex.Get(), nullptr, &c.view));
                    const bool resized = size.Width != c.size.Width || size.Height != c.size.Height;
                    c.size = { std::max(1, size.Width), std::max(1, size.Height) };
                    const float k = std::min({ 1.0f, kLongest / c.size.Width, kTallest / c.size.Height });
                    const int tw = std::max(64, static_cast<int>(c.size.Width * k)) + static_cast<int>(2 * kMargin), th = std::max(48, static_cast<int>(c.size.Height * k)) + static_cast<int>(2 * kMargin);
                    if (tw != w.w || th != w.h || !w.picture.rtv) {
                        const float was = w.w > 0 ? AspectOf(w) : 0;
                        Offscreen fresh;
                        if (!fresh.Create(m_device.Get(), tw, th))
                            continue;
                        w.picture = fresh;
                        w.view.Reset();
                        m_device->CreateShaderResourceView(fresh.texture.Get(), nullptr, &w.view);
                        w.w = tw;
                        w.h = th;
                        if (was > 0) // resized on the PC: the same size per pixel as far as it goes
                            w.width = std::clamp(w.width * std::sqrt(AspectOf(w) / was), 0.25f, 4.0f);
                        w.placed = false;
                        Touched();
                    }
                    if (resized)
                        c.pool.Recreate(c.device, wgd::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, c.size);
                    w.redraw = true;
                }
            } catch (const winrt::hresult_error& e) {
                Log("windows: a picture failed: 0x%08X", static_cast<unsigned>(e.code().value));
                w.capture.reset();
                continue;
            }
        }
        if (!w.redraw || !Blit(w))
            continue;
        w.redraw = false;
        if (w.overlay != vr::k_ulOverlayHandleInvalid) {
            const vr::Texture_t t{ w.picture.texture.Get(), vr::TextureType_DirectX, vr::ColorSpace_Auto };
            vr::VROverlay()->SetOverlayTexture(w.overlay, &t);
        }
        w.shown = true; // (PlaceOverlays shows it)
    }
}

void Desk::PlaceOverlays(const Frame& f)
{
    const double now = media::SteadyNow();
    vr::IVROverlay* const vo = m_overlays ? vr::VROverlay() : nullptr;
    for (const auto& p : m_windows) {
        Window& w = *p;
        const bool ready = !w.hidden && w.shown;
        const float age = static_cast<float>(now - w.openedAt), flight = w.movedAt > 0 ? static_cast<float>((now - w.movedAt) / kFly) : 1.0f;
        const bool moving = m_gliding || age < 0.3f || flight < 1.1f || m_held == w.id;
        if (m_held != w.id) {
            const vr::HmdMatrix34_t to = Mul(Anchor(), w.rel);
            if (flight < 1) {
                const float s = std::clamp(flight, 0.0f, 1.0f), e = 1 - (1 - s) * (1 - s) * (1 - s);
                w.world = Blend(w.from, to, e, e);
            } else {
                w.world = to;
                if (flight > 1.1f)
                    w.movedAt = 0;
            }
        }
        if (w.overlay == vr::k_ulOverlayHandleInvalid || !vo)
            continue;
        const bool fading = w.hidden && w.shown && now - w.hiddenAt < kFadeOut; // just hidden: on its way out
        const float swap = w.swappedAt > 0 ? std::clamp(static_cast<float>((now - w.swappedAt) / 0.25), 0.0f, 1.0f) : 1.0f;
        const float swapE = 1 - (1 - swap) * (1 - swap); // (minimized or back: from faint and a little smaller)
        const float alpha = ready ? f.alpha * std::min(1.0f, age / 0.15f) * (0.3f + 0.7f * swapE) : fading ? f.alpha * (1 - FadeOutAt(now - w.hiddenAt)) : 0.0f;
        const bool swapping = swap < 1;
        if (fading)
            vo->SetOverlayWidthInMeters(w.overlay, w.width * (1 - 0.18f * FadeOutAt(now - w.hiddenAt)));
        if (ready && (moving || !w.placed || swapping)) {
            const float grow = (age < 0.25f ? 0.82f + 0.18f * (1 - (1 - age / 0.25f) * (1 - age / 0.25f)) : 1.0f) * (0.94f + 0.06f * swapE);
            vo->SetOverlayWidthInMeters(w.overlay, w.width * grow);
            if (m_held == w.id && m_scaler < 0 && f.hand[m_holder]) // rides the controller, so it never trails the hand
                vo->SetOverlayTransformTrackedDeviceRelative(w.overlay, f.device[m_holder], &m_grab);
            else
                vo->SetOverlayTransformAbsolute(w.overlay, vr::TrackingUniverseStanding, &w.world);
            w.placed = !moving;
        }
        if (alpha != w.alpha) {
            vo->SetOverlayAlpha(w.overlay, alpha);
            if ((alpha > 0) != (w.alpha > 0))
                alpha > 0 ? vo->ShowOverlay(w.overlay) : vo->HideOverlay(w.overlay);
            w.alpha = alpha;
        }
    }
    PlaceBar(f);
}

// The bar under the window pointed at: placed, faded in and out, and leaving with its window. Also runs once no window
// is left (Update), or a bar whose window was just closed would freeze where it was (seen 2026-12-20).
void Desk::PlaceBar(const Frame& f)
{
    vr::IVROverlay* const vo = m_overlays ? vr::VROverlay() : nullptr;
    const double now = media::SteadyNow();
    if (m_barOverlay == vr::k_ulOverlayHandleInvalid || !vo)
        return;
    const Window* w = m_barShown ? Find(m_barWindow) : nullptr;
    const bool want = w && w->shown && !w->hidden && m_barDrawn != 0 && f.alpha > 0.5f;
    // Its window closing or being put away: the bar shrinks toward the window's middle and fades with it.
    const bool leaving = !want && m_barAlpha > 0 && (m_barGone || (w && w->hidden));
    if (leaving) {
        if (m_barLeaveAt == 0)
            m_barLeaveAt = w && w->hidden ? w->hiddenAt : now;
        const float e = FadeOutAt(now - m_barLeaveAt), scale = 1 - 0.18f * e; // (the window's own: FadeLeaving, PlaceOverlays)
        vr::HmdMatrix34_t pose = m_barPose;
        for (int i = 0; i < 3; ++i)
            pose.m[i][3] = m_barCenter[i] + (m_barPose.m[i][3] - m_barCenter[i]) * scale;
        m_barAlpha = std::max(0.0f, 1 - e);
        m_barFadedAt = now;
        vo->SetOverlayWidthInMeters(m_barOverlay, m_barWidth * scale);
        vo->SetOverlayTransformAbsolute(m_barOverlay, vr::TrackingUniverseStanding, &pose);
        vo->SetOverlayAlpha(m_barOverlay, m_barAlpha * f.alpha);
        if (m_barAlpha <= 0) {
            m_barGone = false;
            m_barLeaveAt = 0;
            m_barVisible = false;
            vo->HideOverlay(m_barOverlay);
        }
        return;
    }
    m_barGone = false;
    m_barLeaveAt = 0;
    if (w && want)
        for (int i = 0; i < 3; ++i)
            m_barCenter[i] = w->world.m[i][3];
    // It fades in over 0.12 s and out over 0.15 s, growing from 94 % (it used to pop); fading out, it stays where it was.
    const float dt = m_barFadedAt > 0 ? static_cast<float>(std::min(0.1, now - m_barFadedAt)) : 0.0f;
    m_barFadedAt = now;
    m_barAlpha = want ? std::min(1.0f, m_barAlpha + dt / 0.12f) : std::max(0.0f, m_barAlpha - dt / 0.15f);
    const float shown = 1 - (1 - m_barAlpha) * (1 - m_barAlpha), width = m_barWidth * (0.94f + 0.06f * shown);
    if (want) {
        const vr::HmdMatrix34_t target = BarPose(*w);
        if (m_barPosedFor != w->id && m_barPosedFor >= 0 && m_barAlpha > 0.05f) { // under another window: glide over
            m_barGlideFrom = m_barPose;
            m_barGlideAt = now;
        }
        m_barPosedFor = w->id;
        const float g = std::clamp(static_cast<float>((now - m_barGlideAt) / 0.16), 0.0f, 1.0f), ge = 1 - (1 - g) * (1 - g) * (1 - g);
        m_barPose = g < 1 ? Blend(m_barGlideFrom, target, ge, ge) : target;
        vo->SetOverlayWidthInMeters(m_barOverlay, width);
        if (m_held == w->id && m_scaler < 0 && f.hand[m_holder]) {
            const vr::HmdMatrix34_t rel = Mul(Inverse(f.pose[m_holder]), m_barPose);
            vo->SetOverlayTransformTrackedDeviceRelative(m_barOverlay, f.device[m_holder], &rel);
        } else {
            vo->SetOverlayTransformAbsolute(m_barOverlay, vr::TrackingUniverseStanding, &m_barPose);
        }
    } else if (m_barAlpha > 0) {
        vo->SetOverlayWidthInMeters(m_barOverlay, width);
        vo->SetOverlayTransformAbsolute(m_barOverlay, vr::TrackingUniverseStanding, &m_barPose);
    }
    vo->SetOverlayAlpha(m_barOverlay, shown);
    const bool visible = m_barAlpha > 0;
    if (visible != m_barVisible) {
        m_barVisible = visible;
        visible ? vo->ShowOverlay(m_barOverlay) : vo->HideOverlay(m_barOverlay);
    }
}

// ---------------------------------------------------------------- every loop

Desk::Result Desk::Update(const Frame& f)
{
    Result r;
    if (!m_started)
        return r;
    const double now = media::SteadyNow();
    TakeList();
    if (f.headValid) {
        m_head = f.head;
        m_headValid = true;
    }
    FadeLeaving(f);
    if (m_windows.empty()) {
        if (m_barVisible) // (its window was the last: it still leaves)
            PlaceBar(f);
        return r;
    }
    const DPI_AWARENESS_CONTEXT dpi = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (now - m_checkedAt > 0.5) { // closed, minimized or brought back on the PC?
        m_checkedAt = now;
        for (size_t i = m_windows.size(); i-- > 0;) {
            Window& w = *m_windows[i];
            if (w.source.screen)
                continue;
            if (!IsWindow(w.source.hwnd)) {
                Log("windows: one was closed on the PC");
                Remove(i);
                continue;
            }
            if (const bool minimized = IsIconic(w.source.hwnd); minimized != w.source.minimized) {
                w.source.minimized = minimized;
                w.redraw = w.noteStale = true;
                w.swappedAt = now;
                w.placed = false; // (placed again: its width eases back, below)
                if (minimized && m_down == w.id)
                    ReleaseMouse();
                if (!minimized && !w.hidden)
                    Show(w);
                Touched();
            }
            wchar_t title[256];
            title[InternalGetWindowText(w.source.hwnd, title, 256)] = 0;
            if (std::string t = ShortTitle(Utf8(title), w.source.app); !t.empty() && t != w.source.title) {
                w.source.title = std::move(t);
                w.noteStale = true;
                ++m_barVersion;
                Touched();
            }
        }
    }
    Glide(f);
    Hands(f, r);
    Mouse(f, r);
    CaptureFrames(f);
    PlaceOverlays(f);
    SetThreadDpiAwarenessContext(dpi);
    return r;
}

std::vector<Extra> Desk::Draws()
{
    std::vector<Extra> out;
    if (BarDirty())
        out.push_back({ nullptr, m_bar.rtv.Get(), kBarW, kBarH, -1 });
    for (const auto& p : m_windows) {
        Window& w = *p;
        if (w.hidden || !w.source.minimized || !w.noteStale)
            continue;
        if (!w.noteH) {
            w.noteH = std::clamp(static_cast<int>(kNoteW / AspectOf(w)), 320, 860);
            w.note.Create(m_device.Get(), kNoteW, w.noteH);
            if (w.w == 0) // (never seen: the note is its picture's size too)
                w.w = kNoteW, w.h = w.noteH;
        }
        out.push_back({ nullptr, w.note.rtv.Get(), kNoteW, w.noteH, w.id });
    }
    return out;
}

void Desk::Submit()
{
    vr::IVROverlay* const vo = m_overlays ? vr::VROverlay() : nullptr;
    if (BarDirty()) {
        m_barDrawn = m_barVersion;
        if (vo && m_barOverlay != vr::k_ulOverlayHandleInvalid) {
            const vr::Texture_t t{ m_bar.texture.Get(), vr::TextureType_DirectX, vr::ColorSpace_Auto };
            vo->SetOverlayTexture(m_barOverlay, &t);
        }
    }
    for (const auto& p : m_windows) {
        Window& w = *p;
        if (w.hidden || !w.source.minimized || !w.noteStale || !w.noteH)
            continue;
        w.noteStale = false;
        w.shown = true;
        if (vo && w.overlay != vr::k_ulOverlayHandleInvalid) {
            const vr::Texture_t t{ w.note.texture.Get(), vr::TextureType_DirectX, vr::ColorSpace_Auto };
            vo->SetOverlayTexture(w.overlay, &t);
        }
    }
}

} // namespace panel::desk
