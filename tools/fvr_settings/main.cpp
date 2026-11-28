// fvr_settings - the FragmentsVR settings panel.
//
// Normally started by the driver when SteamVR starts: it adds a "FragmentsVR" tab to
// the SteamVR dashboard, used with the controller laser. Other modes:
//   fvr_settings.exe --desktop                       the same panel in a desktop window
//   fvr_settings.exe --vrview                        desktop mirror of the headset (our VR View)
//   fvr_settings.exe --screenshot out.png [--page N]  render one page to a PNG (for checking the design)
//
// The driver owns every setting (see driver/src/live_settings.*); this app only shows
// them and sends changes, through SteamVR's driver debug channel:
//   "settings"          -> key|group|label|unit|kind|min|max|value|live|default|description lines
//   "set <key> <value>" -> "ok" or "error: ..."
//   "stats"             -> key=value lines (frame rate, bitrate, connection, ...)
//
// It only redraws while visible (and flushes each frame), so it costs nothing when the
// dashboard is closed.

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>

#include <openvr.h>

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wincodec.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace {

// ---------------------------------------------------------------- logging

FILE* g_log = nullptr;

void Log(const char* fmt, ...)
{
    if (!g_log)
        return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(g_log, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list args;
    va_start(args, fmt);
    vfprintf(g_log, fmt, args);
    va_end(args);
    fputc('\n', g_log);
    fflush(g_log);
}

std::filesystem::path ExeDir()
{
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    return std::filesystem::path(exe).parent_path();
}

void OpenLog(const wchar_t* name)
{
    g_log = _wfsopen((ExeDir() / name).c_str(), L"w", _SH_DENYNO); // readable while we run
}

constexpr int kPanelWidth = 1400;
constexpr int kPanelHeight = 900;
constexpr char kOverlayKey[] = "fragmentsvr.settings";

// ---------------------------------------------------------------- look

namespace col {
const ImVec4 Bg(0.043f, 0.047f, 0.063f, 1.0f);       // near-black, like the logo's background
const ImVec4 Sidebar(0.031f, 0.035f, 0.047f, 1.0f);
const ImVec4 Card(0.085f, 0.095f, 0.125f, 0.80f); // translucent: the backdrop glows show through
const ImVec4 CardHover(0.098f, 0.110f, 0.145f, 1.0f);
const ImVec4 Line(0.16f, 0.18f, 0.23f, 1.0f);
const ImVec4 Text(0.91f, 0.92f, 0.95f, 1.0f);
const ImVec4 Dim(0.54f, 0.57f, 0.64f, 1.0f);
const ImVec4 Accent(0.36f, 0.88f, 0.92f, 1.0f);       // cyan
const ImVec4 Accent2(0.89f, 0.36f, 0.85f, 1.0f);      // magenta, from the logo's RGB fringes
const ImVec4 Good(0.35f, 0.86f, 0.55f, 1.0f);
const ImVec4 Warn(0.98f, 0.74f, 0.30f, 1.0f);
const ImVec4 Bad(0.97f, 0.40f, 0.40f, 1.0f);
} // namespace col

ImU32 U32(const ImVec4& c, float alpha = 1.0f)
{
    return ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, c.w * alpha));
}

struct Fonts
{
    ImFont* regular = nullptr;
    ImFont* semibold = nullptr;
    float base = 18.0f; // regular text size; everything else scales from it
} g_fonts;

float S() { return g_fonts.base / 18.0f; } // layout scale (1 on desktop, larger in VR)

void SetupStyle(float baseSize)
{
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // nothing to remember about window layout
    g_fonts.base = baseSize;
    const char* regular = "C:\\Windows\\Fonts\\segoeui.ttf";
    const char* semibold = "C:\\Windows\\Fonts\\seguisb.ttf";
    if (std::filesystem::exists(regular))
        g_fonts.regular = io.Fonts->AddFontFromFileTTF(regular, baseSize);
    if (std::filesystem::exists(semibold))
        g_fonts.semibold = io.Fonts->AddFontFromFileTTF(semibold, baseSize);
    if (!g_fonts.regular)
        g_fonts.regular = io.Fonts->AddFontDefault();
    if (!g_fonts.semibold)
        g_fonts.semibold = g_fonts.regular;

    ImGuiStyle& s = ImGui::GetStyle();
    ImGui::StyleColorsDark(&s);
    s.FontSizeBase = baseSize;
    const float k = S();
    s.WindowPadding = ImVec2(0, 0);
    s.WindowBorderSize = 0;
    s.ChildBorderSize = 0;
    s.FramePadding = ImVec2(12 * k, 8 * k);
    s.ItemSpacing = ImVec2(12 * k, 10 * k);
    s.FrameRounding = 8 * k;
    s.ChildRounding = 14 * k;
    s.GrabRounding = 8 * k;
    s.GrabMinSize = 18 * k;
    s.ScrollbarSize = 10 * k;
    s.ScrollbarRounding = 8 * k;
    s.Colors[ImGuiCol_WindowBg] = col::Bg;
    s.Colors[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    s.Colors[ImGuiCol_Text] = col::Text;
    s.Colors[ImGuiCol_TextDisabled] = col::Dim;
    s.Colors[ImGuiCol_FrameBg] = ImVec4(0.12f, 0.13f, 0.17f, 1.0f);
    s.Colors[ImGuiCol_FrameBgHovered] = ImVec4(0.15f, 0.16f, 0.21f, 1.0f);
    s.Colors[ImGuiCol_FrameBgActive] = ImVec4(0.17f, 0.19f, 0.25f, 1.0f);
    s.Colors[ImGuiCol_SliderGrab] = col::Accent;
    s.Colors[ImGuiCol_SliderGrabActive] = ImVec4(0.65f, 0.97f, 1.0f, 1.0f);
    s.Colors[ImGuiCol_Button] = ImVec4(0.12f, 0.13f, 0.17f, 1.0f);
    s.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.16f, 0.18f, 0.23f, 1.0f);
    s.Colors[ImGuiCol_ButtonActive] = ImVec4(0.20f, 0.22f, 0.28f, 1.0f);
    s.Colors[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    s.Colors[ImGuiCol_ScrollbarGrab] = col::Line;
}

// ---------------------------------------------------------------- driver link

struct SettingRow
{
    std::string key, group, label, unit, kind, description;
    float min = 0, max = 1, value = 0, defaultValue = 0;
    bool live = true;
};

// Talks to the driver on its own thread, so the panel's drawing never waits on SteamVR.
// The UI works on its own copy of the settings and calls Sync() to pick up new data.
class DriverLink
{
public:
    void Start()
    {
        m_running = true;
        m_thread = std::thread([this] { Worker(); });
    }
    void Stop()
    {
        m_running = false;
        if (m_thread.joinable())
            m_thread.join();
    }
    void SetWanted(bool wanted) { m_wanted = wanted; }
    void SetLevelsWanted(bool wanted) { m_levelsWanted = wanted; } // audio meters (Audio page open)

    // Copies the latest data into the UI fields. True if anything changed.
    bool Sync()
    {
        std::lock_guard l(m_mutex);
        if (m_version == m_syncedVersion)
            return false;
        m_syncedVersion = m_version;
        ++syncs;
        connected = m_connected;
        stats = m_stats;
        statsVersion = m_statsVersion;
        levels = m_levels;
        if (!m_lastError.empty())
            lastError = m_lastError;
        std::vector<SettingRow> rows = m_settings;
        for (SettingRow& r : rows) {
            const bool pending = m_pending.count(r.key) != 0;
            for (const SettingRow& old : settings) {
                if (old.key == r.key && (old.key == editing || pending))
                    r.value = old.value; // keep what the user is dragging / just sent
            }
        }
        settings = std::move(rows);
        return true;
    }

    void Set(const SettingRow& r)
    {
        std::lock_guard l(m_mutex);
        m_pending[r.key] = r.value;
    }

    std::string Stat(const char* key) const
    {
        auto it = stats.find(key);
        return it == stats.end() ? std::string() : it->second;
    }
    float StatF(const char* key) const { return std::strtof(Stat(key).c_str(), nullptr); }
    float Level(const char* key) const // dBFS, -100 = silent / unknown
    {
        auto it = levels.find(key);
        return it == levels.end() ? -100.0f : std::strtof(it->second.c_str(), nullptr);
    }
    bool StatB(const char* key) const { return Stat(key) == "1"; }

    // UI-side copies (UI thread only).
    std::vector<SettingRow> settings;
    std::map<std::string, std::string> stats;
    std::map<std::string, std::string> levels;
    std::string lastError;
    bool connected = false;
    std::string editing;
    uint64_t syncs = 0; // bumps whenever new data arrives
    uint64_t statsVersion = 0; // bumps only when `stats` is refreshed (~2x a second)

private:
    static bool Request(const std::string& request, std::string* reply)
    {
        vr::IVRDebug* debug = vr::VRDebug();
        if (!debug)
            return false;
        std::vector<char> buf(32 * 1024);
        debug->DriverDebugRequest(vr::k_unTrackedDeviceIndex_Hmd, request.c_str(), buf.data(), static_cast<uint32_t>(buf.size()));
        *reply = buf.data();
        return true;
    }

    static std::vector<SettingRow> ParseSettings(const std::string& text)
    {
        std::vector<SettingRow> rows;
        std::istringstream in(text);
        std::string line;
        while (std::getline(in, line)) {
            std::vector<std::string> f;
            std::stringstream ls(line);
            std::string part;
            while (std::getline(ls, part, '|'))
                f.push_back(part);
            if (f.size() < 10)
                continue;
            SettingRow r;
            r.key = f[0]; r.group = f[1]; r.label = f[2]; r.unit = f[3]; r.kind = f[4];
            r.min = std::strtof(f[5].c_str(), nullptr);
            r.max = std::strtof(f[6].c_str(), nullptr);
            r.value = std::strtof(f[7].c_str(), nullptr);
            r.live = f[8] == "1";
            r.defaultValue = std::strtof(f[9].c_str(), nullptr);
            if (f.size() > 10)
                r.description = f[10];
            rows.push_back(r);
        }
        return rows;
    }

    static std::map<std::string, std::string> ParseStats(const std::string& text)
    {
        std::map<std::string, std::string> m;
        std::istringstream in(text);
        std::string line;
        while (std::getline(in, line)) {
            const size_t eq = line.find('=');
            if (eq != std::string::npos)
                m[line.substr(0, eq)] = line.substr(eq + 1);
        }
        return m;
    }

    void Worker()
    {
        auto lastRefresh = std::chrono::steady_clock::now() - std::chrono::seconds(10);
        auto lastLevels = lastRefresh;
        while (m_running) {
            std::map<std::string, float> pending;
            {
                std::lock_guard l(m_mutex);
                pending.swap(m_pending);
            }
            std::string error;
            for (const auto& [key, value] : pending) {
                char req[256];
                snprintf(req, sizeof(req), "set %s %g", key.c_str(), value);
                std::string reply;
                Request(req, &reply);
                if (reply.rfind("error", 0) == 0)
                    error = reply;
            }
            const auto now = std::chrono::steady_clock::now();
            if (!pending.empty() || (m_wanted && now - lastRefresh > std::chrono::milliseconds(500))) {
                lastRefresh = now;
                std::string text, stats;
                const bool ok = Request("settings", &text) && text.find('|') != std::string::npos;
                std::vector<SettingRow> rows = ok ? ParseSettings(text) : std::vector<SettingRow>{};
                Request("stats", &stats);
                std::lock_guard l(m_mutex);
                m_connected = ok;
                if (ok)
                    m_settings = std::move(rows);
                m_stats = ParseStats(stats);
                ++m_statsVersion;
                if (!error.empty())
                    m_lastError = error;
                ++m_version;
            }
            if (m_wanted && m_levelsWanted && now - lastLevels > std::chrono::milliseconds(50)) {
                lastLevels = now;
                std::string text;
                Request("levels", &text);
                std::lock_guard l(m_mutex);
                m_levels = ParseStats(text);
                ++m_version;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
    }

    std::thread m_thread;
    std::atomic<bool> m_running{ false };
    std::atomic<bool> m_wanted{ false };
    std::atomic<bool> m_levelsWanted{ false };
    std::mutex m_mutex;
    std::map<std::string, float> m_pending;
    std::vector<SettingRow> m_settings;
    std::map<std::string, std::string> m_stats;
    std::map<std::string, std::string> m_levels;
    uint64_t m_statsVersion = 0;
    std::string m_lastError;
    bool m_connected = false;
    uint64_t m_version = 0;
    uint64_t m_syncedVersion = 0;
};

// ---------------------------------------------------------------- images (WIC)

ComPtr<IWICImagingFactory> Wic()
{
    static ComPtr<IWICImagingFactory> factory;
    if (!factory) {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    }
    return factory;
}

ComPtr<ID3D11ShaderResourceView> LoadTexture(ID3D11Device* device, const std::filesystem::path& file, ImVec2* size)
{
    auto wic = Wic();
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> conv;
    if (!wic || FAILED(wic->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return nullptr;
    UINT w = 0, h = 0;
    conv->GetSize(&w, &h);
    std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 4);
    conv->CopyPixels(nullptr, w * 4, static_cast<UINT>(pixels.size()), pixels.data());

    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{ pixels.data(), w * 4, 0 };
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    if (FAILED(device->CreateTexture2D(&td, &init, &tex)) || FAILED(device->CreateShaderResourceView(tex.Get(), nullptr, &srv)))
        return nullptr;
    *size = ImVec2(static_cast<float>(w), static_cast<float>(h));
    return srv;
}

bool SavePng(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* source, const std::filesystem::path& file)
{
    D3D11_TEXTURE2D_DESC td;
    source->GetDesc(&td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device->CreateTexture2D(&td, nullptr, &staging)))
        return false;
    context->CopyResource(staging.Get(), source);
    D3D11_MAPPED_SUBRESOURCE map;
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map)))
        return false;

    bool ok = false;
    auto wic = Wic();
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    if (wic && SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(file.c_str(), GENERIC_WRITE)) &&
        SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
        SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) && SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) &&
        SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(td.Width, td.Height))) {
        // The PNG encoder wants BGRA; swizzle our RGBA rows.
        std::vector<uint8_t> bgra(static_cast<size_t>(td.Width) * td.Height * 4);
        for (UINT y = 0; y < td.Height; ++y) {
            const uint8_t* src = static_cast<const uint8_t*>(map.pData) + static_cast<size_t>(y) * map.RowPitch;
            uint8_t* dst = bgra.data() + static_cast<size_t>(y) * td.Width * 4;
            for (UINT x = 0; x < td.Width; ++x) {
                dst[x * 4 + 0] = src[x * 4 + 2];
                dst[x * 4 + 1] = src[x * 4 + 1];
                dst[x * 4 + 2] = src[x * 4 + 0];
                dst[x * 4 + 3] = 255;
            }
        }
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
        frame->SetPixelFormat(&fmt);
        ok = SUCCEEDED(frame->WritePixels(td.Height, td.Width * 4, static_cast<UINT>(bgra.size()), bgra.data())) &&
             SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
    }
    context->Unmap(staging.Get(), 0);
    return ok;
}

// ---------------------------------------------------------------- widgets

constexpr size_t kHistory = 60; // sparkline length: 60 samples ~ 30 s

struct Ui
{
    ImTextureID logo = 0;
    ImVec2 logoSize{};
    int page = 0; // index into kPages
    uint64_t recorded = 0;
    std::map<std::string, std::vector<float>> history; // recent stats for the sparklines
    // Audio meters, as displayed: fast rise, slow fall. [0] mic, [1] game.
    float meterRms[2] = { -100, -100 }, meterPeak[2] = { -100, -100 };
    float peakHold[2] = { -100, -100 }, holdAge[2] = {};
    float talkPeak = -100; // the mic's recent loudest, decaying slowly: drives the hint

    void Record(DriverLink& link)
    {
        if (link.statsVersion == recorded)
            return;
        recorded = link.statsVersion;
        for (const char* key : { "sendFps", "mbps", "encodeMs", "trackingHz" }) {
            std::vector<float>& h = history[key];
            h.push_back(link.StatF(key));
            if (h.size() > kHistory)
                h.erase(h.begin());
        }
    }
};

const char* kPages[] = { "Overview", "Picture", "Display", "Audio", "Controllers", "Face & eyes" };

ImVec4 Mix(const ImVec4& a, const ImVec4& b, float t)
{
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}

// Soft radial glow: stacked translucent circles (no textures, nothing to keep in VRAM).
void Glow(ImDrawList* dl, const ImVec2& c, float radius, const ImVec4& color, float alpha)
{
    constexpr int kSteps = 24;
    for (int i = 0; i < kSteps; ++i)
        dl->AddCircleFilled(c, radius * (1.0f - static_cast<float>(i) / kSteps), U32(color, alpha / kSteps), 48);
}

// Horizontal pill-shaped bar fading from c0 to c1.
void GradientBar(ImDrawList* dl, ImVec2 a, ImVec2 b, const ImVec4& c0, const ImVec4& c1)
{
    const float r = (b.y - a.y) * 0.5f;
    dl->AddCircleFilled(ImVec2(a.x + r, a.y + r), r, U32(c0), 16);
    if (b.x - a.x <= r * 2)
        return;
    dl->AddCircleFilled(ImVec2(b.x - r, a.y + r), r, U32(c1), 16);
    dl->AddRectFilledMultiColor(ImVec2(a.x + r, a.y), ImVec2(b.x - r, b.y), U32(c0), U32(c1), U32(c1), U32(c0));
}

void Text(ImFont* font, float size, const ImVec4& color, const char* text)
{
    ImGui::PushFont(font, size);
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

// Text with the logo's RGB-split fringe: magenta left, cyan right, white on top.
void GlitchAt(ImDrawList* dl, ImVec2 p, float size, const char* text, float alpha = 1.0f)
{
    const float o = std::max(1.0f, size * 0.05f);
    dl->AddText(ImVec2(p.x - o, p.y), U32(col::Accent2, 0.8f * alpha), text);
    dl->AddText(ImVec2(p.x + o, p.y), U32(col::Accent, 0.8f * alpha), text);
    dl->AddText(p, U32(col::Text, alpha), text);
}
void GlitchText(ImFont* font, float size, const char* text)
{
    ImGui::PushFont(font, size);
    GlitchAt(ImGui::GetWindowDrawList(), ImGui::GetCursorScreenPos(), size, text);
    ImGui::Dummy(ImGui::CalcTextSize(text));
    ImGui::PopFont();
}

// Little line icons for the sidebar, drawn from primitives.
void DrawIcon(ImDrawList* dl, int page, ImVec2 c, float s, ImU32 color)
{
    const float t = 2.0f * S();
    switch (page) {
    case 0: // overview: 2x2 tiles
        for (int i = 0; i < 4; ++i) {
            const float x = c.x + (i % 2 ? s * 0.12f : -s * 0.82f), y = c.y + (i / 2 ? s * 0.12f : -s * 0.82f);
            dl->AddRectFilled(ImVec2(x, y), ImVec2(x + s * 0.7f, y + s * 0.7f), color, 2.5f * S());
        }
        break;
    case 1: // picture: frame, mountain, sun
        dl->AddRect(ImVec2(c.x - s, c.y - s * 0.78f), ImVec2(c.x + s, c.y + s * 0.78f), color, 3 * S(), 0, t);
        dl->AddTriangleFilled(ImVec2(c.x - s * 0.7f, c.y + s * 0.5f), ImVec2(c.x - s * 0.15f, c.y - s * 0.2f),
            ImVec2(c.x + s * 0.4f, c.y + s * 0.5f), color);
        dl->AddCircleFilled(ImVec2(c.x + s * 0.45f, c.y - s * 0.3f), s * 0.17f, color);
        break;
    case 2: // display: sun
        dl->AddCircle(c, s * 0.38f, color, 20, t);
        for (int i = 0; i < 8; ++i) {
            const float a = i * 3.14159265f / 4.0f, ca = std::cos(a), sa = std::sin(a);
            dl->AddLine(ImVec2(c.x + ca * s * 0.62f, c.y + sa * s * 0.62f), ImVec2(c.x + ca * s * 0.92f, c.y + sa * s * 0.92f), color, t);
        }
        break;
    case 3: // audio: speaker + waves
        dl->AddRectFilled(ImVec2(c.x - s * 0.95f, c.y - s * 0.3f), ImVec2(c.x - s * 0.5f, c.y + s * 0.3f), color, 1.5f * S());
        dl->AddQuadFilled(ImVec2(c.x - s * 0.5f, c.y - s * 0.3f), ImVec2(c.x - s * 0.05f, c.y - s * 0.75f),
            ImVec2(c.x - s * 0.05f, c.y + s * 0.75f), ImVec2(c.x - s * 0.5f, c.y + s * 0.3f), color);
        dl->PathArcTo(ImVec2(c.x - s * 0.05f, c.y), s * 0.45f, -0.8f, 0.8f, 10);
        dl->PathStroke(color, 0, t);
        dl->PathArcTo(ImVec2(c.x - s * 0.05f, c.y), s * 0.85f, -0.8f, 0.8f, 14);
        dl->PathStroke(color, 0, t);
        break;
    case 4: // gamepad: body, d-pad, two buttons
        dl->AddRect(ImVec2(c.x - s * 1.05f, c.y - s * 0.6f), ImVec2(c.x + s * 1.05f, c.y + s * 0.6f), color, s * 0.55f, 0, t);
        dl->AddRectFilled(ImVec2(c.x - s * 0.62f, c.y - s * 0.07f), ImVec2(c.x - s * 0.18f, c.y + s * 0.07f), color);
        dl->AddRectFilled(ImVec2(c.x - s * 0.47f, c.y - s * 0.22f), ImVec2(c.x - s * 0.33f, c.y + s * 0.22f), color);
        dl->AddCircleFilled(ImVec2(c.x + s * 0.32f, c.y + s * 0.1f), s * 0.11f, color);
        dl->AddCircleFilled(ImVec2(c.x + s * 0.56f, c.y - s * 0.12f), s * 0.11f, color);
        break;
    default: // eye
        dl->AddBezierQuadratic(ImVec2(c.x - s, c.y), ImVec2(c.x, c.y - s * 1.05f), ImVec2(c.x + s, c.y), color, t, 16);
        dl->AddBezierQuadratic(ImVec2(c.x - s, c.y), ImVec2(c.x, c.y + s * 1.05f), ImVec2(c.x + s, c.y), color, t, 16);
        dl->AddCircleFilled(c, s * 0.3f, color);
        break;
    }
}

// Switch: gradient track when on. Returns true when toggled.
bool Switch(const char* id, bool* on)
{
    const float h = 28 * S(), w = 50 * S();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h));
    if (clicked)
        *on = !*on;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool hovered = ImGui::IsItemHovered();
    if (*on) {
        dl->AddCircleFilled(ImVec2(p.x + w - h * 0.5f, p.y + h * 0.5f), h * 0.9f, U32(col::Accent, 0.10f), 32);
        GradientBar(dl, p, ImVec2(p.x + w, p.y + h), col::Accent, Mix(col::Accent, col::Accent2, 0.6f));
    } else {
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), U32(hovered ? col::Line : ImVec4(0.16f, 0.18f, 0.23f, 1)), h * 0.5f);
    }
    const float r = h * 0.5f - 3 * S();
    const float cx = *on ? p.x + w - h * 0.5f : p.x + h * 0.5f;
    dl->AddCircleFilled(ImVec2(cx, p.y + h * 0.5f + 1 * S()), r, U32(ImVec4(0, 0, 0, 0.35f)));
    dl->AddCircleFilled(ImVec2(cx, p.y + h * 0.5f), r, U32(col::Text));
    return clicked;
}

// Row of options like iOS's segmented control, right-aligned at local x `right`.
// `value` holds the selected index. Returns true when the user picked a new one.
bool Segmented(const std::vector<std::string>& options, float* value, float right)
{
    ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.9f);
    const float padX = 16 * S(), h = ImGui::GetTextLineHeight() + 12 * S();
    float total = 0;
    std::vector<float> widths;
    for (const std::string& o : options) {
        widths.push_back(ImGui::CalcTextSize(o.c_str()).x + padX * 2);
        total += widths.back();
    }
    ImGui::SameLine(right - total - 4 * S());
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 6 * S());
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + total + 4 * S(), p.y + h + 4 * S()), U32(ImVec4(0.16f, 0.18f, 0.23f, 1)), (h + 4 * S()) * 0.5f);
    bool changed = false;
    float x = p.x + 2 * S();
    const int selected = static_cast<int>(*value + 0.5f);
    for (size_t i = 0; i < options.size(); ++i) {
        ImGui::SetCursorScreenPos(ImVec2(x, p.y + 2 * S()));
        ImGui::PushID(static_cast<int>(i));
        if (ImGui::InvisibleButton("seg", ImVec2(widths[i], h)) && static_cast<int>(i) != selected) {
            *value = static_cast<float>(i);
            changed = true;
        }
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        const bool on = static_cast<int>(i) == (changed ? static_cast<int>(*value) : selected);
        if (on)
            GradientBar(dl, ImVec2(x, p.y + 2 * S()), ImVec2(x + widths[i], p.y + 2 * S() + h), col::Accent, Mix(col::Accent, col::Accent2, 0.45f));
        else if (hovered)
            dl->AddRectFilled(ImVec2(x, p.y + 2 * S()), ImVec2(x + widths[i], p.y + 2 * S() + h), U32(ImVec4(1, 1, 1, 0.06f)), h * 0.5f);
        dl->AddText(ImVec2(x + padX, p.y + 2 * S() + 6 * S()), on ? U32(col::Bg) : U32(hovered ? col::Text : col::Dim), options[i].c_str());
        x += widths[i];
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h + 4 * S() - 8 * S()));
    ImGui::Dummy(ImVec2(total, 0));
    ImGui::PopFont();
    return changed;
}

// Rounded pill with a glowing dot, e.g. "Streaming".
void Pill(const char* text, const ImVec4& color)
{
    ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.9f);
    const ImVec2 ts = ImGui::CalcTextSize(text);
    const float padX = 14 * S(), padY = 7 * S(), dot = 8 * S();
    const ImVec2 size(ts.x + padX * 2 + dot + 8 * S(), ts.y + padY * 2);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), U32(color, 0.12f), size.y * 0.5f);
    dl->AddRect(p, ImVec2(p.x + size.x, p.y + size.y), U32(color, 0.40f), size.y * 0.5f, 0, 1.2f * S());
    const ImVec2 d(p.x + padX + dot * 0.5f, p.y + size.y * 0.5f);
    dl->AddCircleFilled(d, dot * 1.1f, U32(color, 0.25f));
    dl->AddCircleFilled(d, dot * 0.5f, U32(color));
    dl->AddText(ImVec2(p.x + padX + dot + 8 * S(), p.y + padY), U32(color), text);
    ImGui::Dummy(size);
    ImGui::PopFont();
}

// Small outlined tag, e.g. "RESTART STEAMVR".
void Tag(const char* text, const ImVec4& color)
{
    ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.68f);
    const ImVec2 ts = ImGui::CalcTextSize(text);
    const ImVec2 pad(8 * S(), 3 * S());
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + ts.x + pad.x * 2, p.y + ts.y + pad.y * 2), U32(color, 0.12f), 6 * S());
    dl->AddText(ImVec2(p.x + pad.x, p.y + pad.y), U32(color), text);
    ImGui::Dummy(ImVec2(ts.x + pad.x * 2, ts.y + pad.y * 2));
    ImGui::PopFont();
}

// Transparent outlined button that lights up cyan on hover.
bool GhostButton(const char* label)
{
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(col::Accent.x, col::Accent.y, col::Accent.z, 0.10f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(col::Accent.x, col::Accent.y, col::Accent.z, 0.20f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1, 1, 1, 0.12f));
    ImGui::PushStyleColor(ImGuiCol_Text, col::Text);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(18 * S(), 10 * S()));
    const bool clicked = ImGui::Button(label);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(5);
    return clicked;
}

// Begins a rounded, faintly outlined card; content goes inside, then EndCard().
void BeginCard(const char* id, float width, float height = 0)
{
    ImGui::PushStyleColor(ImGuiCol_ChildBg, col::Card);
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1, 1, 1, 0.07f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22 * S(), 18 * S()));
    ImGui::BeginChild(id, ImVec2(width, height),
        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding | (height <= 0 ? ImGuiChildFlags_AutoResizeY : 0),
        ImGuiWindowFlags_NoScrollbar);
}
void EndCard()
{
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

// Area chart of recent values; newest at the right.
void Sparkline(ImDrawList* dl, const std::vector<float>& v, ImVec2 a, ImVec2 b, const ImVec4& color)
{
    if (v.size() < 2)
        return;
    float lo = *std::min_element(v.begin(), v.end()), hi = *std::max_element(v.begin(), v.end());
    const float span = std::max({ hi - lo, hi * 0.2f, 0.5f });
    lo = std::max(0.0f, (hi + lo) * 0.5f - span * 0.65f);
    hi = lo + span * 1.3f;
    const size_t n = v.size();
    std::vector<ImVec2> pts;
    pts.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        const float x = b.x - (b.x - a.x) * static_cast<float>(n - 1 - i) / (kHistory - 1);
        const float y = b.y - (b.y - a.y) * std::clamp((v[i] - lo) / (hi - lo), 0.0f, 1.0f);
        pts.emplace_back(x, y);
    }
    const ImDrawListFlags flags = dl->Flags;
    dl->Flags &= ~ImDrawListFlags_AntiAliasedFill; // no seams between the fill quads
    for (size_t i = 0; i + 1 < n; ++i) {
        dl->AddRectFilledMultiColor(ImVec2(pts[i].x, std::min(pts[i].y, pts[i + 1].y)), ImVec2(pts[i + 1].x, b.y),
            U32(color, 0.16f), U32(color, 0.16f), U32(color, 0.0f), U32(color, 0.0f));
    }
    dl->Flags = flags;
    dl->AddPolyline(pts.data(), static_cast<int>(n), U32(color, 0.95f), ImDrawFlags_None, 2.0f * S());
    dl->AddCircleFilled(pts.back(), 7 * S(), U32(color, 0.25f));
    dl->AddCircleFilled(pts.back(), 3.5f * S(), U32(color));
}

constexpr float kStatH = 118;

// One live number: label, big value, unit, accent bar and a sparkline.
void StatCard(const char* id, const char* label, const char* value, const char* unit, const ImVec4& accent, float width,
    const std::vector<float>* history)
{
    const float h = kStatH * S();
    BeginCard(id, width, h);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    Glow(dl, ImVec2(wp.x + 70 * S(), wp.y + 66 * S()), 66 * S(), accent, 0.10f);
    dl->AddRectFilled(ImVec2(wp.x, wp.y + 20 * S()), ImVec2(wp.x + 4 * S(), wp.y + h - 20 * S()), U32(accent), 2 * S());
    Text(g_fonts.semibold, g_fonts.base * 0.72f, col::Dim, label);
    const float labelBottom = ImGui::GetItemRectMax().y;
    ImGui::Dummy(ImVec2(0, 2 * S()));
    ImGui::PushFont(g_fonts.semibold, g_fonts.base * 2.4f);
    ImGui::PushStyleColor(ImGuiCol_Text, col::Text);
    ImGui::TextUnformatted(value);
    ImGui::PopStyleColor();
    ImGui::PopFont();
    float textRight = ImGui::GetItemRectMax().x;
    if (unit && *unit) {
        ImGui::SameLine(0, 6 * S());
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + g_fonts.base * 1.15f);
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim, unit);
        textRight = ImGui::GetItemRectMax().x;
    }
    // The graph fills whatever is right of the number and below the label, so it never
    // runs into the text (the text is ~1.4x bigger in VR than on the desktop).
    const float graphLeft = std::max(textRight + 24 * S(), wp.x + width * 0.45f);
    const float graphRight = wp.x + width - 20 * S();
    if (history && graphRight - graphLeft > 40 * S())
        Sparkline(dl, *history, ImVec2(graphLeft, labelBottom + 12 * S()), ImVec2(graphRight, wp.y + h - 22 * S()), accent);
    EndCard();
}

// Two on/off indicators in one card, e.g. Game audio / Mic.
// Two status lights in one card, e.g. Game / Mic: a row each with a dot, the name and a
// plain-word state on the right, spaced to fill the card like the number cards beside it.
void DualCard(const char* id, const char* label, const char* a, bool aOn, const char* b, bool bOn, const char* onWord,
    const char* offWord, float width)
{
    const float h = kStatH * S();
    BeginCard(id, width, h);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    const ImVec4 accent = aOn || bOn ? col::Accent2 : col::Line;
    Glow(dl, ImVec2(wp.x + 70 * S(), wp.y + 66 * S()), 66 * S(), accent, 0.10f);
    dl->AddRectFilled(ImVec2(wp.x, wp.y + 20 * S()), ImVec2(wp.x + 4 * S(), wp.y + h - 20 * S()), U32(accent), 2 * S());
    Text(g_fonts.semibold, g_fonts.base * 0.72f, col::Dim, label);

    const float left = ImGui::GetCursorScreenPos().x;
    const float right = wp.x + width - 22 * S();
    const float top = ImGui::GetItemRectMax().y + 6 * S();
    const float bottom = wp.y + h - 14 * S();
    const float rowH = (bottom - top) / 2;
    for (int i = 0; i < 2; ++i) {
        const bool on = i == 0 ? aOn : bOn;
        const float cy = top + rowH * (i + 0.5f);
        const ImVec4 c = on ? col::Good : col::Dim;
        const float dot = 5 * S();
        if (on)
            dl->AddCircleFilled(ImVec2(left + dot, cy), dot * 2.2f, U32(c, 0.18f), 20);
        dl->AddCircleFilled(ImVec2(left + dot, cy), dot, U32(c), 16);
        ImGui::PushFont(g_fonts.semibold, g_fonts.base);
        const float th = ImGui::GetTextLineHeight();
        dl->AddText(ImVec2(left + dot * 2 + 12 * S(), cy - th * 0.5f), U32(on ? col::Text : col::Dim), i == 0 ? a : b);
        ImGui::PopFont();
        ImGui::PushFont(g_fonts.regular, g_fonts.base * 0.9f);
        const char* word = on ? onWord : offWord;
        const ImVec2 ws = ImGui::CalcTextSize(word);
        dl->AddText(ImVec2(right - ws.x, cy - ws.y * 0.5f), U32(c), word);
        ImGui::PopFont();
        if (i == 0) // hairline between the rows
            dl->AddLine(ImVec2(left, top + rowH), ImVec2(right, top + rowH), U32(ImVec4(1, 1, 1, 0.06f)), 1.0f);
    }
    EndCard();
}

// Small circular-arrow button. Returns true when clicked.
bool ResetButton(const char* id)
{
    const float size = 26 * S();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(size, size));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 c(p.x + size * 0.5f, p.y + size * 0.5f);
    if (hovered)
        dl->AddCircleFilled(c, size * 0.5f, U32(col::Accent, 0.14f), 24);
    const ImU32 color = hovered ? U32(col::Accent) : U32(col::Dim);
    const float r = size * 0.27f, a0 = -0.6f, a1 = 4.4f;
    dl->PathArcTo(c, r, a0, a1, 18);
    dl->PathStroke(color, 0, 1.8f * S());
    // Arrowhead at the arc's start, pointing along the direction of travel.
    const ImVec2 tip(c.x + std::cos(a0) * r, c.y + std::sin(a0) * r);
    const ImVec2 dir(std::sin(a0), -std::cos(a0)); // tangent, against the arc's sweep
    const ImVec2 nrm(std::cos(a0), std::sin(a0));
    const float h = 4.5f * S();
    dl->AddTriangleFilled(ImVec2(tip.x + dir.x * h, tip.y + dir.y * h), ImVec2(tip.x + nrm.x * h, tip.y + nrm.y * h),
        ImVec2(tip.x - nrm.x * h, tip.y - nrm.y * h), color);
    if (hovered)
        ImGui::SetTooltip("Reset to default");
    return clicked;
}

// One horizontal level meter from -60 to 0 dBFS: zones, a gradient fill to the RMS level,
// a bright line at the peak and a magenta tick that holds the recent highest peak.
void LevelMeter(const char* label, float rmsDb, float peakDb, float holdDb, float width)
{
    constexpr float kFloor = -60.0f;
    auto x01 = [](float db) { return std::clamp((db - kFloor) / -kFloor, 0.0f, 1.0f); };
    Text(g_fonts.semibold, g_fonts.base * 0.9f, col::Text, label);
    char v[32];
    if (peakDb <= kFloor)
        snprintf(v, sizeof(v), "silent");
    else
        snprintf(v, sizeof(v), "%.0f dB", peakDb);
    ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.9f);
    const float vw = ImGui::CalcTextSize(v).x;
    ImGui::PopFont();
    ImGui::SameLine(ImGui::GetCursorPosX() + width - vw);
    Text(g_fonts.semibold, g_fonts.base * 0.9f, peakDb > -1.0f ? col::Bad : peakDb <= kFloor ? col::Dim : col::Accent, v);

    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = 14 * S();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // Track, tinted where it gets loud.
    dl->AddRectFilled(p, ImVec2(p.x + width, p.y + h), U32(ImVec4(0.14f, 0.16f, 0.20f, 1)), h * 0.5f);
    const float yellow = p.x + width * x01(-18.0f), red = p.x + width * x01(-6.0f);
    dl->AddRectFilled(ImVec2(yellow, p.y), ImVec2(red, p.y + h), U32(col::Warn, 0.08f));
    dl->AddRectFilled(ImVec2(red, p.y), ImVec2(p.x + width - h * 0.5f, p.y + h), U32(col::Bad, 0.10f));
    // Fill: cyan -> green -> amber -> red as it gets louder.
    const float fill = width * x01(rmsDb);
    if (fill > 1.0f) {
        const ImVec4 stops[4] = { col::Accent, col::Good, col::Warn, col::Bad };
        const float at[4] = { 0.0f, x01(-30.0f), x01(-12.0f), 1.0f };
        float x = p.x;
        for (int i = 0; i < 3 && x < p.x + fill; ++i) {
            const float segEnd = std::min(p.x + width * at[i + 1], p.x + fill);
            const float t0 = (x - p.x) / width, t1 = (segEnd - p.x) / width;
            auto mixAt = [&](float t) { return Mix(stops[i], stops[i + 1], (t - at[i]) / std::max(at[i + 1] - at[i], 1e-3f)); };
            if (i == 0)
                dl->AddCircleFilled(ImVec2(p.x + h * 0.5f, p.y + h * 0.5f), h * 0.5f, U32(stops[0]), 16);
            const float left = i == 0 ? p.x + std::min(h * 0.5f, fill) : x;
            if (segEnd > left)
                dl->AddRectFilledMultiColor(ImVec2(left, p.y), ImVec2(segEnd, p.y + h), U32(mixAt(t0)), U32(mixAt(t1)),
                    U32(mixAt(t1)), U32(mixAt(t0)));
            x = segEnd;
        }
    }
    // dB ticks every 12 dB.
    for (float db = -48.0f; db < 0.0f; db += 12.0f) {
        const float tx = p.x + width * x01(db);
        dl->AddLine(ImVec2(tx, p.y + h + 3 * S()), ImVec2(tx, p.y + h + 7 * S()), U32(col::Dim, 0.6f), 1.0f);
    }
    if (peakDb > kFloor) {
        const float px = p.x + width * x01(peakDb);
        dl->AddRectFilled(ImVec2(px - 1.5f * S(), p.y - 2 * S()), ImVec2(px + 1.5f * S(), p.y + h + 2 * S()), U32(col::Text, 0.9f));
    }
    if (holdDb > kFloor) {
        const float hx = p.x + width * x01(holdDb);
        dl->AddRectFilled(ImVec2(hx - 1.5f * S(), p.y - 4 * S()), ImVec2(hx + 1.5f * S(), p.y + h + 4 * S()), U32(col::Accent2));
    }
    ImGui::Dummy(ImVec2(width, h + 12 * S()));
}

// The Audio page's live meters: what others hear from you, and what the game sends.
void LevelsCard(DriverLink& link, Ui& ui, float width)
{
    const float dt = std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.25f);
    const char* keys[2][2] = { { "micRms", "micPeak" }, { "gameRms", "gamePeak" } };
    for (int i = 0; i < 2; ++i) {
        const float rms = link.Level(keys[i][0]), peak = link.Level(keys[i][1]);
        // Fast rise, falls ~24 dB a second, like a hardware meter.
        ui.meterRms[i] = std::max(rms, ui.meterRms[i] - 24.0f * dt);
        ui.meterPeak[i] = std::max(peak, ui.meterPeak[i] - 30.0f * dt);
        ui.holdAge[i] += dt;
        if (peak >= ui.peakHold[i] || ui.holdAge[i] > 1.5f) {
            ui.peakHold[i] = peak;
            ui.holdAge[i] = 0.0f;
        }
    }
    ui.talkPeak = std::max(link.Level("micPeak"), ui.talkPeak - 2.0f * dt); // remembers your last few sentences

    BeginCard("levels", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    Text(g_fonts.semibold, g_fonts.base * 0.72f, col::Dim, "LIVE LEVELS");
    ImGui::Dummy(ImVec2(0, 6 * S()));
    LevelMeter("Your mic (what others hear)", ui.meterRms[0], ui.meterPeak[0], ui.peakHold[0], inner);
    // A plain-words verdict on the mic, from your recent loudest moments.
    const char* hint;
    ImVec4 hc;
    if (ui.talkPeak <= -60.0f) {
        hint = "No sound from your mic yet. Say something!";
        hc = col::Dim;
    } else if (ui.talkPeak > -1.0f) {
        hint = "Clipping: you're distorting. Lower the gain below.";
        hc = col::Bad;
    } else if (ui.talkPeak < -24.0f) {
        hint = "Quiet: if people struggle to hear you, raise the gain below.";
        hc = col::Warn;
    } else {
        hint = "Good level while talking.";
        hc = col::Good;
    }
    Text(g_fonts.regular, g_fonts.base * 0.85f, hc, hint);
    ImGui::Dummy(ImVec2(0, 10 * S()));
    LevelMeter("Game sound (to the headset)", ui.meterRms[1], ui.meterPeak[1], ui.peakHold[1], inner);
    EndCard();
}

// ---------------------------------------------------------------- pages

void HeroCard(DriverLink& link, float width)
{
    const float h = 150 * S();
    const bool connected = link.StatB("connected"), streaming = link.StatB("streaming");
    BeginCard("hero", width, h);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    // Glows stay clear of the rounded corners (child clipping is rectangular).
    Glow(dl, ImVec2(wp.x + width - 150 * S(), wp.y + h * 0.5f), h * 0.78f, streaming ? col::Accent : col::Line, 0.32f);
    Glow(dl, ImVec2(wp.x + width - 260 * S(), wp.y + h * 0.5f), h * 0.6f, col::Accent2, streaming ? 0.26f : 0.10f);

    ImGui::Dummy(ImVec2(0, 4 * S()));
    Text(g_fonts.semibold, g_fonts.base * 0.72f, col::Dim, connected ? "YOUR HEADSET" : "NO HEADSET YET");
    ImGui::Dummy(ImVec2(0, 2 * S()));
    GlitchText(g_fonts.semibold, g_fonts.base * 2.0f, connected ? link.Stat("headset").c_str() : "Waiting for your Quest");
    ImGui::Dummy(ImVec2(0, 4 * S()));
    const std::string sub = connected
        ? link.Stat("headsetIp") + "   \xc2\xb7   HEVC over Wi-Fi   \xc2\xb7   " + (streaming ? "streaming" : "starting the stream")
        : "Open FragmentsVR on the Quest. It finds this PC by itself.";
    Text(g_fonts.regular, g_fonts.base, col::Dim, sub.c_str());
    if (connected && !link.Stat("headsetBattery").empty() && link.StatF("headsetBattery") >= 0) {
        // Small battery gauge: outline, fill by level, nub on the right.
        const float pct = std::clamp(link.StatF("headsetBattery"), 0.0f, 100.0f);
        const bool charging = link.StatB("headsetCharging");
        const ImVec4 c = charging ? col::Accent : pct > 30 ? col::Good : pct > 15 ? col::Warn : col::Bad;
        ImGui::SameLine(0, 28 * S()); // same line as the IP: the card has no room for another row in VR
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float bw = 30 * S(), bh = 14 * S(), cy = p.y + ImGui::GetTextLineHeight() * 0.5f;
        dl->AddRect(ImVec2(p.x, cy - bh * 0.5f), ImVec2(p.x + bw, cy + bh * 0.5f), U32(col::Dim), 3 * S(), 0, 1.5f * S());
        dl->AddRectFilled(ImVec2(p.x + bw + 1 * S(), cy - 3 * S()), ImVec2(p.x + bw + 4 * S(), cy + 3 * S()), U32(col::Dim), 1 * S());
        dl->AddRectFilled(ImVec2(p.x + 3 * S(), cy - bh * 0.5f + 3 * S()),
            ImVec2(p.x + 3 * S() + (bw - 6 * S()) * pct / 100.0f, cy + bh * 0.5f - 3 * S()), U32(c), 1.5f * S());
        ImGui::Dummy(ImVec2(bw + 10 * S(), 0));
        ImGui::SameLine(0, 0);
        char b[48];
        snprintf(b, sizeof(b), charging ? "%.0f%%  charging" : "%.0f%%", pct);
        Text(g_fonts.semibold, g_fonts.base * 0.9f, c, b);
    }

    // Big status word on the right.
    const char* word = streaming ? "LIVE" : connected ? "SYNC" : "IDLE";
    const float size = g_fonts.base * 3.4f;
    ImGui::PushFont(g_fonts.semibold, size);
    const ImVec2 ws = ImGui::CalcTextSize(word);
    GlitchAt(dl, ImVec2(wp.x + width - ws.x - 40 * S(), wp.y + (h - ws.y) * 0.5f), size, word, streaming ? 1.0f : 0.35f);
    ImGui::PopFont();
    EndCard();
}

void DrawOverview(DriverLink& link, Ui& ui, float width)
{
    const float gap = 16 * S();
    const float cardW = (width - gap * 2) / 3;
    char v[64];
    HeroCard(link, width);
    ImGui::Dummy(ImVec2(0, 4 * S()));

    const bool streaming = link.StatB("streaming");
    const float fps = link.StatF("sendFps");
    snprintf(v, sizeof(v), "%.0f", streaming ? fps : 0.0f);
    StatCard("fps", "FRAME RATE", v, "fps", !streaming ? col::Line : fps >= 85 ? col::Good : fps >= 60 ? col::Warn : col::Bad, cardW,
        &ui.history["sendFps"]);
    ImGui::SameLine(0, gap);
    snprintf(v, sizeof(v), "%.0f", streaming ? link.StatF("mbps") : 0.0f);
    StatCard("mbps", "BITRATE", v, "Mbps", streaming ? col::Accent : col::Line, cardW, &ui.history["mbps"]);
    ImGui::SameLine(0, gap);
    const float enc = link.StatF("encodeMs");
    snprintf(v, sizeof(v), "%.1f", enc);
    StatCard("enc", "ENCODE TIME", v, "ms", enc <= 0 ? col::Line : enc < 9 ? col::Good : enc < 11 ? col::Warn : col::Bad, cardW,
        &ui.history["encodeMs"]);

    ImGui::Dummy(ImVec2(0, 4 * S()));
    snprintf(v, sizeof(v), "%.0f", link.StatF("trackingHz"));
    StatCard("trk", "HEAD TRACKING", v, "Hz", link.StatF("trackingHz") > 60 ? col::Accent : col::Line, cardW, &ui.history["trackingHz"]);
    ImGui::SameLine(0, gap);
    DualCard("aud", "AUDIO", "Game sound", link.StatB("gameAudio"), "Mic", link.StatB("mic"), "live", "quiet", cardW);
    ImGui::SameLine(0, gap);
    DualCard("face", "FACE & EYES", "Eyes", link.StatB("eyes"), "Face", link.StatB("face"), "tracking", "off", cardW);

    ImGui::Dummy(ImVec2(0, 8 * S()));
    if (GhostButton("Open VR View on the desktop")) {
        // Same exe in VR View mode (SteamVR's own VR View stays black with our headset).
        wchar_t exe[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --vrview";
        STARTUPINFOW si{ sizeof(si) };
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }
    ImGui::SameLine(0, 14 * S());
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 10 * S());
    Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim, "A desktop window showing what you see, for recording or for people watching.");

    if (link.StatF("sendErrors") > 0) {
        ImGui::Dummy(ImVec2(0, 6 * S()));
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Warn, "Network send errors - the Wi-Fi may be struggling.");
    }
}

void DrawSettingCard(DriverLink& link, SettingRow& r, float width)
{
    ImGui::PushID(r.key.c_str());
    BeginCard("card", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    const float right = ImGui::GetCursorPosX() + inner; // local x of the card's right content edge

    // Title row: label, restart tag, and the switch / value chip on the right.
    Text(g_fonts.semibold, g_fonts.base * 1.05f, col::Text, r.label.c_str());
    if (!r.live) {
        ImGui::SameLine(0, 12 * S());
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 1 * S());
        Tag("RESTART STEAMVR", col::Accent2);
    }
    bool changed = false;
    // Differences too small to see (a laser drag landing at 1.003) don't count as changed.
    if (std::fabs(r.value - r.defaultValue) > std::max(1e-4f, (r.max - r.min) * 0.004f)) {
        ImGui::SameLine(0, 8 * S());
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 3 * S());
        if (ResetButton("##reset")) {
            r.value = r.defaultValue;
            link.Set(r);
        }
    }
    if (r.kind == "choice") {
        std::vector<std::string> options;
        std::stringstream ss(r.unit);
        for (std::string o; std::getline(ss, o, '/');)
            options.push_back(o);
        if (Segmented(options, &r.value, right))
            changed = true;
    } else if (r.kind == "bool") {
        ImGui::SameLine(right - 50 * S());
        bool on = r.value > 0.5f;
        if (Switch("##switch", &on)) {
            r.value = on ? 1.0f : 0.0f;
            changed = true;
        }
    } else {
        char v[64];
        if (r.kind == "int")
            snprintf(v, sizeof(v), "%d", static_cast<int>(r.value));
        else
            snprintf(v, sizeof(v), r.max - r.min <= 2.0f ? "%.2f" : "%.1f", r.value);
        std::string shown = v;
        if (!r.unit.empty())
            shown += (r.unit == "x" ? "" : " ") + r.unit;
        ImGui::PushFont(g_fonts.semibold, g_fonts.base * 1.0f);
        const ImVec2 ts = ImGui::CalcTextSize(shown.c_str());
        const ImVec2 pad(12 * S(), 5 * S());
        ImGui::SameLine(right - ts.x - pad.x * 2);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() - pad.y + 1 * S());
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p, ImVec2(p.x + ts.x + pad.x * 2, p.y + ts.y + pad.y * 2), U32(col::Accent, 0.10f), 8 * S());
        dl->AddText(ImVec2(p.x + pad.x, p.y + pad.y), U32(col::Accent), shown.c_str());
        ImGui::Dummy(ImVec2(ts.x + pad.x * 2, ts.y + pad.y * 2 - 8 * S()));
        ImGui::PopFont();
    }
    if (!r.description.empty()) {
        ImGui::PushTextWrapPos(right - 80 * S());
        Text(g_fonts.regular, g_fonts.base * 0.88f, col::Dim, r.description.c_str());
        ImGui::PopTextWrapPos();
    }

    if (r.kind != "bool" && r.kind != "choice") {
        ImGui::Dummy(ImVec2(0, 2 * S()));
        ImGui::SetNextItemWidth(-1);
        // The real slider is invisible; we draw a thin track, a gradient fill and a round knob over it.
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_SliderGrab, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, ImVec4(0, 0, 0, 0));
        if (r.kind == "int") {
            int iv = static_cast<int>(r.value);
            if (ImGui::SliderInt("##v", &iv, static_cast<int>(r.min), static_cast<int>(r.max), "")) {
                r.value = static_cast<float>(iv);
                changed = true;
            }
        } else if (ImGui::SliderFloat("##v", &r.value, r.min, r.max, "")) {
            changed = true;
        }
        ImGui::PopStyleColor(5);
        {
            const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            const float knob = 11 * S(), cy = (a.y + b.y) * 0.5f, x0 = a.x + knob, x1 = b.x - knob;
            const float t = r.max > r.min ? std::clamp((r.value - r.min) / (r.max - r.min), 0.0f, 1.0f) : 0.0f;
            const float kx = x0 + (x1 - x0) * t, th = 3 * S();
            const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
            const ImVec4 end = Mix(col::Accent, col::Accent2, t);
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(ImVec2(x0 - th, cy - th), ImVec2(x1 + th, cy + th), U32(ImVec4(0.16f, 0.18f, 0.23f, 1)), th);
            GradientBar(dl, ImVec2(x0 - th, cy - th), ImVec2(kx + th, cy + th), col::Accent, end);
            if (r.defaultValue > r.min && r.defaultValue < r.max) { // small tick at the default
                const float dx = x0 + (x1 - x0) * (r.defaultValue - r.min) / (r.max - r.min);
                dl->AddRectFilled(ImVec2(dx - 1 * S(), cy + th + 5 * S()), ImVec2(dx + 1 * S(), cy + th + 10 * S()), U32(col::Dim, 0.6f));
            }
            dl->AddCircleFilled(ImVec2(kx, cy), knob + (hot ? 10 : 6) * S(), U32(end, hot ? 0.22f : 0.12f), 32);
            dl->AddCircleFilled(ImVec2(kx, cy + 1 * S()), knob, U32(ImVec4(0, 0, 0, 0.4f)), 32);
            dl->AddCircleFilled(ImVec2(kx, cy), knob, U32(col::Text), 32);
            dl->AddCircleFilled(ImVec2(kx, cy), knob - 4.5f * S(), U32(end), 32);
        }
        if (ImGui::IsItemActive())
            link.editing = r.key;
        if (ImGui::IsItemDeactivated())
            link.editing.clear();
    }
    // Gains and offsets follow the slider live; whole-number and restart-only settings
    // apply on release so a stray laser click can't jump the stream around.
    const bool followDrag = r.live && r.kind == "float";
    const bool instant = r.kind == "bool" || r.kind == "choice";
    const bool released = !instant && ImGui::IsItemDeactivatedAfterEdit();
    // Float sliders snap to the default when let go close to it, so "back to normal" is
    // easy to hit with a laser.
    if (released && r.kind == "float" && std::fabs(r.value - r.defaultValue) < (r.max - r.min) * 0.02f)
        r.value = r.defaultValue;
    if ((changed && (followDrag || instant)) || released)
        link.Set(r);
    EndCard();
    ImGui::PopID();
}

void DrawSettingsPage(DriverLink& link, Ui& ui, const char* group, float width)
{
    if (std::strcmp(group, "Audio") == 0) {
        LevelsCard(link, ui, width);
        ImGui::Dummy(ImVec2(0, 4 * S()));
    }
    for (SettingRow& r : link.settings) {
        if (r.group == group) {
            DrawSettingCard(link, r, width);
            ImGui::Dummy(ImVec2(0, 4 * S()));
        }
    }
    ImGui::Dummy(ImVec2(0, 4 * S()));
    if (GhostButton("Reset this page to defaults")) {
        for (SettingRow& r : link.settings) {
            if (r.group == group && r.value != r.defaultValue) {
                r.value = r.defaultValue;
                link.Set(r);
            }
        }
    }
    ImGui::Dummy(ImVec2(0, 10 * S()));
}

void DrawPanel(DriverLink& link, Ui& ui)
{
    ui.Record(link);
    link.SetLevelsWanted(std::strcmp(kPages[ui.page], "Audio") == 0); // meters poll fast; only when looked at
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("FragmentsVR", nullptr,
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    const float k = S();
    const ImVec2 D = io.DisplaySize;
    ImDrawList* bg = ImGui::GetWindowDrawList();
    const bool streaming = link.connected && link.StatB("streaming");

    // ---- backdrop: faint vertical gradient + two big color glows
    bg->AddRectFilledMultiColor(ImVec2(0, 0), D, U32(ImVec4(0.06f, 0.07f, 0.10f, 1)), U32(ImVec4(0.06f, 0.07f, 0.10f, 1)),
        U32(col::Bg), U32(col::Bg));
    Glow(bg, ImVec2(D.x * 0.92f, -80 * k), 620 * k, col::Accent, streaming ? 0.16f : 0.08f);
    Glow(bg, ImVec2(D.x * 0.30f, D.y + 160 * k), 560 * k, col::Accent2, 0.10f);

    // ---- sidebar
    const float sideW = 260 * k;
    bg->AddRectFilled(ImVec2(0, 0), ImVec2(sideW, D.y), U32(col::Sidebar, 0.82f));
    bg->AddRectFilledMultiColor(ImVec2(sideW - 1, 0), ImVec2(sideW, D.y), U32(col::Accent, 0.25f), U32(col::Accent, 0.25f),
        U32(col::Accent2, 0.25f), U32(col::Accent2, 0.25f));
    ImGui::SetCursorPos(ImVec2(24 * k, 28 * k));
    if (ui.logo) {
        const ImVec2 lp = ImGui::GetCursorScreenPos();
        Glow(bg, ImVec2(lp.x + 27 * k, lp.y + 27 * k), 60 * k, col::Accent2, 0.25f);
        ImGui::Image(ImTextureRef(ui.logo), ImVec2(54 * k, 54 * k));
        bg->AddRect(lp, ImVec2(lp.x + 54 * k, lp.y + 54 * k), U32(ImVec4(1, 1, 1, 0.12f)), 0, 0, 1.0f);
        ImGui::SameLine(0, 14 * k);
    }
    ImGui::BeginGroup();
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 5 * k);
    GlitchText(g_fonts.semibold, g_fonts.base * 1.35f, "FragmentsVR");
    Text(g_fonts.regular, g_fonts.base * 0.78f, col::Dim, "PC VR streaming");
    ImGui::EndGroup();

    ImGui::SetCursorPos(ImVec2(28 * k, 118 * k));
    Text(g_fonts.semibold, g_fonts.base * 0.66f, col::Dim, "MENU");
    ImGui::SetCursorPos(ImVec2(14 * k, 146 * k));
    for (int i = 0; i < IM_ARRAYSIZE(kPages); ++i) {
        const bool selected = ui.page == i;
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const ImVec2 size(sideW - 28 * k, 50 * k);
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("nav", size))
            ui.page = i;
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        if (selected) {
            bg->AddRectFilledMultiColor(p, ImVec2(p.x + size.x, p.y + size.y), U32(col::Accent, 0.16f), U32(col::Accent, 0.0f),
                U32(col::Accent, 0.0f), U32(col::Accent, 0.16f));
            bg->AddRectFilled(ImVec2(p.x, p.y + 10 * k), ImVec2(p.x + 4 * k, p.y + size.y - 10 * k), U32(col::Accent), 2 * k);
        } else if (hovered) {
            bg->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), U32(ImVec4(1, 1, 1, 0.04f)), 10 * k);
        }
        const ImU32 c = selected ? U32(col::Accent) : U32(hovered ? col::Text : col::Dim);
        DrawIcon(bg, i, ImVec2(p.x + 34 * k, p.y + size.y * 0.5f), 10 * k, c);
        ImGui::PushFont(selected ? g_fonts.semibold : g_fonts.regular, g_fonts.base);
        const float th = ImGui::GetTextLineHeight();
        bg->AddText(ImVec2(p.x + 62 * k, p.y + (size.y - th) * 0.5f), selected ? U32(col::Text) : c, kPages[i]);
        ImGui::PopFont();
        ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + size.y + 4 * k));
    }
    ImGui::SetCursorPos(ImVec2(28 * k, D.y - 46 * k));
    Text(g_fonts.regular, g_fonts.base * 0.72f, ImVec4(col::Dim.x, col::Dim.y, col::Dim.z, 0.6f), "v0.1  \xc2\xb7  fr4gm3nts");

    // ---- header
    const float contentX = sideW + 40 * k;
    const float contentW = D.x - contentX - 40 * k;
    ImGui::SetCursorPos(ImVec2(contentX, 30 * k));
    GlitchText(g_fonts.semibold, g_fonts.base * 2.0f, kPages[ui.page]);
    {
        const char* state;
        ImVec4 c;
        if (!link.connected) {
            state = "Driver not running";
            c = col::Bad;
        } else if (streaming) {
            state = "Streaming";
            c = col::Good;
        } else if (link.StatB("connected")) {
            state = "Connecting";
            c = col::Warn;
        } else {
            state = "Waiting for headset";
            c = col::Warn;
        }
        ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.9f);
        const float pillW = ImGui::CalcTextSize(state).x + 50 * k;
        ImGui::PopFont();
        ImGui::SetCursorPos(ImVec2(contentX + contentW - pillW, 38 * k));
        Pill(state, c);
    }

    // ---- page content
    const float top = 104 * k;
    ImGui::SetCursorPos(ImVec2(contentX, top));
    ImGui::BeginChild("page", ImVec2(contentW + 14 * k, D.y - top), ImGuiChildFlags_None);
    if (!link.connected) {
        Text(g_fonts.regular, g_fonts.base, col::Dim,
            "Can't reach the FragmentsVR driver. Start SteamVR with FragmentsVR as the headset.");
    } else if (ui.page == 0) {
        DrawOverview(link, ui, contentW);
    } else {
        DrawSettingsPage(link, ui, kPages[ui.page], contentW);
    }
    if (!link.lastError.empty()) {
        ImGui::Dummy(ImVec2(0, 6 * k));
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Bad, link.lastError.c_str());
    }
    ImGui::Dummy(ImVec2(0, 24 * k)); // breathing room so the last item's outline never touches the edge
    ImGui::EndChild();
    ImGui::End();
}

// ---------------------------------------------------------------- shared setup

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

struct Offscreen
{
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> rtv;
    bool Create(ID3D11Device* device)
    {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = kPanelWidth;
        td.Height = kPanelHeight;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        return SUCCEEDED(device->CreateTexture2D(&td, nullptr, &texture)) &&
               SUCCEEDED(device->CreateRenderTargetView(texture.Get(), nullptr, &rtv));
    }
};

void LoadLogo(ID3D11Device* device, Ui& ui)
{
    static ComPtr<ID3D11ShaderResourceView> keep; // lives as long as the app
    keep = LoadTexture(device, ExeDir() / L"fvr_settings_logo.png", &ui.logoSize);
    ui.logo = keep ? reinterpret_cast<ImTextureID>(keep.Get()) : 0;
}

void RenderTo(ID3D11DeviceContext* context, ID3D11RenderTargetView* rtv, DriverLink& link, Ui& ui)
{
    ImGui_ImplDX11_NewFrame();
    ImGui::NewFrame();
    DrawPanel(link, ui);
    ImGui::Render();
    const float clear[4] = { col::Bg.x, col::Bg.y, col::Bg.z, 1.0f };
    context->OMSetRenderTargets(1, &rtv, nullptr);
    context->ClearRenderTargetView(rtv, clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    // Submit now. Without this the commands can sit in our queue while we idle, and
    // SteamVR (another process) sees each update up to a second late.
    context->Flush();
}

// ---------------------------------------------------------------- SteamVR dashboard tab

int RunOverlay()
{
    if (!InitVr(vr::VRApplication_Overlay, 60)) {
        Log("couldn't connect to SteamVR");
        return 1;
    }
    Log("connected to SteamVR");

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (!CreateDevice(&device, &context))
        return 1;

    vr::VROverlayHandle_t overlay = vr::k_ulOverlayHandleInvalid, thumbnail = vr::k_ulOverlayHandleInvalid;
    const vr::EVROverlayError created = vr::VROverlay()->CreateDashboardOverlay(kOverlayKey, "FragmentsVR", &overlay, &thumbnail);
    Log("dashboard overlay: %s", vr::VROverlay()->GetOverlayErrorNameFromEnum(created));
    if (created != vr::VROverlayError_None)
        return 1;
    vr::VROverlay()->SetOverlayWidthInMeters(overlay, 2.6f);
    vr::VROverlay()->SetOverlayInputMethod(overlay, vr::VROverlayInputMethod_Mouse);
    const vr::HmdVector2_t scale = { { static_cast<float>(kPanelWidth), static_cast<float>(kPanelHeight) } };
    vr::VROverlay()->SetOverlayMouseScale(overlay, &scale);
    vr::VROverlay()->SetOverlayFlag(overlay, vr::VROverlayFlags_SendVRSmoothScrollEvents, true);
    vr::VROverlay()->SetOverlayFromFile(thumbnail, (ExeDir() / "fvr_settings_icon.png").string().c_str());

    Offscreen panel;
    if (!panel.Create(device.Get()))
        return 1;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    SetupStyle(26.0f);
    ImGui_ImplDX11_Init(device.Get(), context.Get());
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(kPanelWidth), static_cast<float>(kPanelHeight));
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    io.ConfigInputTrickleEventQueue = false; // we draw on demand: take a whole input burst per frame
    Ui ui;
    LoadLogo(device.Get(), ui);

    DriverLink link;
    link.Start();
    auto last = std::chrono::steady_clock::now();
    auto lastInput = last - std::chrono::seconds(10);
    bool running = true, wasVisible = false, drawnOnce = false;
    while (running) {
        vr::VREvent_t ev;
        while (vr::VRSystem()->PollNextEvent(&ev, sizeof(ev))) {
            if (ev.eventType == vr::VREvent_Quit) {
                vr::VRSystem()->AcknowledgeQuit_Exiting();
                running = false;
            }
        }
        bool hadInput = false;
        while (vr::VROverlay()->PollNextOverlayEvent(overlay, &ev, sizeof(ev))) {
            hadInput = true;
            switch (ev.eventType) {
            case vr::VREvent_MouseMove:
                io.AddMousePosEvent(ev.data.mouse.x, kPanelHeight - ev.data.mouse.y); // overlay origin is bottom-left
                break;
            case vr::VREvent_MouseButtonDown:
            case vr::VREvent_MouseButtonUp:
                io.AddMousePosEvent(ev.data.mouse.x, kPanelHeight - ev.data.mouse.y);
                io.AddMouseButtonEvent(ev.data.mouse.button == vr::VRMouseButton_Right ? 1 : 0,
                    ev.eventType == vr::VREvent_MouseButtonDown);
                break;
            case vr::VREvent_ScrollSmooth:
                io.AddMouseWheelEvent(ev.data.scroll.xdelta, ev.data.scroll.ydelta);
                break;
            case vr::VREvent_FocusLeave:
                io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
                break;
            default:
                break;
            }
        }
        if (!running)
            break;

        const bool visible = vr::VROverlay()->IsOverlayVisible(overlay) || vr::VROverlay()->IsActiveDashboardOverlay(overlay);
        const auto now = std::chrono::steady_clock::now();
        if (visible != wasVisible)
            Log(visible ? "tab opened" : "tab closed");
        link.SetWanted(visible);
        if (!visible && drawnOnce) {
            wasVisible = false;
            Sleep(100); // idle: no rendering at all
            continue;
        }
        const bool refreshed = link.Sync();
        if (hadInput)
            lastInput = now;
        wasVisible = visible;
        const bool recentInput = now - lastInput < std::chrono::milliseconds(300);
        if (recentInput || refreshed || ImGui::IsAnyItemActive() || !drawnOnce) {
            drawnOnce = true;
            io.DeltaTime = std::max(0.001f, std::chrono::duration<float>(now - last).count());
            last = now;
            RenderTo(context.Get(), panel.rtv.Get(), link, ui);
            vr::Texture_t tex{ panel.texture.Get(), vr::TextureType_DirectX, vr::ColorSpace_Auto };
            const vr::EVROverlayError texErr = vr::VROverlay()->SetOverlayTexture(overlay, &tex);
            if (texErr != vr::VROverlayError_None)
                Log("SetOverlayTexture: %s", vr::VROverlay()->GetOverlayErrorNameFromEnum(texErr));
        }
        Sleep(11);
    }

    link.Stop();
    ImGui_ImplDX11_Shutdown();
    ImGui::DestroyContext();
    vr::VR_Shutdown();
    return 0;
}

// ---------------------------------------------------------------- screenshot (design check)

// Fake stats for checking layouts without SteamVR (--demo).
void FillDemo(DriverLink& link, int step)
{
    const float wobble = std::sin(step * 0.7f);
    link.connected = true;
    link.stats = { { "connected", "1" }, { "streaming", "1" }, { "headset", "Quest Pro (FragmentsVR)" },
        { "headsetIp", "192.168.68.116" }, { "sendFps", std::to_string(89.5f + wobble * 0.6f) },
        { "mbps", std::to_string(144.0f + wobble * 9.0f) }, { "encodeMs", std::to_string(7.6f + wobble * 0.5f) },
        { "trackingHz", std::to_string(90.0f + wobble) }, { "gameAudio", "1" }, { "mic", "1" }, { "eyes", "1" }, { "face", "1" },
        { "headsetBattery", "73" }, { "headsetCharging", "0" } };
    link.levels = { { "micRms", std::to_string(-22.0f + wobble * 4) }, { "micPeak", std::to_string(-9.0f + wobble * 3) },
        { "gameRms", std::to_string(-16.0f - wobble * 2) }, { "gamePeak", std::to_string(-4.0f - wobble) } };
    ++link.syncs;
    ++link.statsVersion;
}

int RunScreenshot(const std::filesystem::path& out, int page, float baseSize, bool demo)
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (!CreateDevice(&device, &context))
        return 1;
    Offscreen panel;
    if (!panel.Create(device.Get()))
        return 1;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    SetupStyle(baseSize);
    ImGui_ImplDX11_Init(device.Get(), context.Get());
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(kPanelWidth), static_cast<float>(kPanelHeight));
    Ui ui;
    ui.page = page;
    LoadLogo(device.Get(), ui);

    const bool vr = !demo && InitVr(vr::VRApplication_Background, 1);
    DriverLink link;
    if (demo) {
        for (int i = 0; i < 40; ++i) {
            FillDemo(link, i);
            io.DeltaTime = 1.0f / 60.0f;
            RenderTo(context.Get(), panel.rtv.Get(), link, ui);
        }
    } else if (vr) {
        link.SetWanted(true);
        link.Start();
        // Collect ~5 s of stats so the sparklines have something to show.
        for (int i = 0; i < 250; ++i) {
            if (link.Sync()) {
                io.DeltaTime = 1.0f / 60.0f;
                RenderTo(context.Get(), panel.rtv.Get(), link, ui);
            }
            Sleep(20);
        }
    }
    for (int i = 0; i < 3; ++i) { // a few frames so layout settles
        io.DeltaTime = 1.0f / 60.0f;
        RenderTo(context.Get(), panel.rtv.Get(), link, ui);
    }
    const bool ok = SavePng(device.Get(), context.Get(), panel.texture.Get(), out);
    link.Stop();
    ImGui_ImplDX11_Shutdown();
    ImGui::DestroyContext();
    if (vr)
        vr::VR_Shutdown();
    return ok ? 0 : 2;
}

// ---------------------------------------------------------------- desktop window

ComPtr<IDXGISwapChain> g_swap;
ComPtr<ID3D11RenderTargetView> g_backbuffer;
ComPtr<ID3D11Device> g_device;

void CreateBackbuffer()
{
    ComPtr<ID3D11Texture2D> back;
    g_swap->GetBuffer(0, IID_PPV_ARGS(&back));
    g_device->CreateRenderTargetView(back.Get(), nullptr, &g_backbuffer);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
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

// ---------------------------------------------------------------- VR View (desktop mirror)
//
// SteamVR's own VR View stays black with our direct-mode headset, but the compositor's
// mirror textures (IVRCompositor::GetMirrorTextureD3D11) are fine, so this window shows
// those. It costs only its own swap chain, and only while it is open.

constexpr wchar_t kVrViewClass[] = L"FragmentsVRView";
int g_viewMode = 2; // 0 left, 1 right, 2 both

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

LRESULT CALLBACK VrViewProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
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

} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR args, int)
{
    const std::wstring a = args ? args : L"";
    if (a.find(L"--vrview") != std::wstring::npos) {
        OpenLog(L"fvr_vrview.log");
        return RunVrView(inst);
    }
    OpenLog(L"fvr_settings.log");
    if (a.find(L"--desktop") != std::wstring::npos)
        return RunDesktop(inst);
    const size_t shot = a.find(L"--screenshot");
    if (shot != std::wstring::npos) {
        // --screenshot <path> [--page N] [--vr]
        std::wistringstream in(a.substr(shot + 12));
        std::wstring path;
        in >> path;
        int page = 0;
        const size_t pp = a.find(L"--page");
        if (pp != std::wstring::npos)
            page = std::clamp(_wtoi(a.c_str() + pp + 6), 0, IM_ARRAYSIZE(kPages) - 1);
        const float size = a.find(L"--vr") != std::wstring::npos ? 26.0f : 18.0f;
        return RunScreenshot(path, page, size, a.find(L"--demo") != std::wstring::npos);
    }
    return RunOverlay();
}
