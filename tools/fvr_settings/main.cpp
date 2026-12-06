// fvr_settings - the FragmentsVR settings panel.
//
// Normally started by the driver when SteamVR starts: it adds a "FragmentsVR" tab to
// the SteamVR dashboard, used with the controller laser. Other modes:
//   fvr_settings.exe --desktop                       the same panel in a desktop window
//   fvr_settings.exe --vrview                        desktop mirror of the headset (our VR View)
//   fvr_settings.exe --screenshot out.png [--page N]  render one page to a PNG (for checking the design)
//   ... --demo --wrist-replay <VRChat log> --at 2026.11.28-23:51:25  with the wrist display as the
//       add-ons drew it at that moment of the log (saved as out_wrist.png)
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

#include "addons.h"
#include "media.h"
#include "perf.h"
#include "playspace.h"
#include "updater.h"
#include "store.h"

#include <openvr.h>

#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>
#include <shellapi.h>
#include <tlhelp32.h>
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
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <deque>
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
    static std::mutex mutex; // the media thread logs too: keep lines whole
    std::lock_guard lock(mutex);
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
// The wrist display (add-ons): its own small overlay on the left controller. Its ImGui
// window is drawn in the same frame as the panel (left out of the panel's own image)
// and rendered into its own texture.
constexpr int kHudWidth = 640;
constexpr int kHudHeight = 880;    // the watch on top, add-on content below it (see DrawHudWindow)
constexpr float kHudAnchorY = 230; // the first card's center: the point placed on your wrist
// The watch's performance card: its own small overlay above the watch, drawn in the same
// ImGui frame off to the side (inside the panel's display, where ImGui draws it).
constexpr float kStatsX = 700.0f;
constexpr int kStatsWidth = 640;
constexpr int kStatsHeight = 400;
constexpr char kStatsKey[] = "fragmentsvr.stats";
// The watch's cards, each with its own overlay and texture (all kStatsWidth x kStatsHeight),
// drawn at these spots of the ImGui display.
// kCardAddon shows an add-on's own panel (panel.show), the most recently opened one.
// Cards 1.. are the add-on panel slots (up to kPanelSlots panels open at once).
constexpr int kPanelSlots = addons::Host::kPanelSlots;
enum { kCardStats = 0, kCardAddon = 1, kCardCount = 1 + kPanelSlots };
// Where each card's window sits in ImGui's display (they only need distinct spots: each is
// drawn into its own texture).
constexpr float kCardX[kCardCount] = { kStatsX, kStatsX, 0.0f, 0.0f };
constexpr float kCardY[kCardCount] = { 0.0f, 450.0f, 0.0f, 450.0f };
constexpr const char* kCardKeys[kCardCount] = { kStatsKey, "fragmentsvr.addonpanel", "fragmentsvr.addonpanel2", "fragmentsvr.addonpanel3" };
constexpr float kFloatRange = 4.0f; // meters: popped-out cards can be pointed at from this far
constexpr float kPointerRange = 0.45f; // meters: aiming at the wrist display from closer than this shows the pointer
constexpr float kHudX = 0.0f; // inside the display (ImGui skips windows outside it); never in the panel's image
constexpr char kHudKey[] = "fragmentsvr.hud";

// ---------------------------------------------------------------- look

namespace col {
// Glitch-pop look (2026-12-05 redesign): hot pink + acid green on near-black, pale lavender fills,
// periwinkle for the offset "sticker" shadows. Warnings are coral.
const ImVec4 Bg(0.047f, 0.039f, 0.071f, 1.0f);       // #0c0a12
const ImVec4 Sidebar(0.031f, 0.027f, 0.047f, 1.0f);
const ImVec4 Card(0.0f, 0.0f, 0.0f, 0.0f);            // rows are flat now: no card fill
const ImVec4 CardHover(0.078f, 0.063f, 0.114f, 1.0f); // #14101d
const ImVec4 Line(0.149f, 0.133f, 0.216f, 1.0f);      // #262237
const ImVec4 Text(0.965f, 0.953f, 1.0f, 1.0f);        // #f6f3ff
const ImVec4 Dim(0.667f, 0.651f, 0.769f, 1.0f);       // #aaa6c4
const ImVec4 Accent(1.0f, 0.239f, 0.498f, 1.0f);      // hot pink #ff3d7f
const ImVec4 Accent2(0.561f, 0.608f, 1.0f, 1.0f);     // periwinkle #8f9bff
const ImVec4 Pale(0.847f, 0.859f, 0.941f, 1.0f);      // #d8dbf0, selected segments / outlines
const ImVec4 Ink(0.071f, 0.024f, 0.043f, 1.0f);       // #12060b, text on pink / pale
const ImVec4 Track(0.173f, 0.153f, 0.251f, 1.0f);     // #2c2740, empty slider tracks, inactive fills
const ImVec4 Good(0.651f, 0.902f, 0.0f, 1.0f);        // acid #a6e600
const ImVec4 Warn(1.0f, 0.416f, 0.302f, 1.0f);        // coral #ff6a4d
const ImVec4 Bad(1.0f, 0.298f, 0.357f, 1.0f);
} // namespace col

ImU32 U32(const ImVec4& c, float alpha = 1.0f)
{
    return ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, c.w * alpha));
}

struct Fonts
{
    ImFont* regular = nullptr;
    ImFont* semibold = nullptr;
    ImFont* bold = nullptr; // the wrist display's big numbers
    float base = 18.0f; // regular text size; everything else scales from it
} g_fonts;

float S() { return g_fonts.base / 18.0f; } // layout scale (1 on desktop, larger in VR)

void SetupStyle(float baseSize)
{
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // nothing to remember about window layout
    g_fonts.base = baseSize;
    // Segoe UI, with Windows' Japanese, Chinese, Korean and symbol fonts behind it for
    // characters it lacks (VRChat names are full of them). Glyphs load only when used.
    auto addFont = [&](const char* path) -> ImFont* {
        if (!std::filesystem::exists(path))
            return nullptr;
        ImFont* font = io.Fonts->AddFontFromFileTTF(path, baseSize);
        if (!font)
            return nullptr;
        for (const char* fallback : { "C:\\Windows\\Fonts\\seguisym.ttf", "C:\\Windows\\Fonts\\YuGothM.ttc", "C:\\Windows\\Fonts\\msyh.ttc",
                 "C:\\Windows\\Fonts\\malgun.ttf", "C:\\Windows\\Fonts\\seguiemj.ttf" }) {
            if (!std::filesystem::exists(fallback))
                continue;
            ImFontConfig merge;
            merge.MergeMode = true;
            merge.DstFont = font;
            io.Fonts->AddFontFromFileTTF(fallback, baseSize, &merge);
        }
        return font;
    };
    g_fonts.regular = addFont("C:\\Windows\\Fonts\\segoeui.ttf");
    g_fonts.semibold = addFont("C:\\Windows\\Fonts\\seguisb.ttf");
    if (!g_fonts.regular)
        g_fonts.regular = io.Fonts->AddFontDefault();
    if (!g_fonts.semibold)
        g_fonts.semibold = g_fonts.regular;
    g_fonts.bold = addFont("C:\\Windows\\Fonts\\segoeuib.ttf");
    if (!g_fonts.bold)
        g_fonts.bold = g_fonts.semibold;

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

// ---------------------------------------------------------------- system usage

// What the PC is busy with, per process, for the Overview's CPU / RAM / GPU / VRAM chips
// and their breakdowns: process times and working sets, Windows' "GPU Engine" counters,
// and "GPU Process Memory\Local Usage" for VRAM. (Not "Dedicated Usage": that counts all
// video memory a process can address, shared surfaces included, and wildly overstates;
// "Local Usage" adds up to what nvidia-smi reports.)
struct ProcInfo
{
    std::string name; // exe name, UTF-8
    DWORD pid = 0;
    float cpu = 0;    // % of all cores
    float ramMb = 0;  // working set
    float gpu = 0;    // % of the busiest GPU engine
    float vramMb = 0; // video memory resident on the GPU
};

struct SystemSnapshot
{
    bool valid = false;
    std::string gpuName;
    float cpu = -1, ramUsedMb = 0, ramTotalMb = 0, gpu = -1, vramUsedMb = 0, vramTotalMb = 0;
    std::vector<ProcInfo> procs;
};

class SystemProbe
{
public:
    ~SystemProbe()
    {
        if (m_query)
            PdhCloseQuery(m_query);
    }

    SystemSnapshot Read()
    {
        SystemSnapshot snap;
        const ULONGLONG nowTicks = GetTickCount64();
        const double elapsed100ns = m_lastTicks ? (nowTicks - m_lastTicks) * 10000.0 : 0.0;
        m_lastTicks = nowTicks;
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        const double cores = si.dwNumberOfProcessors;

        // Whole-machine CPU from idle vs busy time since the last read.
        FILETIME idleF, kernelF, userF;
        if (GetSystemTimes(&idleF, &kernelF, &userF)) {
            const uint64_t idle = ToU64(idleF), total = ToU64(kernelF) + ToU64(userF); // kernel includes idle
            if (m_lastSysTotal && total > m_lastSysTotal)
                snap.cpu = static_cast<float>(100.0 * (1.0 - double(idle - m_lastSysIdle) / double(total - m_lastSysTotal)));
            m_lastSysIdle = idle;
            m_lastSysTotal = total;
        }
        MEMORYSTATUSEX mem{ sizeof(mem) };
        if (GlobalMemoryStatusEx(&mem)) {
            snap.ramTotalMb = static_cast<float>(mem.ullTotalPhys / 1048576.0);
            snap.ramUsedMb = static_cast<float>((mem.ullTotalPhys - mem.ullAvailPhys) / 1048576.0);
        }

        // Every process: name, CPU time and memory.
        std::map<DWORD, uint64_t> cpuNow;
        std::map<DWORD, size_t> index;
        HANDLE snapH = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapH != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W e{ sizeof(e) };
            for (BOOL ok = Process32FirstW(snapH, &e); ok; ok = Process32NextW(snapH, &e)) {
                ProcInfo pi;
                pi.pid = e.th32ProcessID;
                pi.name = Utf8(e.szExeFile);
                if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID)) {
                    FILETIME c, x, k, u;
                    if (GetProcessTimes(h, &c, &x, &k, &u)) {
                        const uint64_t t = ToU64(k) + ToU64(u);
                        cpuNow[pi.pid] = t;
                        auto prev = m_lastCpu.find(pi.pid);
                        if (prev != m_lastCpu.end() && elapsed100ns > 0 && t >= prev->second)
                            pi.cpu = static_cast<float>(100.0 * (t - prev->second) / (elapsed100ns * cores));
                    }
                    PROCESS_MEMORY_COUNTERS pmc{ sizeof(pmc) };
                    if (K32GetProcessMemoryInfo(h, &pmc, sizeof(pmc)))
                        pi.ramMb = static_cast<float>(pmc.WorkingSetSize / 1048576.0);
                    CloseHandle(h);
                }
                index[pi.pid] = snap.procs.size();
                snap.procs.push_back(std::move(pi));
            }
            CloseHandle(snapH);
        }
        m_lastCpu = std::move(cpuNow);

        // GPU: engine utilization and dedicated memory per process.
        if (m_query || Open()) {
            if (PdhCollectQueryData(m_query) == ERROR_SUCCESS) {
                std::map<DWORD, std::map<std::string, double>> engine; // pid -> engine type -> %
                std::map<std::string, double> engineTotal;
                for (const auto& [name, value] : Items(m_engine, PDH_FMT_DOUBLE)) {
                    const DWORD pid = PidOf(name);
                    const size_t et = name.find("engtype_");
                    const std::string type = et == std::string::npos ? "?" : name.substr(et + 8);
                    engine[pid][type] += value;
                    engineTotal[type] += value;
                }
                double gpu = 0;
                for (const auto& [_, v] : engineTotal)
                    gpu = std::max(gpu, v);
                snap.gpu = static_cast<float>(std::min(gpu, 100.0));
                for (const auto& [pid, types] : engine) {
                    double busiest = 0;
                    for (const auto& [_, v] : types)
                        busiest = std::max(busiest, v);
                    auto it = index.find(pid);
                    if (it != index.end())
                        snap.procs[it->second].gpu = static_cast<float>(std::min(busiest, 100.0));
                }
                for (const auto& [name, value] : Items(m_vram, PDH_FMT_LARGE)) {
                    auto it = index.find(PidOf(name));
                    if (it != index.end())
                        snap.procs[it->second].vramMb += static_cast<float>(value / 1048576.0);
                }
                double used = 0;
                for (const auto& [_, value] : Items(m_adapterVram, PDH_FMT_LARGE))
                    used = std::max(used, value); // one per GPU; ours is the big one
                snap.vramUsedMb = static_cast<float>(used / 1048576.0);
            }
            snap.vramTotalMb = m_vramTotalMb;
            snap.gpuName = m_gpuName;
        }
        snap.valid = true;
        return snap;
    }

private:
    static uint64_t ToU64(const FILETIME& f) { return (uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime; }

    static std::string Utf8(const wchar_t* w)
    {
        char buf[MAX_PATH * 2];
        const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, buf, sizeof(buf), nullptr, nullptr);
        return n > 0 ? std::string(buf) : std::string();
    }

    // Counter instance names look like "pid_1234_luid_0x..._phys_0[_eng_0_engtype_3D]".
    static DWORD PidOf(const std::string& name)
    {
        return name.rfind("pid_", 0) == 0 ? static_cast<DWORD>(std::strtoul(name.c_str() + 4, nullptr, 10)) : 0;
    }

    bool Open()
    {
        if (PdhOpenQueryW(nullptr, 0, &m_query) != ERROR_SUCCESS)
            return false;
        if (PdhAddEnglishCounterW(m_query, L"\\GPU Engine(*)\\Utilization Percentage", 0, &m_engine) != ERROR_SUCCESS ||
            PdhAddEnglishCounterW(m_query, L"\\GPU Process Memory(*)\\Local Usage", 0, &m_vram) != ERROR_SUCCESS ||
            PdhAddEnglishCounterW(m_query, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &m_adapterVram) != ERROR_SUCCESS) {
            PdhCloseQuery(m_query);
            m_query = nullptr;
            return false;
        }
        PdhCollectQueryData(m_query); // utilization is a rate: needs a first sample
        ComPtr<IDXGIFactory1> factory;
        ComPtr<IDXGIAdapter1> adapter;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && SUCCEEDED(factory->EnumAdapters1(0, &adapter))) {
            DXGI_ADAPTER_DESC1 d;
            adapter->GetDesc1(&d);
            m_vramTotalMb = static_cast<float>(d.DedicatedVideoMemory / 1048576.0);
            m_gpuName = Utf8(d.Description);
        }
        return true;
    }

    static std::vector<std::pair<std::string, double>> Items(PDH_HCOUNTER counter, DWORD format)
    {
        std::vector<std::pair<std::string, double>> out;
        DWORD bytes = 0, count = 0;
        if (PdhGetFormattedCounterArrayW(counter, format, &bytes, &count, nullptr) != PDH_MORE_DATA)
            return out;
        std::vector<uint8_t> buf(bytes);
        auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data());
        if (PdhGetFormattedCounterArrayW(counter, format, &bytes, &count, items) != ERROR_SUCCESS)
            return out;
        for (DWORD i = 0; i < count; ++i) {
            if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA && items[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA)
                continue;
            const double v = format == PDH_FMT_LARGE ? static_cast<double>(items[i].FmtValue.largeValue) : items[i].FmtValue.doubleValue;
            out.emplace_back(Utf8(items[i].szName), v);
        }
        return out;
    }

    PDH_HQUERY m_query = nullptr;
    PDH_HCOUNTER m_engine = nullptr, m_vram = nullptr, m_adapterVram = nullptr;
    float m_vramTotalMb = 0;
    std::string m_gpuName;
    std::map<DWORD, uint64_t> m_lastCpu;
    uint64_t m_lastSysIdle = 0, m_lastSysTotal = 0;
    ULONGLONG m_lastTicks = 0;
};

// ---------------------------------------------------------------- driver link

struct SettingRow
{
    std::string key, group, label, unit, kind, description;
    float min = 0, max = 1, value = 0, defaultValue = 0;
    bool live = true;
    bool pending = false; // restart-only and changed since SteamVR started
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
        system = m_system;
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

    // Sends a driver command ("restart", "tune start") on the worker thread.
    void Command(const std::string& cmd)
    {
        std::lock_guard l(m_mutex);
        m_commands.push_back(cmd);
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
    SystemSnapshot system; // CPU / RAM / GPU / VRAM, refreshed every 2 s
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
            if (f.size() > 11)
                r.pending = f[11] == "1";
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
        auto lastSystem = lastRefresh;
        SystemProbe probe;
        while (m_running) {
            std::map<std::string, float> pending;
            std::vector<std::string> commands;
            {
                std::lock_guard l(m_mutex);
                pending.swap(m_pending);
                commands.swap(m_commands);
            }
            for (const std::string& c : commands) {
                std::string reply;
                Request(c, &reply);
                if (reply.rfind("error", 0) == 0) {
                    std::lock_guard l(m_mutex);
                    m_lastError = reply;
                }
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
            if (!pending.empty() || !commands.empty() || (m_wanted && now - lastRefresh > std::chrono::milliseconds(500))) {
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
            if (m_wanted && now - lastSystem > std::chrono::seconds(2)) {
                lastSystem = now;
                SystemSnapshot snap = probe.Read(); // tens of ms, on this thread only
                std::lock_guard l(m_mutex);
                m_system = std::move(snap);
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
    SystemSnapshot m_system;
    std::vector<std::string> m_commands;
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

// Where the wrist display sits (saved as wrist.ini in the add-ons folder). Distances in
// cm, relative to the controller: along = back toward the elbow, up = above the arm,
// side = toward the thumb (mirrored for the right hand). Tilt = how far it faces up.
struct WristSettings
{
    float hand = 0;     // 0 left, 1 right
    float size = 11;    // width, cm
    float along = 13;
    float up = 2.5f;
    float side = 0;
    float tilt = 60;    // degrees
    bool preview = false; // show a sample even when no add-on shows anything
    // The watch (Watch page): time and date, plus what's playing and battery levels.
    bool watch = true;
    bool media = true;
    bool batteries = true;
    bool lookToShow = true; // fade in only while you look at it
    // The watch's cards (kCardStats, kCardAddon): open above the watch, or popped out to
    // float in the room (world pose, standing space; width in meters).
    struct Card
    {
        bool open = false;
        bool floating = false;
        float pose[3][4] = {};
        float width = 0.30f;
    } cards[kCardCount];
    // Placed by grabbing it (see RunOverlay): the full pose relative to the controller,
    // used instead of along/up/side/tilt.
    bool custom = false;
    float pose[3][4] = {};
};

// One problem the troubleshooting card found: what's wrong, why, and what to do.
struct Issue
{
    std::string title, detail;
    ImVec4 color;
    int action = 0; // 0 none, 1 run the connection test, 2 turn on auto bitrate, 3 show VRAM, 4 show GPU
};

struct Ui
{
    ImTextureID logo = 0;
    ImVec2 logoSize{};
    int page = 0; // index into kPages
    int breakdown = -1; // open resource breakdown: 0 CPU, 1 RAM, 2 GPU, 3 VRAM
    bool restarting = false; // the Restart SteamVR button was pressed
    double confirmUntil = -1;  // "this also closes <game>": waiting for a second press until then
    std::string confirmGame;

    // "Changed X · Undo" for a few seconds after any change.
    struct Toast
    {
        std::string text;
        std::vector<std::pair<std::string, float>> undo; // setting key -> value before
        double shownAt = -100.0;
    } toast;
    void Changed(std::string text, std::vector<std::pair<std::string, float>> undo)
    {
        toast = { std::move(text), std::move(undo), ImGui::GetTime() };
    }
    // Play space page: the engine (null where there is no SteamVR), the bindings editor and the
    // body-tracking view on the Overview.
    playspace::Engine* play = nullptr;
    struct BindEditor
    {
        int key = -1; // playspace::BindId being edited, -1 = closed
        playspace::Binding draft;
        std::string found; // "Detected: A on the right controller"
    } bindEdit;
    bool playAdvanced = false;
    std::string playNotice; // "Gravity on" etc., shown in the Play space page's title row
    double playNoticeAt = -100;
    // The standing-universe positions of everything SteamVR tracks, refreshed by RunOverlay (metres).
    struct BodyView
    {
        bool valid = false;
        float head[3] = {}, headFwd[2] = { 0, -1 }; // facing direction in the floor plane (x, z)
        bool hand[2] = {};                          // left / right present
        float handPos[2][3] = {};
        struct Tracker
        {
            float p[3] = {};
            int role = 3;        // 0 hip, 1 left foot, 2 right foot, 3 unknown
            float battery = -1;  // 0..1, -1 unknown
            std::string name;
        };
        std::vector<Tracker> trackers;
    } body;
    float viewYaw = 0, viewPitch = 0; // the body view's camera, degrees
    bool viewAuto = false;
    int selTracker = -1;
    std::map<std::string, float> dragStart; // a slider's value when the drag began
    int tuneApplied = -1;                   // last connection-test run whose result was applied
    // Troubleshooting: each issue stays listed a while after it clears, so it doesn't flicker.
    std::map<std::string, std::pair<Issue, double>> issues; // key -> (issue, last seen)
    const SystemSnapshot* sys = nullptr; // set each frame from the driver link
    addons::Host* addons = nullptr;      // add-on scripts (null where they don't run)
    ImDrawList* hudList = nullptr;       // this frame's wrist display (see DrawHudWindow)
    WristSettings wrist;
    uint64_t wristVersion = 1;           // bumped on every change: re-place and redraw
    bool wristAdjusting = false;         // SteamVR menu open on the Add-ons page: the sample shows the grab hint
    bool wristHot = false;               // a hand is close enough to grab it (brighter border)
    bool wristGrabbed = false;
    // The watch's content, refreshed by RunOverlay (or filled in for screenshots).
    struct Battery
    {
        int kind = 0; // 0 headset, 1 left controller, 2 right controller, 3 tracker
        float level = 0; // 0..1
        bool charging = false;
        bool operator==(const Battery&) const = default;
    };
    struct WatchState
    {
        std::string time, date;
        std::string session; // time in VR so far ("1h 23m"), empty when unknown
        media::NowPlaying media;
        std::vector<Battery> batteries;
    } watch;
    media::Player* player = nullptr;
    // The watch's buttons this frame, in wrist-display pixels (previous, play/pause, next,
    // stats); zero-size when not shown. watchHover/watchPress: which one the pointer is on.
    ImVec4 watchButtons[4] = {}; // ... 3 the performance card
    perf::Stats perf;                   // the performance card's numbers
    // Each watch card this frame: its draw list (see DrawCardWindow), its rectangle and its
    // header buttons (0 pop out / put back on the wrist, 1 close) in its texture's pixels,
    // and the pointer on it.
    struct CardView
    {
        ImDrawList* list = nullptr;
        ImVec4 rect{}, buttons[2]{};
        // A pointer dot per hand ([0] left, [1] right), and the header button it's on.
        bool cursorOn[2] = {};
        ImVec2 cursor[2]{};
        float cursorDepth[2] = {};
        int handHover[2] = { -1, -1 };
        int hover = -1, press = -1; // a header button either hand is on (lit) / just pressed
    } cards[kCardCount];
    // Add-on buttons (style "button") drawn this frame, on the wrist display (surface 0) or
    // the add-on panel card (surface 1), in that surface's pixels; and which one the
    // pointer is on / was just pressed (indexes into this list).
    struct AddonButton
    {
        int surface = 0;
        ImVec4 rect{};
        addons::Addon* addon = nullptr;
        std::string id;
    };
    std::vector<AddonButton> addonButtons;
    int addonHover[2] = { -1, -1 }; // per hand
    float addonScroll[kPanelSlots] = {};    // each add-on panel's scroll offset, in px (when its lines don't all fit)
    float addonScrollMax[kPanelSlots] = {}; // how far it can scroll (0 = everything fits)
    int addonPress = -1;
    bool AddonButtonLit(int index) const { return index >= 0 && (addonHover[0] == index || addonHover[1] == index); }
    int watchHover = -1, watchPress = -1;
    // Where the other controller's tip lines up with the wrist display (pixels) and how far
    // in front of it (meters), while it's close: drawn as a pointer dot.
    ImVec4 hudCards[2] = {}; // the wrist display's cards this frame (watch, add-ons), in pixels
    bool cursorOn = false;
    ImVec2 cursor{};
    float cursorDepth = 0;
    const SystemSnapshot& system() const
    {
        static const SystemSnapshot none;
        return sys ? *sys : none;
    }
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

const char* kPages[] = { "Overview", "Picture", "Display", "Audio", "Controllers", "Play space", "Face & eyes", "Watch", "Add-ons" };

// The driver leaves eye/face settings out when the headset has no such tracking (Quest 2, 3).
// No settings yet (driver not reachable) or the demo: show everything.
bool HasFaceEyes(const DriverLink& link)
{
    if (link.settings.empty())
        return true;
    for (const SettingRow& r : link.settings)
        if (r.key == "vrchatFaceOsc")
            return true;
    return false;
}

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
    case 5: // eye
        dl->AddBezierQuadratic(ImVec2(c.x - s, c.y), ImVec2(c.x, c.y - s * 1.05f), ImVec2(c.x + s, c.y), color, t, 16);
        dl->AddBezierQuadratic(ImVec2(c.x - s, c.y), ImVec2(c.x, c.y + s * 1.05f), ImVec2(c.x + s, c.y), color, t, 16);
        dl->AddCircleFilled(c, s * 0.3f, color);
        break;
    case 6: // watch: face, hands, strap
        dl->AddRectFilled(ImVec2(c.x - s * 0.38f, c.y - s), ImVec2(c.x + s * 0.38f, c.y - s * 0.55f), color, 1.5f * S());
        dl->AddRectFilled(ImVec2(c.x - s * 0.38f, c.y + s * 0.55f), ImVec2(c.x + s * 0.38f, c.y + s), color, 1.5f * S());
        dl->AddCircle(c, s * 0.62f, color, 24, t);
        dl->AddLine(c, ImVec2(c.x, c.y - s * 0.36f), color, t);
        dl->AddLine(c, ImVec2(c.x + s * 0.26f, c.y + s * 0.1f), color, t);
        break;
    default: // add-ons: puzzle piece (square, knob on top and right)
        dl->AddRectFilled(ImVec2(c.x - s * 0.8f, c.y - s * 0.5f), ImVec2(c.x + s * 0.5f, c.y + s * 0.8f), color, 2 * S());
        dl->AddCircleFilled(ImVec2(c.x - s * 0.15f, c.y - s * 0.62f), s * 0.26f, color);
        dl->AddCircleFilled(ImVec2(c.x + s * 0.62f, c.y + s * 0.15f), s * 0.26f, color);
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
    const float line = std::max(1.5f, 1.5f * S());
    if (*on) { // acid track, dark outline, pink offset "sticker" shadow
        dl->AddRectFilled(ImVec2(p.x + 2.5f * S(), p.y + 2.5f * S()), ImVec2(p.x + w + 2.5f * S(), p.y + h + 2.5f * S()), U32(col::Accent), h * 0.5f);
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), U32(col::Good), h * 0.5f);
        dl->AddRect(p, ImVec2(p.x + w, p.y + h), U32(col::Ink), h * 0.5f, 0, line);
    } else {
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), U32(hovered ? ImVec4(0.12f, 0.10f, 0.17f, 1) : ImVec4(0.106f, 0.090f, 0.153f, 1)), h * 0.5f);
        dl->AddRect(p, ImVec2(p.x + w, p.y + h), U32(ImVec4(0.227f, 0.204f, 0.322f, 1)), h * 0.5f, 0, line);
    }
    const float r = h * 0.5f - 4 * S();
    const float cx = *on ? p.x + w - h * 0.5f : p.x + h * 0.5f;
    dl->AddCircleFilled(ImVec2(cx, p.y + h * 0.5f), r, U32(*on ? col::Ink : col::Dim));
    return clicked;
}

// Height of one line of text in this font and size.
float LineHeightOf(ImFont* font, float size)
{
    ImGui::PushFont(font, size);
    const float h = ImGui::GetTextLineHeight();
    ImGui::PopFont();
    return h;
}

// Cursor Y that centers something `h` tall on a row `rowH` tall starting at `rowTop`.
float CenteredY(float rowTop, float rowH, float h)
{
    return rowTop + (rowH - h) * 0.5f;
}

// A switch with its label to the right. Both are centered on a row `rowH` tall that starts at
// the cursor (pass the height of whatever else is on the line, e.g. a button next to it).
bool LabeledSwitch(const char* id, bool* on, const char* label, float rowH)
{
    const float top = ImGui::GetCursorPosY();
    const float size = g_fonts.base * 0.9f;
    ImGui::SetCursorPosY(CenteredY(top, rowH, 28 * S()));
    const bool toggled = Switch(id, on);
    // The label is drawn by hand: ImGui::Text would add the neighbouring button's text offset.
    const ImVec2 box = ImGui::GetItemRectMin();
    ImGui::PushFont(g_fonts.regular, size);
    const ImVec2 textSize = ImGui::CalcTextSize(label);
    ImGui::PopFont();
    const float x = box.x + 50 * S() + 10 * S();
    ImGui::GetWindowDrawList()->AddText(g_fonts.regular, size, ImVec2(x, box.y + (28 * S() - textSize.y) * 0.5f),
        U32(col::Text), label);
    ImGui::SameLine(0, 10 * S());
    ImGui::Dummy(ImVec2(textSize.x, 28 * S())); // so hovering the label works like the other labels
    return toggled;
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
    dl->AddRectFilled(p, ImVec2(p.x + total + 4 * S(), p.y + h + 4 * S()), U32(ImVec4(0.086f, 0.071f, 0.122f, 1)), (h + 4 * S()) * 0.5f);
    dl->AddRect(p, ImVec2(p.x + total + 4 * S(), p.y + h + 4 * S()), U32(col::Track), (h + 4 * S()) * 0.5f, 0, std::max(1.5f, 1.5f * S()));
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
            dl->AddRectFilled(ImVec2(x, p.y + 2 * S()), ImVec2(x + widths[i], p.y + 2 * S() + h), U32(col::Pale), h * 0.5f);
        else if (hovered)
            dl->AddRectFilled(ImVec2(x, p.y + 2 * S()), ImVec2(x + widths[i], p.y + 2 * S() + h), U32(ImVec4(1, 1, 1, 0.06f)), h * 0.5f);
        dl->AddText(ImVec2(x + padX, p.y + 2 * S() + 6 * S()), on ? U32(col::Ink) : U32(hovered ? col::Text : col::Dim), options[i].c_str());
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
bool GhostButton(const char* label, ImVec2 padding = ImVec2(18, 10))
{
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1, 1, 1, 0.07f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(1, 1, 1, 0.14f));
    ImGui::PushStyleColor(ImGuiCol_Border, col::Pale);
    ImGui::PushStyleColor(ImGuiCol_Text, col::Text);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, std::max(1.5f, 1.5f * S()));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(padding.x * S(), padding.y * S()));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 60.0f * S()); // pill
    const bool clicked = ImGui::Button(label);
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(5);
    return clicked;
}

// The one main action on a page: pink pill, dark text, periwinkle offset shadow.
bool PrimaryButton(const char* label, ImVec2 padding = ImVec2(22, 12))
{
    const float off = 2.5f * S();
    ImGui::PushFont(g_fonts.semibold, ImGui::GetFontSize());
    const ImVec2 size(ImGui::CalcTextSize(label).x + padding.x * S() * 2, ImGui::GetTextLineHeight() + padding.y * S() * 2);
    ImGui::PopFont();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x + off, p.y + off), ImVec2(p.x + size.x + off, p.y + size.y + off), U32(col::Accent2), size.y * 0.5f);
    ImGui::PushStyleColor(ImGuiCol_Button, col::Accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.0f, 0.36f, 0.58f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(1.0f, 0.45f, 0.65f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, col::Ink);
    ImGui::PushStyleColor(ImGuiCol_Text, col::Ink);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, std::max(1.5f, 1.5f * S()));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(padding.x * S(), padding.y * S()));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 60.0f * S());
    ImGui::PushFont(g_fonts.semibold, ImGui::GetFontSize());
    const bool clicked = ImGui::Button(label);
    ImGui::PopFont();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(5);
    return clicked;
}

// Begins a rounded, faintly outlined card; content goes inside, then EndCard().
void BeginCard(const char* id, float width, float height = 0)
{
    // Flat rows, not boxes: a hairline above, no fill, no outline.
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine(p, ImVec2(p.x + width, p.y), U32(col::Line), 1.0f);
    }
    ImGui::PushStyleColor(ImGuiCol_ChildBg, col::Card);
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8 * S(), 16 * S()));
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

// The small caps label at the top of a card. The first content always starts the same distance below it,
// whatever that content is (ImGui's item spacing otherwise makes the gap depend on what follows).
constexpr float kCardLabelBlock = 31.0f;
void CardLabel(const char* text, const ImVec4& color = col::Accent)
{
    const float y = ImGui::GetCursorPosY();
    Text(g_fonts.semibold, g_fonts.base * 0.72f, color, text);
    ImGui::SetCursorPosY(y + kCardLabelBlock * S());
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

// Hover hint with proper padding (the panel's global window padding is zero for layout,
// and ImGui tooltips would inherit that and hug their text).
void Hint(const char* text)
{
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14 * S(), 9 * S()));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 8 * S());
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.10f, 0.11f, 0.15f, 0.98f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1, 1, 1, 0.12f));
    ImGui::SetTooltip("%s", text);
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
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
        Hint("Reset to default");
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
    Text(g_fonts.semibold, g_fonts.base * 0.9f, peakDb > -1.0f ? col::Bad : peakDb <= kFloor ? col::Dim : col::Good, v);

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
        const ImVec4 stops[4] = { col::Good, col::Good, col::Warn, col::Bad };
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
    CardLabel("LIVE LEVELS");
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

// A small clickable usage chip: label, value, and a thin fill bar along the bottom.
bool ResourceChip(const char* label, const char* value, float fill, ImVec2 size)
{
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushID(label);
    const bool clicked = ImGui::InvisibleButton("chip", size);
    const bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = 10 * S();
    dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), hovered ? U32(col::CardHover) : U32(col::Card), r);
    dl->AddRect(p, ImVec2(p.x + size.x, p.y + size.y), U32(hovered ? col::Accent : ImVec4(1, 1, 1, 0.08f), hovered ? 0.6f : 1.0f), r, 0, 1.0f);
    const ImVec4 c = fill > 0.9f ? col::Bad : fill > 0.75f ? col::Warn : col::Accent;
    const float barY = p.y + size.y - 5 * S();
    dl->AddRectFilled(ImVec2(p.x + 12 * S(), barY), ImVec2(p.x + size.x - 12 * S(), barY + 2 * S()), U32(ImVec4(1, 1, 1, 0.08f)));
    dl->AddRectFilled(ImVec2(p.x + 12 * S(), barY), ImVec2(p.x + 12 * S() + (size.x - 24 * S()) * fill, barY + 2 * S()), U32(c));
    ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.68f);
    const ImVec2 ls = ImGui::CalcTextSize(label);
    dl->AddText(ImVec2(p.x + 12 * S(), p.y + (size.y - ls.y) * 0.5f - 2 * S()), U32(col::Dim), label);
    ImGui::PopFont();
    ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.85f);
    const ImVec2 vs = ImGui::CalcTextSize(value);
    dl->AddText(ImVec2(p.x + 12 * S() + ls.x + 12 * S(), p.y + (size.y - vs.y) * 0.5f - 2 * S()), U32(col::Text), value);
    ImGui::PopFont();
    if (hovered)
        Hint("Show what's using it");
    return clicked;
}

// Which of our own pieces a process is, for labels in the breakdowns.
const char* ProcessRole(const std::string& exe)
{
    std::string e = exe;
    for (char& ch : e)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (e == "vrserver.exe")
        return "SteamVR + FragmentsVR driver";
    if (e == "fvr_settings.exe")
        return "FragmentsVR panel / VR View";
    if (e.rfind("vr", 0) == 0 && (e == "vrcompositor.exe" || e == "vrmonitor.exe" || e == "vrdashboard.exe" || e == "vrwebhelper.exe" ||
                                    e == "vrstartup.exe"))
        return "SteamVR";
    return nullptr;
}

// Full-panel overlay listing what a chip's number is made of, grouped by app.
void DrawBreakdown(DriverLink& link, Ui& ui)
{
    if (ui.breakdown < 0)
        return;
    const SystemSnapshot& sys = link.system;
    const int kind = ui.breakdown;
    const char* titles[4] = { "CPU", "RAM", "GPU", "VRAM" };
    const char* notes[4] = {
        "Share of all CPU cores, averaged over the last 2 seconds.",
        "Memory each app is using right now (its working set).",
        "How busy each app keeps the GPU's busiest engine, like Task Manager.",
        "Video memory each app has on the graphics card right now.",
    };
    auto metric = [&](const ProcInfo& p) { return kind == 0 ? p.cpu : kind == 1 ? p.ramMb : kind == 2 ? p.gpu : p.vramMb; };
    const bool percent = kind == 0 || kind == 2;
    auto fmt = [&](float v, char* out, size_t n) {
        if (percent)
            snprintf(out, n, "%.1f%%", v);
        else if (v >= 1024.0f)
            snprintf(out, n, "%.2f GB", v / 1024.0f);
        else
            snprintf(out, n, "%.0f MB", v);
    };

    // Group by app name: Discord's five processes are one row "Discord.exe x5".
    struct Group
    {
        std::string name;
        int count = 0;
        float value = 0;
    };
    std::map<std::string, Group> groups;
    for (const ProcInfo& p : sys.procs) {
        Group& g = groups[p.name];
        g.name = p.name;
        ++g.count;
        g.value += metric(p);
    }
    std::vector<Group> rows;
    for (auto& [_, g] : groups)
        if (g.value > (percent ? 0.05f : 1.0f))
            rows.push_back(g);
    std::sort(rows.begin(), rows.end(), [](const Group& a, const Group& b) { return a.value > b.value; });
    // What the listed processes don't account for: Windows' own protected processes
    // (which apps can't measure one by one), the kernel and the graphics driver.
    {
        float listed = 0;
        for (const ProcInfo& p : sys.procs)
            listed += metric(p);
        const float total = kind == 0 ? sys.cpu : kind == 1 ? sys.ramUsedMb : kind == 2 ? sys.gpu : sys.vramUsedMb;
        const float rest = total - listed;
        if (rest > (percent ? 0.5f : 64.0f))
            rows.push_back({ "Windows + protected processes", 0, rest });
    }

    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 0.55f));
    ImGui::Begin("##breakdown", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleColor();
    const float w = std::min(io.DisplaySize.x - 120 * S(), 960 * S()), h = io.DisplaySize.y - 110 * S();
    const ImVec2 cardPos((io.DisplaySize.x - w) * 0.5f, (io.DisplaySize.y - h) * 0.5f);
    ImGui::SetCursorScreenPos(cardPos);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.07f, 0.08f, 0.11f, 0.98f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(col::Accent.x, col::Accent.y, col::Accent.z, 0.35f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(28 * S(), 22 * S()));
    ImGui::BeginChild("card", ImVec2(w, h), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar);
    const bool cardHovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);

    GlitchText(g_fonts.semibold, g_fonts.base * 1.6f, titles[kind]);
    {
        char total[64];
        if (kind == 0)
            snprintf(total, sizeof(total), "%.0f%% of all cores", sys.cpu);
        else if (kind == 1)
            snprintf(total, sizeof(total), "%.1f of %.0f GB in use", sys.ramUsedMb / 1024.0f, sys.ramTotalMb / 1024.0f);
        else if (kind == 2)
            snprintf(total, sizeof(total), "%.0f%% busy", sys.gpu);
        else
            snprintf(total, sizeof(total), "%.1f of %.0f GB in use", sys.vramUsedMb / 1024.0f, std::round(sys.vramTotalMb / 1024.0f));
        ImGui::SameLine(0, 18 * S());
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + g_fonts.base * 0.45f);
        Text(g_fonts.semibold, g_fonts.base, col::Accent, total);
    }
    Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim, notes[kind]);
    ImGui::Dummy(ImVec2(0, 8 * S()));

    const float inner = ImGui::GetContentRegionAvail().x;
    const float listH = ImGui::GetContentRegionAvail().y - 60 * S();
    ImGui::BeginChild("rows", ImVec2(inner, listH), ImGuiChildFlags_None);
    const float top = rows.empty() ? 1.0f : std::max(rows.front().value, 0.001f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float rowH = g_fonts.base * 1.9f;
    if (rows.empty())
        Text(g_fonts.regular, g_fonts.base, col::Dim, "Collecting... (give it a couple of seconds)");
    for (const Group& g : rows) {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const char* role = ProcessRole(g.name);
        const ImVec4 c = role ? col::Accent : col::Text;
        if (role)
            dl->AddRectFilled(p, ImVec2(p.x + inner - 14 * S(), p.y + rowH - 4 * S()), U32(col::Accent, 0.07f), 8 * S());
        // name (+ how many processes), role tag, bar, value
        char name[160];
        if (g.count > 1)
            snprintf(name, sizeof(name), "%s  x%d", g.name.c_str(), g.count);
        else
            snprintf(name, sizeof(name), "%s", g.name.c_str());
        ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.92f);
        const float th = ImGui::GetTextLineHeight();
        dl->AddText(ImVec2(p.x + 12 * S(), p.y + (rowH - 4 * S() - th) * 0.5f), U32(c), name);
        const float nameW = ImGui::CalcTextSize(name).x;
        ImGui::PopFont();
        if (role) {
            ImGui::PushFont(g_fonts.regular, g_fonts.base * 0.75f);
            const float rh = ImGui::GetTextLineHeight();
            dl->AddText(ImVec2(p.x + 12 * S() + nameW + 12 * S(), p.y + (rowH - 4 * S() - rh) * 0.5f), U32(col::Accent2), role);
            ImGui::PopFont();
        }
        char v[32];
        fmt(g.value, v, sizeof(v));
        ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.92f);
        const float vw = ImGui::CalcTextSize(v).x;
        const float columnW = ImGui::CalcTextSize("0000.00 MB").x; // fixed, so the bars line up
        const float valueRight = p.x + inner - 30 * S();
        dl->AddText(ImVec2(valueRight - vw, p.y + (rowH - 4 * S() - th) * 0.5f), U32(col::Text), v);
        ImGui::PopFont();
        const float barL = p.x + inner * 0.55f, barR = valueRight - columnW - 18 * S(), barY = p.y + (rowH - 4 * S()) * 0.5f;
        if (barR > barL) {
            dl->AddRectFilled(ImVec2(barL, barY - 3 * S()), ImVec2(barR, barY + 3 * S()), U32(ImVec4(1, 1, 1, 0.06f)), 3 * S());
            GradientBar(dl, ImVec2(barL, barY - 3 * S()), ImVec2(barL + (barR - barL) * std::clamp(g.value / top, 0.02f, 1.0f), barY + 3 * S()),
                role ? col::Accent2 : col::Accent, role ? col::Accent2 : Mix(col::Accent, col::Accent2, 0.4f));
        }
        ImGui::Dummy(ImVec2(inner, rowH));
    }
    ImGui::EndChild();

    ImGui::Dummy(ImVec2(0, 6 * S()));
    if (GhostButton("Close"))
        ui.breakdown = -1;
    ImGui::SameLine(0, 16 * S());
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 10 * S());
    Text(g_fonts.regular, g_fonts.base * 0.8f, col::Dim, "Updates every 2 seconds. Highlighted rows are SteamVR and FragmentsVR.");
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    // Clicking outside the card closes it.
    if (!cardHovered && ImGui::IsMouseClicked(0) && ImGui::IsWindowHovered())
        ui.breakdown = -1;
    ImGui::End();
}

// ---------------------------------------------------------------- pages

void HeroCard(DriverLink& link, float width)
{
    const float h = 150 * S();
    const bool connected = link.StatB("connected"), streaming = link.StatB("streaming");
    BeginCard("hero", width, h);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();

    {
        // Center the three lines (label, name, details) in the card's height.
        const float sp = ImGui::GetStyle().ItemSpacing.y;
        const float block = LineHeightOf(g_fonts.semibold, g_fonts.base * 0.72f) + 2 * S() +
                            LineHeightOf(g_fonts.semibold, g_fonts.base * 2.0f) + 4 * S() +
                            LineHeightOf(g_fonts.regular, g_fonts.base) + 4 * sp;
        ImGui::SetCursorPosY((h - block) * 0.5f);
    }
    Text(g_fonts.semibold, g_fonts.base * 0.72f, col::Dim, connected ? "YOUR HEADSET" : "NO HEADSET YET");
    ImGui::Dummy(ImVec2(0, 2 * S()));
    Text(g_fonts.bold, g_fonts.base * 2.0f, col::Text, connected ? link.Stat("headset").c_str() : "Waiting for your Quest");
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
    {
        // A spiky burst (like the comic-panel stars in the art) in the state's color, with the word inside.
        const ImVec4 bc = streaming ? col::Good : connected ? col::Warn : col::Track;
        const float outerR = std::min(h * 0.46f, 62 * S()), innerR = outerR * 0.71f;
        const ImVec2 c(wp.x + width - outerR - 36 * S(), wp.y + h * 0.5f);
        constexpr int kPoints = 14;
        std::vector<ImVec2> star;
        for (int i = 0; i < kPoints * 2; ++i) {
            const float a = (static_cast<float>(i) / (kPoints * 2)) * 6.2831853f, r = (i & 1) ? innerR : outerR;
            star.emplace_back(c.x + std::cos(a) * r, c.y + std::sin(a) * r);
        }
        for (size_t i = 0; i < star.size(); ++i) // a triangle fan: the star is concave
            dl->AddTriangleFilled(c, star[i], star[(i + 1) % star.size()], U32(bc));
        dl->AddPolyline(star.data(), static_cast<int>(star.size()), U32(col::Ink), ImDrawFlags_Closed, std::max(2.0f, 2.2f * S()));
        const float size = g_fonts.base * 1.2f;
        ImGui::PushFont(g_fonts.bold, size);
        const ImVec2 ws = ImGui::CalcTextSize(word);
        dl->AddText(ImVec2(c.x - ws.x * 0.5f, c.y - ws.y * 0.5f), U32(col::Ink), word);
        ImGui::PopFont();
    }
    EndCard();
}

void ApplyValues(DriverLink& link, Ui& ui, const std::vector<std::pair<const char*, float>>& values, std::string what); // below

// Looks at the live stats for common problems and says, in plain words, what's going on.
std::vector<std::pair<std::string, Issue>> DetectIssues(DriverLink& link, Ui& ui)
{
    std::vector<std::pair<std::string, Issue>> out;
    char t[160], d[512];
    auto add = [&](const char* key, const ImVec4& c, int action = 0) { out.push_back({ key, Issue{ t, d, c, action } }); };
    const SystemSnapshot& sys = ui.system();

    if (!link.StatB("connected")) {
        snprintf(t, sizeof(t), "Headset not connected");
        snprintf(d, sizeof(d), "Open FragmentsVR on the Quest, on the same network as this PC. If it keeps searching, check that "
                               "Windows Firewall allows SteamVR (vrserver.exe) on private networks.");
        add("0connect", col::Warn);
        return out;
    }
    if (!link.StatB("streaming"))
        return out; // just connected: the stream is starting

    const float renderFps = link.StatF("renderFps"), wait = link.StatF("frameWaitMs");
    const bool gpuFull = sys.valid && sys.gpu >= 90;
    if (wait > 4.0f) {
        snprintf(t, sizeof(t), "Frames wait %.0f ms on the GPU before streaming", wait);
        if (link.Stat("gpuPriority") == "unchanged")
            snprintf(d, sizeof(d), "Windows didn't give FragmentsVR high GPU priority, so each frame queues behind the game's "
                                   "next one and the game gets slowed down. Restarting SteamVR usually fixes this.");
        else
            snprintf(d, sizeof(d), "The GPU is too busy to pick up each frame on time. Lower the game's graphics settings or "
                                   "SteamVR's resolution (SteamVR settings, Video).");
        add("1wait", wait > 8.0f ? col::Bad : col::Warn, 4);
    }
    if (renderFps > 1.0f && renderFps < 85.0f && wait <= 4.0f) {
        snprintf(t, sizeof(t), "The game runs at %.0f of 90 fps", renderFps);
        if (gpuFull)
            snprintf(d, sizeof(d), "Your GPU is maxed out (%.0f%%). Lower the game's graphics settings or SteamVR's resolution "
                                   "(SteamVR settings, Video).", sys.gpu);
        else
            snprintf(d, sizeof(d), "The GPU has room, so the game itself is slow, usually its CPU work: busy worlds and many "
                                   "avatars. In VRChat, hiding or limiting avatars helps most.");
        add("2fps", renderFps < 60.0f ? col::Bad : col::Warn, gpuFull ? 4 : 0);
    }

    const float lost = link.StatF("videoLostRecent");
    if (lost > 0) {
        const float mhz = link.StatF("wifiMhz"), rssi = link.StatF("wifiRssi");
        snprintf(t, sizeof(t), "Wi-Fi lost %.0f video frame%s recently", lost, lost == 1 ? "" : "s");
        if (mhz > 0 && mhz < 3000)
            snprintf(d, sizeof(d), "The headset is on 2.4 GHz, which is slow and crowded. Connect it to your router's 5 or 6 GHz network.");
        else if (rssi < 0 && rssi <= -67)
            snprintf(d, sizeof(d), "The headset's signal is weak (%.0f dBm). Being closer to the router, with nothing in between, helps most.", rssi);
        else if (!link.StatB("autoBitrate"))
            snprintf(d, sizeof(d), "Each lost frame shows as a hiccup. Auto bitrate eases off while the Wi-Fi is struggling.");
        else
            snprintf(d, sizeof(d), "Auto bitrate is easing off. If it keeps happening, other Wi-Fi traffic may be getting in the "
                                   "way: try the connection test for a bitrate that holds up.");
        add("3lost", lost > 20 ? col::Bad : col::Warn, link.StatB("autoBitrate") ? 1 : 2);
    }

    const float enc = link.StatF("encodeMs");
    if (enc >= 10.0f || link.StatF("framesSkipped") > 4) {
        snprintf(t, sizeof(t), "The encoder is at its limit (%.1f ms a frame)", enc);
        snprintf(d, sizeof(d), "At 90 Hz each frame has 11 ms. Lower Encoder quality or Foveation center detail on the Picture page.");
        add("4encode", col::Warn);
    }
    if (link.StatF("sendErrors") > 0) {
        snprintf(t, sizeof(t), "Network send errors");
        snprintf(d, sizeof(d), "This PC couldn't send some video. Check its network connection: a wired connection to the router works best.");
        add("5send", col::Warn);
    }
    if (sys.valid && sys.vramTotalMb > 0 && sys.vramUsedMb / sys.vramTotalMb > 0.93f) {
        snprintf(t, sizeof(t), "VRAM is almost full (%.1f of %.0f GB)", sys.vramUsedMb / 1024.0f, std::round(sys.vramTotalMb / 1024.0f));
        snprintf(d, sizeof(d), "When it fills up, textures spill into slower memory and games stutter. Close what you don't need.");
        add("6vram", col::Warn, 3);
    }
    if (sys.valid && sys.ramTotalMb > 0 && sys.ramUsedMb / sys.ramTotalMb > 0.92f) {
        snprintf(t, sizeof(t), "RAM is almost full (%.1f of %.0f GB)", sys.ramUsedMb / 1024.0f, sys.ramTotalMb / 1024.0f);
        snprintf(d, sizeof(d), "Windows starts swapping to disk, which causes long hitches. Close programs you don't need.");
        add("7ram", col::Warn);
    }
    const float battery = link.StatF("headsetBattery");
    if (!link.Stat("headsetBattery").empty() && battery >= 0 && battery < 20 && !link.StatB("headsetCharging")) {
        snprintf(t, sizeof(t), "Headset battery at %.0f%%", battery);
        snprintf(d, sizeof(d), "Plug it in soon. A long USB-C cable lets you keep playing while it charges.");
        add("8battery", battery < 10 ? col::Bad : col::Warn);
    }
    return out;
}

void UpdateIssues(DriverLink& link, Ui& ui)
{
    const double now = ImGui::GetTime();
    for (auto& [key, issue] : DetectIssues(link, ui))
        ui.issues[key] = { issue, now };
    for (auto it = ui.issues.begin(); it != ui.issues.end();)
        it = now - it->second.second > 10.0 ? ui.issues.erase(it) : std::next(it); // cleared 10 s ago
}

void TroubleshootCard(DriverLink& link, Ui& ui, float width)
{
    const double now = ImGui::GetTime();
    BeginCard("trouble", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    CardLabel("TROUBLESHOOTING");
    ImDrawList* dl = ImGui::GetWindowDrawList();
    auto dot = [&](const ImVec4& c) {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        dl->AddCircleFilled(ImVec2(p.x + 6 * S(), p.y + ImGui::GetTextLineHeight() * 0.55f), 5 * S(), U32(c));
        ImGui::Dummy(ImVec2(20 * S(), 0));
        ImGui::SameLine(0, 0);
    };
    if (ui.issues.empty()) {
        dot(col::Good);
        Text(g_fonts.semibold, g_fonts.base, col::Good, "Everything looks healthy");
        ImGui::SameLine(0, 12 * S());
        Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim, "Problems with the stream, Wi-Fi or your PC show up here.");
    }
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
    bool first = true;
    for (auto& [key, entry] : ui.issues) {
        const Issue& is = entry.first;
        const bool current = now - entry.second < 3.0;
        if (!first)
            ImGui::Dummy(ImVec2(0, 8 * S()));
        first = false;
        dot(current ? is.color : col::Line);
        Text(g_fonts.semibold, g_fonts.base, current ? col::Text : col::Dim, current ? is.title.c_str() : (is.title + "  (cleared)").c_str());
        ImGui::Indent(20 * S());
        Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim, is.detail.c_str());
        ImGui::Dummy(ImVec2(0, 2 * S()));
        const char* label = is.action == 1 ? "Run the connection test" : is.action == 2 ? "Turn on auto bitrate"
                          : is.action == 3 ? "Show what's using VRAM" : is.action == 4 ? "Show what's using the GPU" : nullptr;
        if (label && current) {
            ImGui::PushID(key.c_str());
            if (GhostButton(label)) {
                if (is.action == 1) {
                    link.Command("tune start");
                    ui.tuneApplied = static_cast<int>(link.StatF("tuneRun"));
                } else if (is.action == 2) {
                    ApplyValues(link, ui, { { "autoBitrate", 1.0f } }, "Turned on auto bitrate");
                } else {
                    ui.breakdown = is.action == 3 ? 3 : 2;
                }
            }
            ImGui::PopID();
        }
        ImGui::Unindent(20 * S());
    }
    ImGui::PopTextWrapPos();
    EndCard();
}

// Update check (updater.cpp): a card when a newer release is out, and a small status row at the bottom of Overview.
Updater g_updater;
Store g_store;
bool g_updaterStarted = false;

void OpenInBrowser(const std::string& url)
{
    // Only GitHub's own pages (or whatever the test override points at).
    if (url.rfind("https://github.com/", 0) != 0 && !std::getenv("FVR_UPDATE_API"))
        return;
    ShellExecuteW(nullptr, L"open", std::wstring(url.begin(), url.end()).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void UpdateCard(float width)
{
    const Updater::Snapshot s = g_updater.Get();
    const bool newer = !s.latest.empty() && Updater::IsNewer(s.latest, Updater::Version());
    const bool show = s.state == Updater::State::Available || s.state == Updater::State::Downloading ||
                      s.state == Updater::State::Ready || (s.state == Updater::State::Failed && newer);
    if (!show)
        return;
    BeginCard("update", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    CardLabel("UPDATE AVAILABLE", col::Accent);
    char title[160];
    snprintf(title, sizeof title, "FragmentsVR %s is out  (you have %s)", s.latest.c_str(), Updater::Version());
    Text(g_fonts.semibold, g_fonts.base * 1.1f, col::Text, title);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
    if (!s.notes.empty() && s.state == Updater::State::Available) {
        std::string notes = s.notes.size() > 360 ? s.notes.substr(0, 360) + "..." : s.notes;
        Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim, notes.c_str());
    }
    ImGui::Dummy(ImVec2(0, 6 * S()));
    if (s.state == Updater::State::Downloading) {
        char t[64];
        snprintf(t, sizeof t, "Downloading and checking the installer...  %d%%", (int)(s.progress * 100));
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Text, t);
    } else if (s.state == Updater::State::Ready) {
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Text,
            "Downloaded and checked. The installer opens on your PC: take the headset off, close SteamVR when it asks, "
            "and plug the headset in with its cable if you want the Quest app updated too (you can skip that).");
        ImGui::Dummy(ImVec2(0, 6 * S()));
        if (GhostButton("Open the installer"))
            g_updater.LaunchInstaller();
    } else if (s.state == Updater::State::Failed) {
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Bad, s.error.c_str());
        ImGui::Dummy(ImVec2(0, 6 * S()));
        if (GhostButton("Try again"))
            g_updater.CheckNow();
    } else {
        if (GhostButton("Update now"))
            g_updater.Download();
        ImGui::SameLine(0, 10 * S());
        if (!s.pageUrl.empty() && GhostButton("Release notes"))
            OpenInBrowser(s.pageUrl);
    }
    ImGui::PopTextWrapPos();
    EndCard();
    ImGui::Dummy(ImVec2(0, 4 * S()));
}

void UpdateRow(float width)
{
    const Updater::Snapshot s = g_updater.Get();
    BeginCard("updaterow", width);
    CardLabel("UPDATES");
    std::string status = std::string("FragmentsVR ") + Updater::Version();
    ImVec4 color = col::Dim;
    switch (s.state) {
    case Updater::State::Checking: status += "  \xc2\xb7  checking..."; break;
    case Updater::State::UpToDate: status += "  \xc2\xb7  up to date"; color = col::Good; break;
    case Updater::State::Available: case Updater::State::Downloading: case Updater::State::Ready:
        status += "  \xc2\xb7  " + s.latest + " is available"; color = col::Accent; break;
    case Updater::State::Failed: status += "  \xc2\xb7  " + s.error; color = col::Warn; break;
    default: break;
    }
    Text(g_fonts.regular, g_fonts.base * 0.9f, color, status.c_str());
    ImGui::Dummy(ImVec2(0, 4 * S()));
    if (GhostButton("Check for updates"))
        g_updater.CheckNow();
    const float buttonH = ImGui::GetItemRectSize().y;
    ImGui::SameLine(0, 24 * S());
    bool on = g_updater.AutoCheck();
    if (LabeledSwitch("##autoupdate", &on, "Check automatically", buttonH))
        g_updater.SetAutoCheck(on);
    if (ImGui::IsItemHovered())
        Hint("Asks GitHub once a day for a newer release. Nothing is installed without your click.");
    EndCard();
}

// Body tracking: a small 3D skeleton you can turn by dragging, built from the headset, the
// controllers and any trackers. Joints SteamVR doesn't report are estimated and drawn grey.
void DrawBodyCard(Ui& ui, float width)
{
    const float k = S();
    Ui::BodyView& b = ui.body;
    ImGui::PushID("body");
    {
        const float y = ImGui::GetCursorPosY();
        Text(g_fonts.bold, g_fonts.base * 1.2f, col::Text, "Body tracking");
        ImGui::SameLine(0, 14 * k);
        ImGui::SetCursorPosY(y + 4 * k);
        char sub[64];
        snprintf(sub, sizeof(sub), b.trackers.empty() ? "No trackers" : "%d tracker%s", static_cast<int>(b.trackers.size()),
            b.trackers.size() == 1 ? "" : "s");
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim, sub);
    }
    ImGui::Dummy(ImVec2(0, 2 * k));
    const float viewH = 340 * k, listW = std::min(width * 0.34f, 400.0f * k), viewW = width - listW - 24 * k;
    // view presets
    {
        struct P { const char* n; float yaw, pitch; };
        const P presets[] = { { "Back", 0, 8 }, { "Side", 90, 8 }, { "Front", 180, 8 }, { "Top", 0, 80 } };
        for (const P& p : presets) {
            if (GhostButton(p.n, ImVec2(14, 5))) {
                ui.viewYaw = p.yaw;
                ui.viewPitch = p.pitch;
                ui.viewAuto = false;
            }
            ImGui::SameLine(0, 8 * k);
        }
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 2 * k);
        bool a = ui.viewAuto;
        if (Switch("##auto", &a))
            ui.viewAuto = a;
        ImGui::SameLine(0, 10 * k);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 3 * k);
        Text(g_fonts.regular, g_fonts.base * 0.88f, col::Dim, "Auto-turn");
    }
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##view", ImVec2(viewW, viewH));
    if (ImGui::IsItemActive()) {
        const ImVec2 d = ImGui::GetIO().MouseDelta;
        ui.viewYaw += d.x * 0.5f;
        ui.viewPitch = std::clamp(ui.viewPitch + d.y * 0.4f, -80.0f, 80.0f);
        ui.viewAuto = false;
    } else if (ui.viewAuto) {
        ui.viewYaw += ImGui::GetIO().DeltaTime * 22.0f;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(p0, ImVec2(p0.x + viewW, p0.y + viewH), true);
    const ImVec2 c(p0.x + viewW * 0.5f, p0.y + viewH * 0.44f);
    const float scale = viewH * 0.46f; // pixels per metre
    const float ya = ui.viewYaw * 3.14159265f / 180.0f, pa = ui.viewPitch * 3.14159265f / 180.0f;
    const float yawH = std::atan2(b.headFwd[0], -b.headFwd[1]);
    // Body-local coordinates: x to your right, y up, z backward (so forward is -z), origin on the floor under the head.
    struct Pt { ImVec2 s; float depth, persp; };
    auto proj = [&](const float* p) {
        const float x = p[0], y = p[1] - 0.9f, z = p[2];
        const float xr = x * std::cos(ya) + z * std::sin(ya), zr = -x * std::sin(ya) + z * std::cos(ya);
        const float yr = y * std::cos(pa) - zr * std::sin(pa), z2 = y * std::sin(pa) + zr * std::cos(pa);
        const float s = 5.2f / (5.2f + z2); // a little perspective, like the mock
        return Pt{ ImVec2(c.x + xr * s * scale, c.y - yr * s * scale), z2, s };
    };
    auto toLocal = [&](const float* w, float* o) {
        const float x = w[0] - b.head[0], z = w[2] - b.head[2];
        o[0] = x * std::cos(yawH) + z * std::sin(yawH);
        o[1] = w[1];
        o[2] = -x * std::sin(yawH) + z * std::cos(yawH);
    };
    // floor ring + front arrow
    {
        ImVec2 ring[40];
        for (int i = 0; i < 40; ++i) {
            const float t = i / 40.0f * 6.2831853f, q[3] = { std::cos(t) * 0.5f, 0, std::sin(t) * 0.5f };
            ring[i] = proj(q).s;
        }
        dl->AddPolyline(ring, 40, U32(ImVec4(0.227f, 0.204f, 0.322f, 1)), ImDrawFlags_Closed, 2.0f * k);
        const float o[3] = { 0, 0, 0 }, f[3] = { 0, 0, -0.5f };
        const Pt a = proj(o), fp = proj(f);
        dl->AddLine(a.s, fp.s, U32(col::Accent, 0.8f), 3.0f * k);
        dl->AddCircleFilled(fp.s, 6 * k, U32(col::Accent));
        dl->AddText(g_fonts.bold, g_fonts.base * 0.72f, ImVec2(fp.s.x + 10 * k, fp.s.y - 2 * k), U32(col::Accent), "Front");
    }
    // The mock's pose in metres (side, up, back), scaled to your height; real positions override it.
    enum { Head, Neck, SL, SR, EL, ER, HL, HR, Chest, Pelvis, PL, PR, KL, KR, FL, FR, JN };
    const float def[JN][3] = { { 0, 1.68f, -0.02f }, { 0, 1.50f, 0 }, { -0.19f, 1.46f, 0 }, { 0.19f, 1.46f, 0 }, { -0.26f, 1.18f, -0.06f },
        { 0.26f, 1.18f, -0.06f }, { -0.27f, 0.92f, -0.18f }, { 0.27f, 0.92f, -0.18f }, { 0, 1.26f, -0.03f }, { 0, 0.96f, 0 },
        { -0.09f, 0.92f, 0 }, { 0.09f, 0.92f, 0 }, { -0.10f, 0.52f, -0.07f }, { 0.10f, 0.52f, -0.07f }, { -0.11f, 0.06f, 0.04f },
        { 0.11f, 0.06f, -0.12f } };
    const float hs = std::max(b.head[1], 1.2f) / 1.68f;
    float J[JN][3];
    bool real[JN] = {};
    for (int i = 0; i < JN; ++i)
        for (int a = 0; a < 3; ++a)
            J[i][a] = def[i][a] * (a == 2 ? 1.0f : hs);
    J[Head][1] = std::max(b.head[1], 1.2f);
    real[Head] = true;
    auto find = [&](int role) -> const Ui::BodyView::Tracker* {
        for (const auto& t : b.trackers)
            if (t.role == role)
                return &t;
        return nullptr;
    };
    const auto* hipT = find(0);
    const auto* lfT = find(1);
    const auto* rfT = find(2);
    auto setReal = [&](int j, const float* w) {
        toLocal(w, J[j]);
        real[j] = true;
    };
    if (hipT) {
        setReal(Pelvis, hipT->p);
        for (int s2 : { PL, PR })
            J[s2][1] = J[Pelvis][1];
        J[PL][0] = J[Pelvis][0] - 0.09f, J[PR][0] = J[Pelvis][0] + 0.09f;
        for (int a = 0; a < 3; a += 2) // chest between neck and pelvis
            J[Chest][a] = J[Neck][a] + (J[Pelvis][a] - J[Neck][a]) * 0.44f;
        J[Chest][1] = J[Neck][1] + (J[Pelvis][1] - J[Neck][1]) * 0.44f;
    }
    if (lfT)
        setReal(FL, lfT->p);
    if (rfT)
        setReal(FR, rfT->p);
    for (int h2 = 0; h2 < 2; ++h2)
        if (b.hand[h2])
            setReal(h2 ? HR : HL, b.handPos[h2]);
    // knees sit halfway between hip and foot, nudged forward; elbows halfway between shoulder and hand
    for (int s2 = 0; s2 < 2; ++s2) {
        const int pl = s2 ? PR : PL, kn = s2 ? KR : KL, ft = s2 ? FR : FL;
        for (int a = 0; a < 3; ++a)
            J[kn][a] = (J[pl][a] + J[ft][a]) * 0.5f;
        J[kn][2] -= 0.07f;
        const int sh = s2 ? SR : SL, el = s2 ? ER : EL, hd = s2 ? HR : HL;
        for (int a = 0; a < 3; ++a)
            J[el][a] = (J[sh][a] + J[hd][a]) * 0.5f;
        J[el][1] -= 0.04f;
        J[el][2] += 0.05f;
        J[el][0] += (s2 ? 0.05f : -0.05f);
    }
    const ImVec4 estC(0.42f, 0.40f, 0.56f, 1);
    static const int bones[][2] = { { Head, Neck }, { Neck, SL }, { Neck, SR }, { SL, EL }, { SR, ER }, { EL, HL }, { ER, HR }, { Neck, Chest },
        { Chest, Pelvis }, { Pelvis, PL }, { Pelvis, PR }, { PL, KL }, { PR, KR }, { KL, FL }, { KR, FR } };
    Pt P[JN];
    for (int i = 0; i < JN; ++i)
        P[i] = proj(J[i]);
    for (const auto& bn : bones) {
        const Pt &a = P[bn[0]], &e = P[bn[1]];
        const float fade = std::clamp(1.0f - (a.depth + e.depth) / 4.4f, 0.4f, 1.0f);
        dl->AddLine(a.s, e.s, U32(estC, fade), 5.0f * k * (a.persp + e.persp) * 0.5f);
    }
    for (int i : { Neck, SL, SR, EL, ER, Chest, PL, PR, KL, KR }) {
        const float fade = std::clamp(1.0f - P[i].depth / 2.2f, 0.45f, 1.0f);
        dl->AddCircleFilled(P[i].s, 6 * k * P[i].persp, U32(estC, fade));
    }
    // headset: dark disc, pale rim, a visor bar
    {
        const Pt& h = P[Head];
        const float r = 24 * k * h.persp;
        dl->AddCircleFilled(h.s, r, U32(col::Bg));
        dl->AddCircle(h.s, r, U32(ImVec4(0.847f, 0.859f, 0.941f, 1)), 32, 4 * k * h.persp);
        dl->AddRectFilled(ImVec2(h.s.x - r * 0.75f, h.s.y - r * 0.25f), ImVec2(h.s.x + r * 0.75f, h.s.y + r * 0.33f),
            U32(ImVec4(0.847f, 0.859f, 0.941f, 1)), r * 0.3f);
    }
    // controllers (pink with L / R)
    for (int i = 0; i < 2; ++i) {
        const Pt& h = P[i ? HR : HL];
        const float r = 14 * k * h.persp;
        dl->AddCircleFilled(h.s, r, U32(b.hand[i] ? col::Accent : estC));
        dl->AddCircle(h.s, r, U32(ImVec4(0.07f, 0.024f, 0.043f, 1)), 24, 2 * k);
        ImGui::PushFont(g_fonts.bold, g_fonts.base * 0.62f);
        const ImVec2 ts = ImGui::CalcTextSize(i ? "R" : "L");
        ImGui::PopFont();
        dl->AddText(g_fonts.bold, g_fonts.base * 0.62f, ImVec2(h.s.x - ts.x * 0.5f, h.s.y - ts.y * 0.5f), U32(ImVec4(0.07f, 0.024f, 0.043f, 1)), i ? "R" : "L");
    }
    // trackers: dark rounded squares with a coloured outline and a centre dot; selected = pale ring
    auto drawTracker = [&](int idx, int joint) {
        const auto& t = b.trackers[idx];
        const Pt& q = P[joint];
        const bool low = t.battery >= 0 && t.battery < 0.2f;
        const ImVec4 tc = low ? col::Warn : col::Good;
        const float r = 13 * k * q.persp;
        if (idx == ui.selTracker)
            dl->AddCircle(q.s, r * 1.9f, U32(col::Text), 32, 3 * k);
        dl->AddRectFilled(ImVec2(q.s.x - r, q.s.y - r), ImVec2(q.s.x + r, q.s.y + r), U32(col::Bg), 8 * k);
        dl->AddRect(ImVec2(q.s.x - r, q.s.y - r), ImVec2(q.s.x + r, q.s.y + r), U32(tc), 8 * k, 0, 5 * k * q.persp);
        dl->AddCircleFilled(q.s, 4 * k, U32(tc));
    };
    for (size_t i = 0; i < b.trackers.size(); ++i) {
        const int role = b.trackers[i].role;
        if (role >= 0 && role <= 2)
            drawTracker(static_cast<int>(i), role == 0 ? Pelvis : role == 1 ? FL : FR);
    }
    dl->PopClipRect();
    // legend
    {
        float lx = p0.x + 4 * k;
        const float ly = p0.y + viewH - 4 * k - g_fonts.base * 0.7f;
        auto key = [&](const ImVec4& cl, const char* text, bool square) {
            if (square)
                dl->AddRectFilled(ImVec2(lx, ly + 3 * k), ImVec2(lx + 10 * k, ly + 13 * k), U32(cl), 2 * k);
            else
                dl->AddCircleFilled(ImVec2(lx + 5 * k, ly + 8 * k), 5 * k, U32(cl));
            dl->AddText(g_fonts.regular, g_fonts.base * 0.7f, ImVec2(lx + 16 * k, ly), U32(col::Dim), text);
            ImGui::PushFont(g_fonts.regular, g_fonts.base * 0.7f);
            lx += 16 * k + ImGui::CalcTextSize(text).x + 16 * k;
            ImGui::PopFont();
        };
        key(ImVec4(0.847f, 0.859f, 0.941f, 1), "Headset", false);
        key(col::Accent, "Controllers", false);
        key(col::Good, "Trackers", true);
        key(col::Warn, "Low battery", true);
        key(ImVec4(0.42f, 0.40f, 0.56f, 1), "Estimated", false);
    }
    // tracker list
    ImGui::SetCursorScreenPos(ImVec2(p0.x + viewW + 24 * k, p0.y));
    ImGui::BeginChild("##trk", ImVec2(listW, viewH), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    if (b.trackers.empty()) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + listW);
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim,
            "No trackers found. Turn on hip or foot trackers in SteamVR and they show up here, so the body above follows you.");
        ImGui::PopTextWrapPos();
    }
    static const char* roleName[] = { "Hip", "Left foot", "Right foot", "Tracker" };
    for (size_t i = 0; i < b.trackers.size(); ++i) {
        const auto& t = b.trackers[i];
        ImGui::PushID(static_cast<int>(i));
        const ImVec2 rp = ImGui::GetCursorScreenPos();
        const float rh = 54 * k;
        if (ImGui::InvisibleButton("##t", ImVec2(listW, rh)))
            ui.selTracker = ui.selTracker == static_cast<int>(i) ? -1 : static_cast<int>(i);
        const bool sel = ui.selTracker == static_cast<int>(i);
        if (sel || ImGui::IsItemHovered())
            dl->AddRectFilled(rp, ImVec2(rp.x + listW, rp.y + rh), U32(ImVec4(1, 1, 1, sel ? 0.10f : 0.05f)), 10 * k);
        const bool low = t.battery >= 0 && t.battery < 0.2f;
        dl->AddRectFilled(ImVec2(rp.x + 10 * k, rp.y + rh * 0.5f - 7 * k), ImVec2(rp.x + 24 * k, rp.y + rh * 0.5f + 7 * k),
            U32(low ? col::Warn : col::Good), 3 * k);
        dl->AddText(g_fonts.semibold, g_fonts.base * 0.95f, ImVec2(rp.x + 36 * k, rp.y + 6 * k), U32(col::Text), roleName[std::clamp(t.role, 0, 3)]);
        {
            const char* st = low ? "Low battery" : sel ? "Ringed in the figure" : "Tap to find it";
            dl->AddText(g_fonts.regular, g_fonts.base * 0.75f, ImVec2(rp.x + 36 * k + 150 * k, rp.y + 10 * k), U32(low ? col::Warn : col::Dim), st);
        }
        if (t.battery >= 0) {
            const float bx = rp.x + 36 * k, by = rp.y + 34 * k, bw = listW - 100 * k;
            dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw, by + 8 * k), U32(col::Track), 4 * k);
            dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw * std::clamp(t.battery, 0.0f, 1.0f), by + 8 * k), U32(low ? col::Warn : col::Good), 4 * k);
            char pc[16];
            snprintf(pc, sizeof(pc), "%.0f%%", t.battery * 100);
            dl->AddText(g_fonts.semibold, g_fonts.base * 0.8f, ImVec2(bx + bw + 10 * k, by - 6 * k), U32(low ? col::Warn : col::Dim), pc);
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + viewH));
    ImGui::Dummy(ImVec2(0, 6 * k));
    Text(g_fonts.regular, g_fonts.base * 0.82f, col::Dim, "Drag to turn the view. Grey joints are estimated from your headset and controllers.");
    ImGui::PopID();
}

void DrawOverview(DriverLink& link, Ui& ui, float width)
{
    const float gap = 16 * S();
    const float cardW = (width - gap * 2) / 3;
    char v[64];
    UpdateIssues(link, ui);
    HeroCard(link, width);
    ImGui::Dummy(ImVec2(0, 4 * S()));
    UpdateCard(width);
    if (!ui.issues.empty()) { // problems go where they're seen first
        TroubleshootCard(link, ui, width);
        ImGui::Dummy(ImVec2(0, 4 * S()));
    }

    const bool streaming = link.StatB("streaming");
    const float fps = link.StatF("sendFps");
    snprintf(v, sizeof(v), "%.0f", streaming ? fps : 0.0f);
    StatCard("fps", "FRAME RATE", v, "fps", !streaming ? col::Line : fps >= 85 ? col::Good : fps >= 60 ? col::Warn : col::Bad, cardW,
        &ui.history["sendFps"]);
    ImGui::SameLine(0, gap);
    snprintf(v, sizeof(v), "%.0f", streaming ? link.StatF("mbps") : 0.0f);
    const bool autoLowered = link.StatB("autoBitrate") && link.StatF("bitrateTargetMbps") > 0 &&
                             link.StatF("bitrateTargetMbps") + 0.5f < link.StatF("bitrateMaxMbps");
    char rateLabel[48];
    snprintf(rateLabel, sizeof(rateLabel), autoLowered ? "BITRATE  \xc2\xb7  AUTO %.0f" : "BITRATE", link.StatF("bitrateTargetMbps"));
    StatCard("mbps", rateLabel, v, "Mbps", streaming ? (autoLowered ? col::Warn : col::Accent) : col::Line, cardW, &ui.history["mbps"]);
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
    if (HasFaceEyes(link)) {
        ImGui::SameLine(0, gap);
        DualCard("face", "FACE & EYES", "Eyes", link.StatB("eyes"), "Face", link.StatB("face"), "tracking", "off", cardW);
    }

    ImGui::Dummy(ImVec2(0, 8 * S()));
    if (GhostButton("Open VR View")) {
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
    if (ImGui::IsItemHovered())
        Hint("A desktop window showing what you see, for recording or for people watching.");
    // CPU / RAM / GPU / VRAM chips, right-aligned on the same row. Click one for what it's made of.
    if (ui.system().valid) {
        const SystemSnapshot& sys = ui.system();
        const ImVec2 bMin = ImGui::GetItemRectMin(), bMax = ImGui::GetItemRectMax();
        const float rightX = ImGui::GetWindowPos().x + ImGui::GetCursorStartPos().x + width;
        char vals[4][32];
        snprintf(vals[0], 32, sys.cpu >= 0 ? "%.0f%%" : "...", sys.cpu);
        snprintf(vals[1], 32, "%.1f / %.0f GB", sys.ramUsedMb / 1024.0f, sys.ramTotalMb / 1024.0f);
        snprintf(vals[2], 32, sys.gpu >= 0 ? "%.0f%%" : "...", sys.gpu);
        snprintf(vals[3], 32, "%.1f / %.0f GB", sys.vramUsedMb / 1024.0f, std::round(sys.vramTotalMb / 1024.0f));
        const float fill[4] = { sys.cpu / 100.0f, sys.ramTotalMb > 0 ? sys.ramUsedMb / sys.ramTotalMb : 0,
            sys.gpu / 100.0f, sys.vramTotalMb > 0 ? sys.vramUsedMb / sys.vramTotalMb : 0 };
        const char* labels[4] = { "CPU", "RAM", "GPU", "VRAM" };
        const float gap = 10 * S(), h = bMax.y - bMin.y;
        float widths[4], total = 0;
        for (int i = 0; i < 4; ++i) {
            ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.85f);
            widths[i] = ImGui::CalcTextSize(vals[i]).x;
            ImGui::PopFont();
            ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.68f);
            widths[i] += ImGui::CalcTextSize(labels[i]).x + 3 * 12 * S();
            ImGui::PopFont();
            total += widths[i] + (i ? gap : 0);
        }
        float x = rightX - total;
        for (int i = 0; i < 4; ++i) {
            ImGui::SetCursorScreenPos(ImVec2(x, bMin.y));
            if (ResourceChip(labels[i], vals[i], std::clamp(fill[i], 0.0f, 1.0f), ImVec2(widths[i], h)))
                ui.breakdown = i;
            x += widths[i] + gap;
        }
    }

    ImGui::Dummy(ImVec2(0, 16 * S()));
    DrawBodyCard(ui, width);
    if (ui.issues.empty()) {
        ImGui::Dummy(ImVec2(0, 8 * S()));
        TroubleshootCard(link, ui, width);
    }
    ImGui::Dummy(ImVec2(0, 8 * S()));
    UpdateRow(width);
}

// A round outlined -/+ button for the slider rows. Returns true when pressed.
bool StepButton(const char* id, bool plus)
{
    const float d = 38 * S();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(d, d));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 c(p.x + d * 0.5f, p.y + d * 0.5f);
    if (hovered)
        dl->AddCircleFilled(c, d * 0.5f, U32(ImVec4(1, 1, 1, 0.08f)), 32);
    dl->AddCircle(c, d * 0.5f - 1, U32(col::Pale), 32, std::max(1.5f, 1.5f * S()));
    const float a = d * 0.2f, th = std::max(2.0f, 2.2f * S());
    dl->AddLine(ImVec2(c.x - a, c.y), ImVec2(c.x + a, c.y), U32(col::Text), th);
    if (plus)
        dl->AddLine(ImVec2(c.x, c.y - a), ImVec2(c.x, c.y + a), U32(col::Text), th);
    return clicked;
}

// One setting as a flat row: name, restart tag, Reset and the help text on the left; the control
// (switch, segments, or value + slider with -/+) on the right, vertically centered on the row.
void DrawSettingCard(DriverLink& link, Ui& ui, SettingRow& r, float width)
{
    const float before = r.value; // for Undo
    ImGui::PushID(r.key.c_str());
    BeginCard("card", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    const float left = ImGui::GetCursorPosX();
    const float right = left + inner; // local x of the row's right content edge
    const float ctrlW = std::min(inner * 0.42f, 340.0f * S());
    const float textW = inner - ctrlW - 36 * S();
    const float rowTop = ImGui::GetCursorPosY();
    const float minRow = 56 * S();
    bool changed = false, stepped = false;

    // ---- left: title (+ tag + reset) and help
    Text(g_fonts.semibold, g_fonts.base * 1.05f, col::Text, r.label.c_str());
    if (!r.live) {
        ImGui::SameLine(0, 12 * S());
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 1 * S());
        Tag("RESTART STEAMVR", col::Accent2);
    }
    // Differences too small to see (a laser drag landing at 1.003) don't count as changed.
    const bool modified = std::fabs(r.value - r.defaultValue) > std::max(1e-4f, (r.max - r.min) * 0.004f);
    if (modified) {
        ImGui::SameLine(0, 10 * S());
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 3 * S());
        if (ResetButton("##reset")) {
            r.value = r.defaultValue;
            link.Set(r);
            ui.Changed("Reset " + r.label, { { r.key, before } });
        }
    }
    if (!r.description.empty()) {
        ImGui::PushTextWrapPos(left + textW);
        Text(g_fonts.regular, g_fonts.base * 0.88f, col::Dim, r.description.c_str());
        ImGui::PopTextWrapPos();
    }
    const float leftBottom = ImGui::GetCursorPosY();
    const float rowH = std::max(leftBottom - rowTop - ImGui::GetStyle().ItemSpacing.y, minRow);

    // ---- right: the control
    if (r.kind == "choice") {
        std::vector<std::string> options;
        std::stringstream ss(r.unit);
        for (std::string o; std::getline(ss, o, '/');)
            options.push_back(o);
        const float segH = LineHeightOf(g_fonts.semibold, g_fonts.base * 0.9f) + 16 * S();
        ImGui::SetCursorPos(ImVec2(left, rowTop + (rowH - segH) * 0.5f + 6 * S())); // Segmented lifts itself by 6
        if (Segmented(options, &r.value, right))
            changed = true;
    } else if (r.kind == "bool") {
        ImGui::SetCursorPos(ImVec2(right - 50 * S() - 4 * S(), CenteredY(rowTop, rowH, 28 * S())));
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
        const float valueH = LineHeightOf(g_fonts.bold, g_fonts.base * 1.0f);
        const float sliderH = 38 * S();
        const float ctrlH = valueH + 4 * S() + sliderH;
        const float cx = right - ctrlW - 4 * S(), cy = rowTop + (rowH - ctrlH) * 0.5f;
        ImGui::SetCursorPos(ImVec2(cx, cy));
        Text(g_fonts.bold, g_fonts.base * 1.0f, col::Good, shown.c_str());
        // -  slider  +
        const float btn = 38 * S(), gap = 8 * S();
        ImGui::SetCursorPos(ImVec2(cx, cy + valueH + 4 * S()));
        const float span = r.max - r.min;
        const float stepAmt = r.kind == "int" ? (span > 100 ? 5.0f : 1.0f) : span / 40.0f;
        if (StepButton("##minus", false)) {
            r.value = std::max(r.min, r.value - stepAmt);
            stepped = true;
        }
        ImGui::SameLine(0, gap);
        const float sliderW = ctrlW - btn * 2 - gap * 2;
        ImGui::SetNextItemWidth(sliderW);
        // The real slider is invisible; we draw the track, the pink fill and the thumb over it.
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_SliderGrab, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12 * S(), (sliderH - ImGui::GetFontSize()) * 0.5f));
        if (r.kind == "int") {
            int iv = static_cast<int>(r.value);
            if (ImGui::SliderInt("##v", &iv, static_cast<int>(r.min), static_cast<int>(r.max), "")) {
                r.value = static_cast<float>(iv);
                changed = true;
            }
        } else if (ImGui::SliderFloat("##v", &r.value, r.min, r.max, "")) {
            changed = true;
        }
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(5);
        const bool sliderActivated = ImGui::IsItemActivated(), sliderActive = ImGui::IsItemActive(),
                   sliderDeactivated = ImGui::IsItemDeactivated(), sliderReleased = ImGui::IsItemDeactivatedAfterEdit();
        {
            const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            const float knob = 13 * S(), cyy = (a.y + b.y) * 0.5f, x0 = a.x + knob, x1 = b.x - knob;
            const float t = span > 0 ? std::clamp((r.value - r.min) / span, 0.0f, 1.0f) : 0.0f;
            const float kx = x0 + (x1 - x0) * t, th = 4 * S();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(ImVec2(x0 - th, cyy - th), ImVec2(x1 + th, cyy + th), U32(col::Track), th);
            dl->AddRectFilled(ImVec2(x0 - th, cyy - th), ImVec2(kx + th, cyy + th), U32(col::Accent), th);
            if (r.defaultValue > r.min && r.defaultValue < r.max) { // tick at the default
                const float dx = x0 + (x1 - x0) * (r.defaultValue - r.min) / span;
                dl->AddRectFilled(ImVec2(dx - 1.5f * S(), cyy - 9 * S()), ImVec2(dx + 1.5f * S(), cyy + 9 * S()), U32(col::Dim, 0.8f), 2 * S());
            }
            const bool hot = ImGui::IsItemHovered() || sliderActive;
            dl->AddCircleFilled(ImVec2(kx, cyy), knob + (hot ? 5.0f : 3.0f) * S(), U32(col::Accent), 32); // pink ring
            dl->AddCircleFilled(ImVec2(kx, cyy), knob, U32(col::Ink), 32);
            dl->AddCircleFilled(ImVec2(kx, cyy), knob - 2.5f * S(), U32(col::Pale), 32);
        }
        ImGui::SameLine(0, gap);
        if (StepButton("##plus", true)) {
            r.value = std::min(r.max, r.value + stepAmt);
            stepped = true;
        }
        if (sliderActivated)
            ui.dragStart[r.key] = before;
        if (sliderActive)
            link.editing = r.key;
        if (sliderDeactivated)
            link.editing.clear();
        // Gains and offsets follow the slider live; whole-number and restart-only settings
        // apply on release so a stray laser click can't jump the stream around.
        const bool followDrag = r.live && r.kind == "float";
        // Float sliders snap to the default when let go close to it, so "back to normal" is
        // easy to hit with a laser.
        if (sliderReleased && r.kind == "float" && std::fabs(r.value - r.defaultValue) < span * 0.02f)
            r.value = r.defaultValue;
        if ((changed && followDrag) || sliderReleased || stepped)
            link.Set(r);
        if (stepped)
            ui.Changed("Changed " + r.label, { { r.key, before } });
        if (sliderReleased) {
            auto it = ui.dragStart.find(r.key);
            if (it != ui.dragStart.end() && it->second != r.value)
                ui.Changed("Changed " + r.label, { { r.key, it->second } });
        }
    }
    if (r.kind == "bool" || r.kind == "choice") {
        if (changed) {
            link.Set(r);
            ui.Changed("Changed " + r.label, { { r.key, before } });
        }
    }
    // Close the row at its full height.
    ImGui::SetCursorPos(ImVec2(left, rowTop + rowH));
    ImGui::Dummy(ImVec2(0, 0));
    EndCard();
    ImGui::PopID();
}

SettingRow* FindSetting(DriverLink& link, const char* key)
{
    for (SettingRow& r : link.settings)
        if (r.key == key)
            return &r;
    return nullptr;
}

// Sets several settings at once, as one undoable change.
void ApplyValues(DriverLink& link, Ui& ui, const std::vector<std::pair<const char*, float>>& values, std::string what)
{
    std::vector<std::pair<std::string, float>> undo;
    for (const auto& [key, v] : values) {
        if (SettingRow* r = FindSetting(link, key)) {
            if (std::fabs(r->value - v) < 1e-4f)
                continue;
            undo.emplace_back(r->key, r->value);
            r->value = v;
            link.Set(*r);
        }
    }
    if (!undo.empty())
        ui.Changed(std::move(what), std::move(undo));
}

struct Preset
{
    const char* name;
    const char* blurb;
    std::vector<std::pair<const char*, float>> values;
};
const std::vector<Preset>& Presets()
{
    static const std::vector<Preset> presets = {
        { "Sharpest", "Strong Wi-Fi, router nearby",
            { { "bitrateMbps", 200.0f }, { "sharpening", 0.3f }, { "foveationDensity", 1.4f }, { "foveationCenterSize", 0.5f }, { "autoBitrate", 1.0f } } },
        { "Balanced", "Good for most setups",
            { { "bitrateMbps", 150.0f }, { "sharpening", 0.25f }, { "foveationDensity", 1.3f }, { "foveationCenterSize", 0.5f }, { "autoBitrate", 1.0f } } },
        { "Smoothest", "Busy or far-away Wi-Fi",
            { { "bitrateMbps", 90.0f }, { "sharpening", 0.2f }, { "foveationDensity", 1.2f }, { "foveationCenterSize", 0.55f }, { "autoBitrate", 1.0f } } },
    };
    return presets;
}

// Plain-words result of the connection test, line by line.
std::vector<std::pair<std::string, ImVec4>> TuneExplanation(DriverLink& link)
{
    std::vector<std::pair<std::string, ImVec4>> lines;
    char b[256];
    const float mhz = link.StatF("wifiMhz"), linkMbps = link.StatF("wifiLinkMbps"), rssi = link.StatF("wifiRssi");
    if (linkMbps > 0) {
        const char* band = mhz < 3000 ? "2.4 GHz" : mhz < 5900 ? "5 GHz" : "6 GHz";
        const char* signal = rssi > -55 ? "excellent" : rssi > -67 ? "good" : rssi > -75 ? "fair" : "weak";
        snprintf(b, sizeof(b), "Wi-Fi: %s band, %.0f Mbps link, signal %.0f dBm (%s), round trip %.0f ms.", band, linkMbps, rssi, signal,
            link.StatF("tuneRttMs"));
        lines.emplace_back(b, col::Text);
    }
    const float ok = link.StatF("tuneMaxOkMbps"), failed = link.StatF("tuneFailedAtMbps");
    if (ok > 0 && failed > 0)
        snprintf(b, sizeof(b), "The stream held up to %.0f Mbps with no lost frames and started losing them at %.0f.", ok, failed);
    else if (ok > 0)
        snprintf(b, sizeof(b), "The stream held up all the way to %.0f Mbps, the most it tests.", ok);
    else
        snprintf(b, sizeof(b), "Frames were lost even at %.0f Mbps: the Wi-Fi is struggling right now.", failed);
    lines.emplace_back(b, col::Text);
    const float enc = link.StatF("tuneEncodeMs");
    if (enc > 0) {
        const std::string gpu = link.system.gpuName.empty() ? "your GPU" : link.system.gpuName;
        snprintf(b, sizeof(b), enc < 9.5f ? "Encoder: %.1f ms per frame on %s, fine for 90 Hz." : "Encoder: %.1f ms per frame on %s, near its limit for 90 Hz.",
            enc, gpu.c_str());
        lines.emplace_back(b, enc < 9.5f ? col::Text : col::Warn);
    }
    snprintf(b, sizeof(b), "Set the bitrate to %.0f Mbps, with auto bitrate on to ride out busy moments.", link.StatF("tuneRecommendedMbps"));
    lines.emplace_back(b, col::Accent);
    if (linkMbps > 0 && mhz < 3000)
        lines.emplace_back("Tip: 2.4 GHz is slow and crowded. If your router has 5 or 6 GHz, connect the headset to that.", col::Warn);
    else if (linkMbps > 0 && rssi <= -67)
        lines.emplace_back("Tip: the signal is on the weak side. Being closer to the router helps most.", col::Warn);
    if (enc >= 9.5f)
        lines.emplace_back("Tip: lower Encoder quality, or set a lower Foveation center detail, to give the encoder room.", col::Warn);
    return lines;
}

void QuickSetupCard(DriverLink& link, Ui& ui, float width)
{
    BeginCard("quick", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    CardLabel("QUICK SETUP");

    // The connection test.
    const int state = static_cast<int>(link.StatF("tuneState"));
    const bool streaming = link.StatB("streaming");
    const int run = static_cast<int>(link.StatF("tuneRun"));
    if (state == 2 && run > 0 && ui.tuneApplied < run && ui.tuneApplied != -1) {
        ApplyValues(link, ui, { { "bitrateMbps", link.StatF("tuneRecommendedMbps") }, { "autoBitrate", 1.0f } }, "Applied the best settings");
        ui.tuneApplied = run;
    }
    if (state == 1) {
        char b[96];
        snprintf(b, sizeof(b), "Testing your connection at %.0f Mbps...", link.StatF("tuneStepMbps"));
        Text(g_fonts.semibold, g_fonts.base, col::Text, b);
        ImGui::Dummy(ImVec2(0, 4 * S()));
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float h = 8 * S();
        dl->AddRectFilled(p, ImVec2(p.x + inner, p.y + h), U32(ImVec4(1, 1, 1, 0.08f)), h * 0.5f);
        GradientBar(dl, p, ImVec2(p.x + std::max(h, inner * std::clamp(link.StatF("tuneProgress"), 0.0f, 1.0f)), p.y + h), col::Accent,
            col::Accent2);
        ImGui::Dummy(ImVec2(inner, h + 4 * S()));
        Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim, "About 12 seconds. The picture may soften or hiccup for a moment while it finds the limit.");
    } else {
        ImGui::BeginDisabled(!streaming);
        if (GhostButton("Find the best settings for my setup")) {
            link.Command("tune start");
            ui.tuneApplied = run; // apply the next result, not an old one
        }
        ImGui::EndDisabled();
        ImGui::SameLine(0, 14 * S());
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 10 * S());
        Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim,
            streaming ? "Checks your Wi-Fi, PC and a live test, then sets the bitrate." : "Connect your headset first: it needs a live stream.");
        if (state == 2 && ui.tuneApplied == run && run > 0) {
            ImGui::Dummy(ImVec2(0, 4 * S()));
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
            for (const auto& [line, c] : TuneExplanation(link))
                Text(g_fonts.regular, g_fonts.base * 0.9f, c, line.c_str());
            ImGui::PopTextWrapPos();
        }
    }

    // Presets.
    ImGui::Dummy(ImVec2(0, 10 * S()));
    const float gap = 12 * S();
    const float bw = (inner - gap * 2) / 3;
    for (size_t i = 0; i < Presets().size(); ++i) {
        const Preset& pr = Presets()[i];
        bool active = true;
        for (const auto& [key, v] : pr.values) {
            const SettingRow* r = FindSetting(link, key);
            if (!r || std::fabs(r->value - v) > 1e-3f)
                active = false;
        }
        if (i)
            ImGui::SameLine(0, gap);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const ImVec2 size(bw, g_fonts.base * 3.2f);
        ImGui::PushID(static_cast<int>(i));
        const bool clicked = ImGui::InvisibleButton("preset", size);
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), active ? U32(col::Accent, 0.14f) : U32(ImVec4(1, 1, 1, hovered ? 0.07f : 0.03f)), 12 * S());
        dl->AddRect(p, ImVec2(p.x + size.x, p.y + size.y), active ? U32(col::Accent, 0.7f) : U32(ImVec4(1, 1, 1, hovered ? 0.25f : 0.1f)), 12 * S(), 0,
            active ? 2.0f : 1.0f);
        ImGui::PushFont(g_fonts.semibold, g_fonts.base);
        dl->AddText(ImVec2(p.x + 16 * S(), p.y + 10 * S()), active ? U32(col::Accent) : U32(col::Text), pr.name);
        ImGui::PopFont();
        ImGui::PushFont(g_fonts.regular, g_fonts.base * 0.8f);
        dl->AddText(ImVec2(p.x + 16 * S(), p.y + 10 * S() + g_fonts.base * 1.35f), U32(col::Dim), pr.blurb);
        ImGui::PopFont();
        if (clicked && !active)
            ApplyValues(link, ui, pr.values, std::string("Applied the ") + pr.name + " preset");
    }
    EndCard();
}

void DrawSettingsPage(DriverLink& link, Ui& ui, const char* group, float width)
{
    // Title row: page name, how many settings differ from the defaults, and Reset page.
    int changedCount = 0;
    for (const SettingRow& r : link.settings)
        if (r.group == group && std::fabs(r.value - r.defaultValue) > std::max(1e-4f, (r.max - r.min) * 0.004f))
            ++changedCount;
    {
        const float y = ImGui::GetCursorPosY();
        const float titleSize = g_fonts.base * 1.6f;
        Text(g_fonts.bold, titleSize, col::Text, group);
        char sub[48];
        snprintf(sub, sizeof(sub), changedCount ? "%d changed" : "All defaults", changedCount);
        ImGui::SameLine(0, 16 * S());
        ImGui::SetCursorPosY(y + (LineHeightOf(g_fonts.bold, titleSize) - LineHeightOf(g_fonts.regular, g_fonts.base * 0.9f)) * 0.5f);
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim, sub);
        ImGui::PushFont(g_fonts.semibold, g_fonts.base);
        const float bw = ImGui::CalcTextSize("Reset page").x + 2 * 18 * S();
        ImGui::PopFont();
        ImGui::SameLine(width - bw);
        ImGui::SetCursorPosY(y);
        ImGui::BeginDisabled(changedCount == 0);
        if (GhostButton("Reset page", ImVec2(18, 8))) {
            std::vector<std::pair<std::string, float>> undo;
            for (SettingRow& r : link.settings) {
                if (r.group == group && r.value != r.defaultValue) {
                    undo.emplace_back(r.key, r.value);
                    r.value = r.defaultValue;
                    link.Set(r);
                }
            }
            if (!undo.empty())
                ui.Changed(std::string("Reset the ") + group + " page", std::move(undo));
        }
        ImGui::EndDisabled();
        ImGui::Dummy(ImVec2(0, 4 * S()));
    }
    if (std::strcmp(group, "Picture") == 0) {
        QuickSetupCard(link, ui, width);
        ImGui::Dummy(ImVec2(0, 4 * S()));
    }
    if (std::strcmp(group, "Audio") == 0) {
        LevelsCard(link, ui, width);
        ImGui::Dummy(ImVec2(0, 4 * S()));
    }
    for (SettingRow& r : link.settings) {
        if (r.group == group)
            DrawSettingCard(link, ui, r, width);
    }
    ImGui::Dummy(ImVec2(0, 10 * S()));
}

// ---------------------------------------------------------------- Play space page

namespace psui {

const char* BtnName(int b)
{
    static const char* n[] = { "stick click", "grip", "trigger", "A / X", "B / Y" };
    return n[std::clamp(b, 0, 4)];
}
std::string Summary(const playspace::Binding& b)
{
    if (!b.set)
        return "Not set";
    static const char* hands[] = { "left", "right", "either" };
    std::string s;
    char t[32];
    if (b.mod == playspace::kModGrip)
        s += "Hold grip, then ";
    else if (b.mod == playspace::kModTrigger)
        s += "Hold trigger, then ";
    const char* how = b.how == playspace::kHold ? "Hold" : b.how == playspace::kDoubleTap ? "Double-tap" : "Press";
    s += how;
    s += std::string(" ") + hands[std::clamp(b.hand, 0, 2)] + " " + BtnName(b.btn);
    if (b.how == playspace::kHold) {
        snprintf(t, sizeof(t), " for %.1f s", b.time);
        s += t;
    }
    return s;
}

// A flat row like the settings rows: title + help on the left, `control` (drawn with the cursor
// at the row's right edge, vertically centered) on the right.
template <class F>
void Row(const char* id, float width, const char* title, const char* help, float ctrlW, F control)
{
    ImGui::PushID(id);
    BeginCard("row", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    const float left = ImGui::GetCursorPosX(), right = left + inner;
    const float rowTop = ImGui::GetCursorPosY();
    const float textW = inner - ctrlW - 36 * S();
    Text(g_fonts.semibold, g_fonts.base * 1.05f, col::Text, title);
    if (help && *help) {
        ImGui::PushTextWrapPos(left + textW);
        Text(g_fonts.regular, g_fonts.base * 0.88f, col::Dim, help);
        ImGui::PopTextWrapPos();
    }
    const float rowH = std::max(ImGui::GetCursorPosY() - rowTop - ImGui::GetStyle().ItemSpacing.y, 52 * S());
    control(rowTop, rowH, left, right);
    ImGui::SetCursorPos(ImVec2(left, rowTop + rowH));
    ImGui::Dummy(ImVec2(0, 0));
    EndCard();
    ImGui::PopID();
}

bool SwitchRow(const char* id, float width, const char* title, const char* help, bool* on)
{
    bool changed = false;
    Row(id, width, title, help, 60 * S(), [&](float top, float h, float, float right) {
        ImGui::SetCursorPos(ImVec2(right - 54 * S(), CenteredY(top, h, 28 * S())));
        changed = Switch("##sw", on);
    });
    return changed;
}

bool SegRow(const char* id, float width, const char* title, const char* help, const std::vector<std::string>& opts, int* idx)
{
    bool changed = false;
    Row(id, width, title, help, 420 * S(), [&](float top, float h, float left, float right) {
        const float segH = LineHeightOf(g_fonts.semibold, g_fonts.base * 0.9f) + 16 * S();
        ImGui::SetCursorPos(ImVec2(left, top + (h - segH) * 0.5f + 6 * S()));
        float v = static_cast<float>(*idx);
        if (Segmented(opts, &v, right)) {
            *idx = static_cast<int>(v + 0.5f);
            changed = true;
        }
    });
    return changed;
}

// Filled slider with the value above it (same look as the settings sliders). Returns true while changing.
bool Slider(const char* id, float* v, float lo, float hi, float w, const char* fmt, float defTick = -1)
{
    char shown[48];
    snprintf(shown, sizeof(shown), fmt, *v);
    const float sx = ImGui::GetCursorPosX();
    Text(g_fonts.bold, g_fonts.base, col::Good, shown);
    ImGui::SetCursorPosX(sx);
    const float h = 38 * S();
    ImGui::SetNextItemWidth(w);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_SliderGrab, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12 * S(), (h - ImGui::GetFontSize()) * 0.5f));
    const bool changed = ImGui::SliderFloat(id, v, lo, hi, "");
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(5);
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    const float knob = 13 * S(), cy = (a.y + b.y) * 0.5f, x0 = a.x + knob, x1 = b.x - knob, th = 4 * S();
    const float t = std::clamp((*v - lo) / (hi - lo), 0.0f, 1.0f), kx = x0 + (x1 - x0) * t;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(x0 - th, cy - th), ImVec2(x1 + th, cy + th), U32(col::Track), th);
    dl->AddRectFilled(ImVec2(x0 - th, cy - th), ImVec2(kx + th, cy + th), U32(col::Accent), th);
    if (defTick > lo && defTick < hi) {
        const float dx = x0 + (x1 - x0) * (defTick - lo) / (hi - lo);
        dl->AddRectFilled(ImVec2(dx - 1.5f * S(), cy - 9 * S()), ImVec2(dx + 1.5f * S(), cy + 9 * S()), U32(col::Dim, 0.8f), 2 * S());
    }
    const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
    dl->AddCircleFilled(ImVec2(kx, cy), knob + (hot ? 5.0f : 3.0f) * S(), U32(col::Accent), 32);
    dl->AddCircleFilled(ImVec2(kx, cy), knob, U32(col::Ink), 32);
    dl->AddCircleFilled(ImVec2(kx, cy), knob - 2.5f * S(), U32(col::Pale), 32);
    return changed;
}

bool SliderRow(const char* id, float width, const char* title, const char* help, float* v, float lo, float hi, const char* fmt,
    float defTick = -1)
{
    bool changed = false;
    const float ctrlW = std::min(width * 0.38f, 320.0f * S());
    Row(id, width, title, help, ctrlW, [&](float top, float h, float, float right) {
        const float ch = LineHeightOf(g_fonts.bold, g_fonts.base) + 38 * S() + ImGui::GetStyle().ItemSpacing.y;
        ImGui::SetCursorPos(ImVec2(right - ctrlW - 4 * S(), top + (h - ch) * 0.5f));
        changed = Slider("##s", v, lo, hi, ctrlW, fmt, defTick);
    });
    return changed;
}

} // namespace psui

void DrawPlaySpacePage(Ui& ui, float width)
{
    using namespace playspace;
    Engine* e = ui.play;
    const float k = S();
    {
        const float y = ImGui::GetCursorPosY();
        const float titleSize = g_fonts.base * 1.6f;
        Text(g_fonts.bold, titleSize, col::Text, "Play space");
        if (!ui.playNotice.empty() && ImGui::GetTime() - ui.playNoticeAt < 5.0) {
            ImGui::SameLine(0, 16 * k);
            ImGui::SetCursorPosY(y + (LineHeightOf(g_fonts.bold, titleSize) - LineHeightOf(g_fonts.semibold, g_fonts.base * 0.9f)) * 0.5f);
            Text(g_fonts.semibold, g_fonts.base * 0.9f, col::Good, ui.playNotice.c_str());
        }
        ImGui::PushFont(g_fonts.semibold, g_fonts.base);
        const float bw = ImGui::CalcTextSize("Reset play space").x + 36 * k;
        ImGui::PopFont();
        ImGui::SameLine(width - bw);
        ImGui::SetCursorPosY(y);
        ImGui::BeginDisabled(!e || e->Current().Zero());
        if (GhostButton("Reset play space", ImVec2(18, 8)) && e) {
            e->ResetOffset();
            e->Save();
            ui.playNotice = "Play space reset";
            ui.playNoticeAt = ImGui::GetTime();
        }
        ImGui::EndDisabled();
        ImGui::Dummy(ImVec2(0, 4 * k));
    }
    if (!e) {
        Text(g_fonts.regular, g_fonts.base, col::Dim, "The play space tools need SteamVR.");
        return;
    }
    Settings& s = e->s;
    bool dirty = false;

    // ---- Set floor: its steps replace the section while it runs
    if (e->FloorState() != Engine::Floor::Idle) {
        BeginCard("floor", width);
        CardLabel("SET FLOOR");
        const bool done = e->FloorState() == Engine::Floor::Done;
        const char* head = done ? "Floor set" : e->FloorState() == Engine::Floor::Holding ? "Hold still..." : "Rest a controller on the floor";
        Text(g_fonts.bold, g_fonts.base * 1.2f, col::Text, head);
        char msg[160];
        if (done)
            snprintf(msg, sizeof(msg), "Your floor moved %.1f cm.", e->FloorMovedCm());
        else
            snprintf(msg, sizeof(msg), "1. Put one controller flat on the floor and leave it there.   2. Pull the trigger on the other controller.");
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim, msg);
        ImGui::PopTextWrapPos();
        ImGui::Dummy(ImVec2(0, 6 * k));
        if (!done) {
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const float w = std::min(width - 40 * k, 520 * k), hh = 10 * k;
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(p, ImVec2(p.x + w, p.y + hh), U32(col::Track), hh * 0.5f);
            dl->AddRectFilled(p, ImVec2(p.x + w * std::clamp(e->FloorProgress(), 0.0f, 1.0f), p.y + hh), U32(col::Good), hh * 0.5f);
            ImGui::Dummy(ImVec2(w, hh + 8 * k));
            if (GhostButton("Cancel", ImVec2(18, 8)))
                e->FloorCancel();
        } else if (PrimaryButton("Done", ImVec2(24, 8))) {
            e->FloorCancel();
        }
        EndCard();
        ImGui::Dummy(ImVec2(0, 6 * k));
    } else {
        psui::Row("floorrow", width, "Floor height",
            "If the virtual floor sits above or below your real one, rest a controller on the floor and set it.",
            200 * k, [&](float top, float h, float, float right) {
                ImGui::PushFont(g_fonts.semibold, g_fonts.base);
                const float bw = ImGui::CalcTextSize("Set floor").x + 48 * k;
                ImGui::PopFont();
                ImGui::SetCursorPos(ImVec2(right - bw - 4 * k, CenteredY(top, h, 46 * k)));
                if (PrimaryButton("Set floor", ImVec2(24, 10)))
                    e->FloorBegin();
            });
    }

    // ---- Bindings editor (replaces the list while open)
    Ui::BindEditor& be = ui.bindEdit;
    static const char* kBindTitles[] = { "Drag the room", "Turn the room", "Gravity on / off", "Reset play space" };
    static const char* kBindHelp[] = { "Grab the room with this button and move your hand to move it.",
        "Hold this and swing your hand around you to turn the room.", "Toggle gravity from anywhere.",
        "Put the room back where SteamVR had it." };
    if (be.key >= 0) {
        BeginCard("bind", width);
        CardLabel("CHANGE CONTROLS");
        Text(g_fonts.bold, g_fonts.base * 1.2f, col::Text, kBindTitles[be.key]);
        ImGui::Dummy(ImVec2(0, 4 * k));
        Binding& d = be.draft;
        const float inner = ImGui::GetContentRegionAvail().x, left = ImGui::GetCursorPosX(), right = left + inner;
        auto line = [&](const char* label, const std::vector<std::string>& opts, int* v) {
            const float y = ImGui::GetCursorPosY();
            ImGui::SetCursorPosY(y + 6 * k);
            Text(g_fonts.semibold, g_fonts.base * 0.95f, col::Text, label);
            ImGui::SetCursorPos(ImVec2(left, y));
            float f = static_cast<float>(*v);
            if (Segmented(opts, &f, right))
                *v = static_cast<int>(f + 0.5f);
            ImGui::SetCursorPosY(y + 52 * k);
            ImGui::Dummy(ImVec2(0, 0));
        };
        line("Button", { "Stick click", "Grip", "Trigger", "A / X", "B / Y" }, &d.btn);
        line("Hand", { "Left", "Right", "Either" }, &d.hand);
        line("How", { "Press", "Hold", "Double-tap" }, &d.how);
        line("While holding", { "Nothing", "Grip", "Trigger" }, &d.mod);
        if (d.how == kHold) {
            Text(g_fonts.semibold, g_fonts.base * 0.95f, col::Text, "Hold for");
            ImGui::SameLine(0, 18 * k);
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 8 * k);
            psui::Slider("##hold", &d.time, 0.1f, 1.5f, 320 * k, "%.1f s", 0.3f);
        }
        d.set = true;
        // Conflicts: another binding on the very same press.
        for (int i = 0; i < kBindCount; ++i) {
            const Binding& o = s.bind[i];
            if (i != be.key && o.set && o.btn == d.btn && o.hand == d.hand && o.how == d.how && o.mod == d.mod) {
                Text(g_fonts.semibold, g_fonts.base * 0.9f, col::Warn, (std::string("Same as \"") + kBindTitles[i] + "\". Both would run.").c_str());
                break;
            }
        }
        // Listen for a press.
        if (e->Listening()) {
            Binding got;
            if (e->ListenResult(&got)) {
                d.btn = got.btn;
                d.hand = got.hand == kEither ? d.hand : got.hand;
                static const char* hn[] = { "left", "right", "either" };
                be.found = std::string("Detected: ") + psui::BtnName(d.btn) + " on the " + hn[d.hand] + " controller";
            }
            Text(g_fonts.semibold, g_fonts.base * 0.9f, col::Accent2, "Press any button on a controller...");
            if (GhostButton("Stop listening", ImVec2(16, 6)))
                e->ListenCancel();
        } else {
            if (GhostButton("Listen for a press", ImVec2(16, 6)))
                e->ListenBegin();
            if (!be.found.empty()) {
                ImGui::SameLine(0, 14 * k);
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 6 * k);
                Text(g_fonts.regular, g_fonts.base * 0.9f, col::Good, be.found.c_str());
            }
        }
        ImGui::Dummy(ImVec2(0, 8 * k));
        if (PrimaryButton("Save", ImVec2(26, 9))) {
            s.bind[be.key] = d;
            e->ListenCancel();
            e->Save();
            be = Ui::BindEditor{};
        } else {
            ImGui::SameLine(0, 18 * k);
            if (GhostButton("Cancel", ImVec2(18, 9))) {
                e->ListenCancel();
                be = Ui::BindEditor{};
            } else {
                ImGui::SameLine(0, 10 * k);
                if (GhostButton("Clear", ImVec2(18, 9))) {
                    s.bind[be.key].set = false;
                    e->ListenCancel();
                    e->Save();
                    be = Ui::BindEditor{};
                }
            }
        }
        EndCard();
        ImGui::Dummy(ImVec2(0, 6 * k));
    } else {
        BeginCard("ctl", width);
        CardLabel("CONTROLS");
        ImGui::Dummy(ImVec2(0, 0));
        EndCard();
        for (int i = 0; i < kBindCount; ++i) {
            psui::Row(kBindTitles[i], width, kBindTitles[i], kBindHelp[i], 360 * k, [&](float top, float h, float, float right) {
                ImGui::PushFont(g_fonts.regular, g_fonts.base * 0.88f);
                const std::string sum = psui::Summary(s.bind[i]);
                const float tw = ImGui::CalcTextSize(sum.c_str()).x;
                ImGui::PopFont();
                const char* label = s.bind[i].set ? "Change" : "Set";
                ImGui::PushFont(g_fonts.semibold, g_fonts.base);
                const float bw = ImGui::CalcTextSize(label).x + 36 * k;
                ImGui::PopFont();
                ImGui::SetCursorPos(ImVec2(right - bw - 4 * k, CenteredY(top, h, 44 * k)));
                if (GhostButton(label, ImVec2(18, 8))) {
                    be.key = i;
                    be.draft = s.bind[i];
                    be.found.clear();
                }
                ImGui::SetCursorPos(ImVec2(right - bw - 20 * k - tw, CenteredY(top, h, 20 * k)));
                Text(g_fonts.regular, g_fonts.base * 0.88f, s.bind[i].set ? col::Pale : col::Warn, sum.c_str());
            });
        }
    }

    // ---- Space drag
    {
        BeginCard("dragsec", width);
        CardLabel("SPACE DRAG");
        ImGui::Dummy(ImVec2(0, 0));
        EndCard();
        dirty |= psui::SwitchRow("drag", width, "Space drag", "Grab the room and move it around you. Great for walking farther than your room.", &s.drag);
        if (s.drag) {
            dirty |= psui::SliderRow("speed", width, "Drag speed", "How far the room moves for each bit your hand moves.", &s.speed, 0.5f, 3.0f, "%.1fx", 1.0f);
            dirty |= psui::SwitchRow("rot", width, "Turn while dragging", "Turn your hand while holding to turn the room with it.", &s.rot);
            if (s.rot) {
                int snap = s.snap;
                if (psui::SegRow("snap", width, "Turn in steps", "Snap the turn to a fixed angle instead of turning smoothly.", { "Smooth", "15 deg", "45 deg", "90 deg" }, &snap)) {
                    s.snap = snap;
                    dirty = true;
                }
                dirty |= psui::SwitchRow("anydir", width, "Rotate in every direction", "Off keeps the room upright and only turns left and right.", &s.anyDirection);
            }
            dirty |= psui::SwitchRow("level", width, "Keep floor level", "Dragging never changes your height.", &s.levelFloor);
            dirty |= psui::SwitchRow("buzz", width, "Buzz when you grab", "A short buzz in the hand that grabs the room.", &s.buzz);
            dirty |= psui::SwitchRow("nodash", width, "Only with the menu closed", "Ignore the buttons while the SteamVR dashboard is open.", &s.noDash);
        }
        if (ImGui::GetCursorPosY() >= 0) { // Advanced
            const float y = ImGui::GetCursorPosY();
            ImGui::SetCursorPosY(y + 6 * k);
            ImGui::PushID("adv");
            if (GhostButton(ui.playAdvanced ? "Hide advanced" : "Advanced", ImVec2(16, 6)))
                ui.playAdvanced = !ui.playAdvanced;
            ImGui::PopID();
            if (ui.playAdvanced)
                dirty |= psui::SwitchRow("keep", width, "Keep position after SteamVR restarts",
                    "Off puts the room back where SteamVR had it whenever SteamVR starts.", &s.keep);
        }
    }

    // ---- Gravity
    {
        ImGui::Dummy(ImVec2(0, 8 * k));
        BeginCard("gravsec", width);
        CardLabel("GRAVITY");
        ImGui::Dummy(ImVec2(0, 0));
        EndCard();
        dirty |= psui::SwitchRow("grav", width, "Gravity", "Let go of the room in the air and it falls back to the floor.", &s.gravity);
        if (s.gravity) {
            int g = s.gravityPreset;
            if (psui::SegRow("gp", width, "Strength", "", { "Moon", "Earth", "Sun", "Custom" }, &g)) {
                s.gravityPreset = g;
                dirty = true;
            }
            if (s.gravityPreset == 3)
                dirty |= psui::SliderRow("gc", width, "Custom strength", "", &s.gravityCustom, 1.0f, 300.0f, "%.0f");
            dirty |= psui::SwitchRow("mom", width, "Momentum", "Keep moving after you let go, then slow down.", &s.momentum);
            if (s.levelFloor)
                Text(g_fonts.regular, g_fonts.base * 0.88f, col::Warn, "Keep floor level is on, so gravity has nothing to pull on.");
        }
    }

    // ---- Position nudges
    {
        ImGui::Dummy(ImVec2(0, 8 * k));
        BeginCard("possec", width);
        CardLabel("POSITION");
        ImGui::Dummy(ImVec2(0, 0));
        EndCard();
        Offset o = e->Current();
        struct N
        {
            const char* name;
            const char* help;
            float Offset::*f;
            float step;
            const char* unit;
        };
        const N rows[] = {
            { "Forward / back", "Move the room 10 cm at a time.", &Offset::z, 0.1f, " m" },
            { "Left / right", "", &Offset::x, 0.1f, " m" },
            { "Up / down", "", &Offset::y, 0.1f, " m" },
            { "Turn", "5 degrees at a time.", &Offset::yaw, 5.0f, " deg" },
            { "Tilt forward / back", "", &Offset::pitch, 5.0f, " deg" },
            { "Tilt left / right", "", &Offset::roll, 5.0f, " deg" },
        };
        bool nudged = false;
        for (const N& n : rows) {
            psui::Row(n.name, width, n.name, n.help, 300 * k, [&](float top, float h, float, float right) {
                const float d = 38 * k;
                ImGui::SetCursorPos(ImVec2(right - d * 2 - 12 * k, CenteredY(top, h, d)));
                ImGui::PushID(n.name);
                const float sign = n.f == &Offset::z ? -1.0f : 1.0f; // forward is a negative z, but "+" reads as forward
                if (StepButton("##m", false)) {
                    o.*n.f -= n.step * sign;
                    nudged = true;
                }
                ImGui::SameLine(0, 12 * k);
                if (StepButton("##p", true)) {
                    o.*n.f += n.step * sign;
                    nudged = true;
                }
                ImGui::PopID();
                char v[32];
                float shown = o.*n.f * sign;
                snprintf(v, sizeof(v), n.step < 1 ? "%+.1f%s" : "%+.0f%s", shown, n.unit);
                ImGui::PushFont(g_fonts.bold, g_fonts.base);
                const float tw = ImGui::CalcTextSize(v).x;
                ImGui::PopFont();
                ImGui::SetCursorPos(ImVec2(right - d * 2 - 28 * k - tw, CenteredY(top, h, 24 * k)));
                Text(g_fonts.bold, g_fonts.base, shown == 0 ? col::Dim : col::Good, v);
            });
        }
        if (nudged) {
            o.pitch = std::clamp(o.pitch, -180.0f, 180.0f);
            o.roll = std::clamp(o.roll, -180.0f, 180.0f);
            e->SetOffset(o);
            dirty = true;
        }
    }

    // ---- Saved spots
    {
        ImGui::Dummy(ImVec2(0, 8 * k));
        BeginCard("spots", width);
        CardLabel("SAVED SPOTS");
        Text(g_fonts.regular, g_fonts.base * 0.88f, col::Dim, "Remember where the room is and jump back to it later.");
        ImGui::Dummy(ImVec2(0, 6 * k));
        int del = -1, go = -1;
        const float rowW = ImGui::GetContentRegionAvail().x;
        float x = 0;
        for (size_t i = 0; i < e->spots.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            ImGui::PushFont(g_fonts.semibold, g_fonts.base);
            const float w = ImGui::CalcTextSize(e->spots[i].name.c_str()).x + 36 * k + 44 * k;
            ImGui::PopFont();
            if (x > 0 && x + w > rowW)
                x = 0;
            else if (x > 0)
                ImGui::SameLine(0, 10 * k);
            if (GhostButton(e->spots[i].name.c_str(), ImVec2(18, 8)))
                go = static_cast<int>(i);
            ImGui::SameLine(0, 4 * k);
            if (GhostButton("x", ImVec2(10, 8)))
                del = static_cast<int>(i);
            x += w + 10 * k;
            ImGui::PopID();
        }
        ImGui::Dummy(ImVec2(0, 6 * k));
        if (PrimaryButton("Save this spot", ImVec2(24, 9))) {
            Spot sp;
            sp.name = "Spot " + std::to_string(e->spots.size() + 1);
            sp.o = e->Current();
            e->spots.push_back(sp);
            dirty = true;
        }
        if (go >= 0) {
            e->SetOffset(e->spots[go].o);
            ui.playNotice = "Moved to " + e->spots[go].name;
            ui.playNoticeAt = ImGui::GetTime();
            dirty = true;
        }
        if (del >= 0) {
            e->spots.erase(e->spots.begin() + del);
            dirty = true;
        }
        EndCard();
    }
    if (dirty)
        e->Save();
    ImGui::Dummy(ImVec2(0, 10 * k));
}

bool StartRestartHelper(DWORD gamePid); // below: restarts SteamVR from a separate process

// The game SteamVR is running right now (pid + exe name), if any.
DWORD RunningGame(std::string* name)
{
    vr::IVRApplications* apps = vr::VRApplications();
    const uint32_t pid = apps ? apps->GetCurrentSceneProcessId() : 0;
    if (!pid)
        return 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W e{ sizeof(e) };
        for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e)) {
            if (e.th32ProcessID == pid) {
                char buf[MAX_PATH * 2];
                WideCharToMultiByte(CP_UTF8, 0, e.szExeFile, -1, buf, sizeof(buf), nullptr, nullptr);
                *name = buf;
                if (name->size() > 4 && _stricmp(name->c_str() + name->size() - 4, ".exe") == 0)
                    name->resize(name->size() - 4);
                break;
            }
        }
        CloseHandle(snap);
    }
    // SteamVR's own home / dashboard don't count as a game to warn about.
    if (name->empty() || _stricmp(name->c_str(), "steamtours") == 0 || _stricmp(name->c_str(), "vrdashboard") == 0)
        return 0;
    return pid;
}

// Floating bars along the bottom of the page: "N changes need a restart" and the Undo toast.
// They live in their own top-level window, above the page (child windows of the main window
// can end up drawn under the page's cards).
int g_shotScroll = 0; // --scroll N: the page scrolled down N pixels
bool g_shotNoToast = false; // --screenshot --no-toast: no floating bars, so they don't cover the page's bottom

void DrawBottomBars(DriverLink& link, Ui& ui, float contentX, float contentW)
{
    if (g_shotNoToast)
        return;
    ImGuiIO& io = ImGui::GetIO();
    const float barH = g_fonts.base * 3.0f, gap = 10 * S();
    const bool showToast = ImGui::GetTime() - ui.toast.shownAt < 6.0 && !ui.toast.undo.empty();
    int pending = 0;
    for (const SettingRow& r : link.settings)
        pending += r.pending ? 1 : 0;
    const int bars = (showToast ? 1 : 0) + (pending > 0 ? 1 : 0);
    if (bars == 0)
        return;
    const float total = bars * barH + (bars - 1) * gap;
    ImGui::SetNextWindowPos(ImVec2(contentX, io.DisplaySize.y - 18 * S() - total));
    ImGui::SetNextWindowSize(ImVec2(contentW, total));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("##bars", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
            ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::PopStyleVar();
    float bottom = total;
    auto bar = [&](const char* id, const ImVec4& accent, float w) {
        ImGui::SetCursorPos(ImVec2((contentW - w) * 0.5f, bottom - barH));
        bottom -= barH + gap;
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.09f, 0.10f, 0.14f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(accent.x, accent.y, accent.z, 0.55f));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, barH * 0.5f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::BeginChild(id, ImVec2(w, barH), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
    };
    auto endBar = [] {
        ImGui::EndChild();
        ImGui::PopStyleVar(3);
        ImGui::PopStyleColor(2);
    };
    // Text on the left, one compact button on the right, both centered on the bar.
    auto row = [&](const char* text, const ImVec4& c, const char* button) {
        const float w = ImGui::GetWindowWidth();
        ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.95f);
        const float th = ImGui::GetTextLineHeight();
        ImGui::PopFont();
        ImGui::SetCursorPos(ImVec2(26 * S(), (barH - th) * 0.5f));
        Text(g_fonts.semibold, g_fonts.base * 0.95f, c, text);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(18 * S(), 6 * S()));
        const float bw = ImGui::CalcTextSize(button).x + 36 * S();
        const float bh = ImGui::GetFontSize() + 12 * S();
        ImGui::SetCursorPos(ImVec2(w - bw - 14 * S(), (barH - bh) * 0.5f));
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(col::Accent.x, col::Accent.y, col::Accent.z, 0.14f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(col::Accent.x, col::Accent.y, col::Accent.z, 0.28f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(col::Accent.x, col::Accent.y, col::Accent.z, 0.40f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, bh * 0.5f);
        const bool clicked = ImGui::Button(button);
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(3);
        return clicked;
    };

    // Undo toast, for 6 seconds after a change.
    if (showToast) {
        bar("##toast", col::Accent, std::min(contentW, 760 * S()));
        if (row(ui.toast.text.c_str(), col::Text, "Undo")) {
            for (const auto& [key, old] : ui.toast.undo) {
                if (SettingRow* r = FindSetting(link, key.c_str())) {
                    r->value = old;
                    link.Set(*r);
                }
            }
            ui.toast.undo.clear();
        }
        endBar();
    }

    // Restart-only settings changed since SteamVR started.
    if (pending > 0) {
        bar("##restart", col::Accent2, std::min(contentW, 760 * S()));
        char t[96];
        bool displayOnly = pending == 1;
        for (const SettingRow& r : link.settings)
            displayOnly = displayOnly && (!r.pending || r.key == "headsetDisplay");
        if (displayOnly)
            snprintf(t, sizeof(t), "Restart SteamVR to fill this headset's whole view");
        else
            snprintf(t, sizeof(t), pending == 1 ? "1 change needs a SteamVR restart" : "%d changes need a SteamVR restart", pending);
        const bool confirming = ImGui::GetTime() < ui.confirmUntil;
        if (ui.restarting) {
            row("Restarting SteamVR... your headset reconnects by itself", col::Accent, "...");
        } else if (confirming) {
            const std::string q = "This also closes " + ui.confirmGame + ".";
            if (row(q.c_str(), col::Warn, "Restart anyway")) {
                std::string name;
                ui.restarting = StartRestartHelper(RunningGame(&name));
                if (!ui.restarting)
                    link.Command("restart"); // fallback: SteamVR's own restart prompt (on the desktop)
            }
        } else if (row(t, col::Text, "Restart SteamVR")) {
            std::string game;
            if (RunningGame(&game)) {
                ui.confirmGame = game; // ask first, here in VR, instead of SteamVR asking on the desktop
                ui.confirmUntil = ImGui::GetTime() + 8.0;
            } else {
                ui.restarting = StartRestartHelper(0);
                if (!ui.restarting)
                    link.Command("restart");
            }
        }
        endBar();
    }
    ImGui::End();
}

// ---------------------------------------------------------------- add-ons

ImVec4 HudColor(uint32_t rgb)
{
    if (!rgb)
        return col::Text;
    return ImVec4(((rgb >> 16) & 255) / 255.0f, ((rgb >> 8) & 255) / 255.0f, (rgb & 255) / 255.0f, 1.0f);
}

// Each add-on's lines, with the add-on they're from (so its buttons reach it).
using HudGroups = std::vector<std::pair<addons::Addon*, const std::vector<addons::HudLine>*>>;

// Where add-on buttons being drawn right now are recorded (pressing them needs to know where
// they are): the surface (0 the wrist display, 1 the add-on panel card) and its origin in
// ImGui's display. ui null: only drawn (the Add-ons page preview).
struct ButtonSink
{
    Ui* ui = nullptr;
    int surface = 0;
    ImVec2 origin{};
    addons::Addon* addon = nullptr;
} g_buttonSink;

// What the wrist display shows: each enabled add-on's lines, or a sample while previewing.
HudGroups WristContent(const Ui& ui)
{
    HudGroups groups;
    if (ui.addons)
        for (const auto& a : ui.addons->List())
            if (a->enabled && !a->hud.empty())
                groups.push_back({ a.get(), &a->hud });
    static const std::vector<addons::HudLine> sample = { { "WRIST DISPLAY", 0.75f, 0, "label" }, { "12:34", 2.6f, 0 },
        { "Adjust it on the Add-ons page", 0.8f, 0x9AA3B5 } };
    static const std::vector<addons::HudLine> grabHint = { { "WRIST DISPLAY", 0.75f, 0, "label" }, { "12:34", 2.6f, 0 },
        { "Grip it with your other hand to move it", 0.8f, 0x9AA3B5 } };
    if (groups.empty() && ui.wrist.preview && !ui.wrist.watch) // the sample: with the grab hint while it can be grabbed
        groups.push_back({ nullptr, ui.wristAdjusting ? &grabHint : &sample });
    return groups;
}

// Text with extra space between the letters (the small all-caps labels).
float SpacedTextWidth(ImFont* font, float px, const std::string& text, float spacing)
{
    float w = 0;
    for (const char* c = text.c_str(); *c;) {
        const char* next = c + 1;
        while (*next && (static_cast<unsigned char>(*next) & 0xC0) == 0x80)
            ++next; // whole UTF-8 characters
        w += font->CalcTextSizeA(px, FLT_MAX, 0.0f, c, next).x + spacing;
        c = next;
    }
    return text.empty() ? 0 : w - spacing;
}

void AddSpacedText(ImDrawList* dl, ImFont* font, float px, ImVec2 p, ImU32 color, const std::string& text, float spacing)
{
    for (const char* c = text.c_str(); *c;) {
        const char* next = c + 1;
        while (*next && (static_cast<unsigned char>(*next) & 0xC0) == 0x80)
            ++next;
        dl->AddText(font, px, p, color, c, next);
        p.x += font->CalcTextSizeA(px, FLT_MAX, 0.0f, c, next).x + spacing;
        c = next;
    }
}

std::string Ellipsize(ImFont* font, float px, const std::string& text, float width);

// One wrist line, centered in `width` at `y`. Returns its height; with `dl` null it only
// measures. The styles are documented in addons/README.md.
bool g_prevWasButton = false; // set by DrawHudContent: buttons stacked under each other sit closer than under text

float DrawHudLine(const addons::HudLine& line, ImDrawList* dl, float x, float y, float width, float s)
{
    const float px = 30.0f * line.size * s;
    const ImVec4 color = HudColor(line.color);
    if (line.style == "button") {
        // A pill button; pressing it (pointer + trigger) calls the add-on's on_button(id).
        const ImVec2 ts = g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, line.text.c_str());
        const float padX = 22 * s, padY = 7 * s, w = ts.x + 2 * padX, h = ts.y + 2 * padY;
        const float above = (g_prevWasButton ? 4 : 12) * s; // room from the text above it (less under another button)
        const ImVec2 a(x + (width - w) * 0.5f, y + above), b(a.x + w, a.y + h);
        if (dl) {
            int index = -1;
            if (Ui* ui = g_buttonSink.ui; ui && g_buttonSink.addon) {
                index = static_cast<int>(ui->addonButtons.size());
                ui->addonButtons.push_back({ g_buttonSink.surface,
                    ImVec4(a.x - g_buttonSink.origin.x, a.y - g_buttonSink.origin.y, b.x - g_buttonSink.origin.x, b.y - g_buttonSink.origin.y),
                    g_buttonSink.addon, line.id });
            }
            const bool hover = index >= 0 && g_buttonSink.ui->AddonButtonLit(index);
            const bool pressed = index >= 0 && g_buttonSink.ui->addonPress == index;
            const ImVec4 c = line.color ? color : col::Accent;
            dl->AddRectFilled(a, b, U32(c, pressed ? 0.4f : hover ? 0.26f : 0.14f), h * 0.5f);
            dl->AddRect(a, b, U32(c, hover || pressed ? 0.95f : 0.5f), h * 0.5f, 0, hover || pressed ? 2.5f : 1.5f);
            dl->AddText(g_fonts.semibold, px, ImVec2(a.x + padX, a.y + padY), U32(c), line.text.c_str());
        }
        return above + h + 4 * s;
    }
    if (line.style == "item") {
        // A list row: an icon dot ("+" green, "-" red, else the symbol), the text, and
        // `right` (e.g. "2m") at the right end.
        const float rowH = px * 1.4f, dotR = px * 0.45f;
        if (dl) {
            const ImVec4 c = line.icon == "+" ? col::Good : line.icon == "-" ? col::Bad : col::Accent;
            float tx = x;
            if (!line.icon.empty()) {
                const ImVec2 dot(x + dotR, y + rowH * 0.5f);
                dl->AddCircleFilled(dot, dotR, U32(c, 0.18f), 20);
                const float arm = dotR * 0.45f;
                if (line.icon == "+" || line.icon == "-") {
                    dl->AddLine(ImVec2(dot.x - arm, dot.y), ImVec2(dot.x + arm, dot.y), U32(c), 2.5f * s);
                    if (line.icon == "+")
                        dl->AddLine(ImVec2(dot.x, dot.y - arm), ImVec2(dot.x, dot.y + arm), U32(c), 2.5f * s);
                } else {
                    const ImVec2 is = g_fonts.semibold->CalcTextSizeA(px * 0.7f, FLT_MAX, 0.0f, line.icon.c_str());
                    dl->AddText(g_fonts.semibold, px * 0.7f, ImVec2(dot.x - is.x * 0.5f, dot.y - is.y * 0.5f), U32(c), line.icon.c_str());
                }
                tx = x + dotR * 2 + 12 * s;
            }
            const float rw = line.right.empty() ? 0 : g_fonts.semibold->CalcTextSizeA(px * 0.85f, FLT_MAX, 0.0f, line.right.c_str()).x;
            const std::string text = Ellipsize(g_fonts.semibold, px, line.text, x + width - tx - rw - 14 * s);
            const ImVec2 ts = g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, "A");
            dl->AddText(g_fonts.semibold, px, ImVec2(tx, y + (rowH - ts.y) * 0.5f), U32(line.color ? color : col::Text), text.c_str());
            if (!line.right.empty())
                dl->AddText(g_fonts.semibold, px * 0.85f, ImVec2(x + width - rw, y + (rowH - ts.y * 0.85f) * 0.5f), U32(col::Dim),
                    line.right.c_str());
        }
        return rowH;
    }
    if (line.style == "label") {
        // SMALL CAPS, spaced out, between two short fading rules.
        std::string upper = line.text;
        for (char& c : upper)
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        const float spacing = px * 0.16f;
        const float tw = SpacedTextWidth(g_fonts.semibold, px, upper, spacing);
        const float th = g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, "A").y;
        if (dl) {
            const ImVec4 c = line.color ? color : col::Dim;
            const float tx = x + (width - tw) * 0.5f, mid = y + th * 0.55f, rule = 34 * s, gap = 14 * s;
            AddSpacedText(dl, g_fonts.semibold, px, ImVec2(tx, y), U32(c), upper, spacing);
            dl->AddRectFilledMultiColor(ImVec2(tx - gap - rule, mid - s), ImVec2(tx - gap, mid + s), U32(c, 0), U32(c, 0.6f), U32(c, 0.6f), U32(c, 0));
            dl->AddRectFilledMultiColor(ImVec2(tx + tw + gap, mid - s), ImVec2(tx + tw + gap + rule, mid + s), U32(c, 0.6f), U32(c, 0), U32(c, 0),
                U32(c, 0.6f));
        }
        return th + 8 * s;
    }
    if (line.style == "badge") {
        // A tinted pill with a dot: for events (helicopter called, you died...).
        const ImVec2 ts = g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, line.text.c_str());
        const float padX = 16 * s, padY = 4 * s, dot = 5 * s * line.size;
        const float w = ts.x + 2 * padX + dot * 2 + 10 * s, h = ts.y + 2 * padY;
        if (dl) {
            const ImVec4 c = line.color ? color : col::Accent;
            const ImVec2 a(x + (width - w) * 0.5f, y + 3 * s), b(a.x + w, a.y + h);
            dl->AddRectFilled(a, b, U32(c, 0.14f), h * 0.5f);
            dl->AddRect(a, b, U32(c, 0.5f), h * 0.5f, 0, 1.5f * s);
            dl->AddCircleFilled(ImVec2(a.x + padX + dot, a.y + h * 0.5f), dot, U32(c));
            dl->AddCircle(ImVec2(a.x + padX + dot, a.y + h * 0.5f), dot + 3 * s, U32(c, 0.3f), 0, 2 * s);
            dl->AddText(g_fonts.semibold, px, ImVec2(a.x + padX + dot * 2 + 10 * s, a.y + padY), U32(c), line.text.c_str());
        }
        return h + 6 * s;
    }
    if (line.style == "chips") {
        // Outlined pills that wrap onto as many rows as needed, each row centered.
        const float padX = 12 * s, padY = 3 * s, gap = 8 * s;
        const std::vector<std::string>& chips = line.chips.empty() ? std::vector<std::string>{ line.text } : line.chips;
        std::vector<std::vector<std::pair<const std::string*, float>>> rows(1);
        float rowW = 0, chipH = 0;
        for (const std::string& chip : chips) {
            const ImVec2 ts = g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, chip.c_str());
            const float w = ts.x + 2 * padX;
            chipH = ts.y + 2 * padY;
            if (!rows.back().empty() && rowW + gap + w > width) {
                rows.emplace_back();
                rowW = 0;
            }
            rowW += (rows.back().empty() ? 0 : gap) + w;
            rows.back().push_back({ &chip, w });
        }
        float cy = y + 4 * s;
        for (const auto& row : rows) {
            float total = 0;
            for (const auto& [chip, w] : row)
                total += w;
            total += gap * (row.size() - 1);
            float cx = x + (width - total) * 0.5f;
            if (dl) {
                const ImVec4 c = line.color ? color : col::Text;
                for (const auto& [chip, w] : row) {
                    dl->AddRectFilled(ImVec2(cx, cy), ImVec2(cx + w, cy + chipH), U32(c, 0.10f), chipH * 0.5f);
                    dl->AddRect(ImVec2(cx, cy), ImVec2(cx + w, cy + chipH), U32(c, 0.45f), chipH * 0.5f, 0, 1.2f * s);
                    dl->AddText(g_fonts.semibold, px, ImVec2(cx + padX, cy + padY), U32(c), chip->c_str());
                    cx += w + gap;
                }
            }
            cy += chipH + gap;
        }
        return cy - gap - y + 4 * s;
    }
    if (line.style == "meter") {
        // "Health 11" then a row of segments: just-gained ones glow, just-lost ones show as ghosts.
        const ImVec2 ts = g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, line.text.c_str());
        const int segments = std::clamp(static_cast<int>(std::lround(std::max(line.max, line.value))), 1, 30);
        const float rowW = std::min(width, 470 * s), gap = 4 * s, barH = 12 * s * line.size;
        const float barX = x + (width - rowW) * 0.5f + ts.x + 16 * s, barW = x + (width + rowW) * 0.5f - barX;
        const float segW = (barW - gap * (segments - 1)) / segments;
        const float h = std::max(ts.y, barH);
        if (dl) {
            const ImVec4 c = line.color ? color : col::Good;
            dl->AddText(g_fonts.semibold, px, ImVec2(x + (width - rowW) * 0.5f, y + (h - ts.y) * 0.5f), U32(c), line.text.c_str());
            const int filled = static_cast<int>(std::lround(line.value));
            const int changed = static_cast<int>(std::lround(std::fabs(line.change)));
            for (int i = 0; i < segments; ++i) {
                const ImVec2 a(barX + i * (segW + gap), y + (h - barH) * 0.5f), b(a.x + segW, a.y + barH);
                const bool on = i < filled;
                const bool gained = line.change > 0 && on && i >= filled - changed;
                const bool lost = line.change < 0 && !on && i < filled + changed;
                if (gained) {
                    dl->AddRectFilled(ImVec2(a.x - 2 * s, a.y - 2 * s), ImVec2(b.x + 2 * s, b.y + 2 * s), U32(col::Good, 0.25f), 4 * s);
                    dl->AddRectFilled(a, b, U32(col::Good), 3 * s);
                } else if (lost) {
                    dl->AddRectFilled(a, b, U32(col::Bad, 0.35f), 3 * s);
                    dl->AddRect(a, b, U32(col::Bad, 0.9f), 3 * s, 0, 1.5f * s);
                } else if (on) {
                    dl->AddRectFilled(a, b, U32(c), 3 * s);
                } else {
                    dl->AddRectFilled(a, b, U32(col::Line), 3 * s);
                }
            }
        }
        return h + 6 * s;
    }
    // Plain text; big lines (the timer) in bold with a soft glow behind.
    const bool big = line.size >= 1.5f;
    ImFont* font = big ? g_fonts.bold : g_fonts.regular;
    const ImVec2 ts = font->CalcTextSizeA(px, FLT_MAX, 0.0f, line.text.c_str());
    if (dl) {
        const ImVec2 at(x + (width - ts.x) * 0.5f, y);
        if (big) {
            // Rings of faint copies: wide and dim outside, a little stronger close in.
            const ImVec4 glow = line.color ? color : col::Accent;
            for (const float r : { 9.0f, 6.0f, 3.0f })
                for (int i = 0; i < 12; ++i) {
                    const float a = 6.2831853f * (i + r * 0.1f) / 12;
                    dl->AddText(font, px, ImVec2(at.x + std::cos(a) * r * s, at.y + std::sin(a) * r * s), U32(glow, 0.018f), line.text.c_str());
                }
        }
        dl->AddText(font, px, at, U32(color), line.text.c_str());
    }
    return big ? ts.y * 0.94f + 4 * s : ts.y;
}

// Groups of wrist lines, stacked and centered in `width`, separated by a short rule.
// Returns the height used; with `dl` null it only measures.
float DrawHudContent(const HudGroups& groups, ImDrawList* dl, ImVec2 p, float width, float scale)
{
    float y = p.y;
    bool first = true;
    for (const auto& [addon, lines] : groups) {
        if (!first) {
            if (dl)
                dl->AddLine(ImVec2(p.x + width * 0.25f, y + 9 * scale), ImVec2(p.x + width * 0.75f, y + 9 * scale), U32(col::Line), 2 * scale);
            y += 18 * scale;
        }
        first = false;
        g_buttonSink.addon = addon;
        g_prevWasButton = false;
        for (const addons::HudLine& line : *lines) {
            y += DrawHudLine(line, dl, p.x, y, width, scale);
            g_prevWasButton = line.style == "button";
        }
    }
    g_buttonSink.addon = nullptr;
    return y - p.y;
}

// One wrist-display card: soft glow, dark glassy body, edge (brighter and thicker while a
// hand can grab it / holds it) and a lit notch in the middle of the top edge.
void DrawHudCard(ImDrawList* dl, ImVec2 a, ImVec2 b, const Ui& ui)
{
    const ImVec4 edgeColor = ui.wristGrabbed ? col::Accent2 : col::Accent;
    const float radius = 30.0f;
    for (int i = 1; i <= 5; ++i) {
        const float g = 2.0f * i;
        dl->AddRect(ImVec2(a.x - g, a.y - g), ImVec2(b.x + g, b.y + g), U32(edgeColor, 0.03f * (6 - i) / 5), radius + g, 0, 2.5f);
    }
    dl->AddRectFilled(a, b, U32(ImVec4(0.035f, 0.04f, 0.055f, 0.78f)), radius); // see-through, like glass
    dl->AddRect(ImVec2(a.x + 4, a.y + 4), ImVec2(b.x - 4, b.y - 4), U32(ImVec4(1, 1, 1, 0.03f)), radius - 4, 0, 1.5f);
    // Grabbable (SteamVR menu open, other hand close) / held: a soft brighten, not a bold line.
    const float edge = ui.wristGrabbed ? 0.7f : ui.wristHot ? 0.4f : 0.14f;
    dl->AddRect(a, b, U32(edgeColor, edge), radius, 0, ui.wristGrabbed ? 2.5f : ui.wristHot ? 2.0f : 1.2f);
    const float cx = (a.x + b.x) * 0.5f, nw = 90.0f;
    dl->AddRectFilledMultiColor(ImVec2(cx - nw, a.y - 1.5f), ImVec2(cx, a.y + 1.5f), U32(col::Accent, 0), U32(col::Accent), U32(col::Accent),
        U32(col::Accent, 0));
    dl->AddRectFilledMultiColor(ImVec2(cx, a.y - 1.5f), ImVec2(cx + nw, a.y + 1.5f), U32(col::Accent2), U32(col::Accent2, 0), U32(col::Accent2, 0),
        U32(col::Accent2));
}

// `text` cut to fit `width` with an ellipsis.
std::string Ellipsize(ImFont* font, float px, const std::string& text, float width)
{
    if (font->CalcTextSizeA(px, FLT_MAX, 0.0f, text.c_str()).x <= width)
        return text;
    std::string s = text;
    while (!s.empty()) {
        while (!s.empty()) { // drop one whole UTF-8 character
            const unsigned char c = static_cast<unsigned char>(s.back());
            s.pop_back();
            if ((c & 0xC0) != 0x80)
                break;
        }
        while (!s.empty() && s.back() == ' ')
            s.pop_back();
        const std::string t = s + "\xE2\x80\xA6"; // …
        if (font->CalcTextSizeA(px, FLT_MAX, 0.0f, t.c_str()).x <= width)
            return t;
    }
    return "\xE2\x80\xA6";
}

// The little device pictures on the battery chips, centered on `c`, about `s` tall.
void DrawDeviceIcon(ImDrawList* dl, int kind, ImVec2 c, float s, ImU32 color)
{
    const float t = 2.2f;
    if (kind == 0) { // headset: visor with two lenses
        dl->AddRect(ImVec2(c.x - s * 0.75f, c.y - s * 0.38f), ImVec2(c.x + s * 0.75f, c.y + s * 0.38f), color, s * 0.3f, 0, t);
        dl->AddCircleFilled(ImVec2(c.x - s * 0.33f, c.y), s * 0.14f, color);
        dl->AddCircleFilled(ImVec2(c.x + s * 0.33f, c.y), s * 0.14f, color);
    } else if (kind == 1 || kind == 2) { // controller: grip under a tracking ring with L or R in it
        const ImVec2 ring(c.x, c.y - s * 0.12f);
        dl->AddRectFilled(ImVec2(c.x - s * 0.13f, ring.y + s * 0.3f), ImVec2(c.x + s * 0.13f, c.y + s * 0.62f), color, s * 0.13f);
        dl->AddCircle(ring, s * 0.42f, color, 24, t);
        const char* letter = kind == 1 ? "L" : "R";
        const float px = s * 0.62f;
        const ImVec2 ls = g_fonts.bold->CalcTextSizeA(px, FLT_MAX, 0.0f, letter);
        dl->AddText(g_fonts.bold, px, ImVec2(ring.x - ls.x * 0.5f, ring.y - ls.y * 0.5f), color, letter);
    } else { // tracker: puck
        dl->AddCircle(c, s * 0.45f, color, 20, t);
        dl->AddCircleFilled(c, s * 0.15f, color);
    }
}

// Media buttons: 0 previous, 1 play/pause, 2 next.
void DrawMediaButton(ImDrawList* dl, int which, ImVec2 c, float r, bool playing, bool enabled, bool hover, bool pressed)
{
    const ImVec4 tint = which == 1 ? col::Accent : col::Text;
    const float alpha = enabled ? 1.0f : 0.3f;
    if (which == 1)
        dl->AddCircleFilled(c, r, U32(col::Accent, (pressed ? 0.45f : hover ? 0.3f : 0.18f) * alpha), 40);
    else
        dl->AddCircleFilled(c, r, U32(col::Text, (pressed ? 0.25f : hover ? 0.14f : 0.06f) * alpha), 40);
    dl->AddCircle(c, r, U32(tint, (hover || pressed ? 0.9f : 0.45f) * alpha), 40, hover || pressed ? 3.0f : 1.8f);
    const ImU32 ic = U32(which == 1 ? col::Accent : col::Text, alpha);
    const float s = r * 0.36f;
    if (which == 1) {
        if (playing) { // pause: two bars
            dl->AddRectFilled(ImVec2(c.x - s * 0.8f, c.y - s), ImVec2(c.x - s * 0.25f, c.y + s), ic, 2);
            dl->AddRectFilled(ImVec2(c.x + s * 0.25f, c.y - s), ImVec2(c.x + s * 0.8f, c.y + s), ic, 2);
        } else { // play: triangle, nudged right so it looks centered
            dl->AddTriangleFilled(ImVec2(c.x - s * 0.6f, c.y - s), ImVec2(c.x - s * 0.6f, c.y + s), ImVec2(c.x + s, c.y), ic);
        }
    } else {
        const float m = which == 0 ? -1.0f : 1.0f; // previous points left
        dl->AddTriangleFilled(ImVec2(c.x - m * s * 0.7f, c.y - s * 0.85f), ImVec2(c.x - m * s * 0.7f, c.y + s * 0.85f),
            ImVec2(c.x + m * s * 0.45f, c.y), ic);
        dl->AddRectFilled(ImVec2(c.x + m * s * 0.5f - (m < 0 ? s * 0.22f : 0), c.y - s * 0.85f),
            ImVec2(c.x + m * s * 0.5f + (m > 0 ? s * 0.22f : 0), c.y + s * 0.85f), ic, 1);
    }
}

// SlimeVR's face (add-on button icon "@slimevr"), as in its logo: two happy eyes and the
// long mouth with its hook, drawn as strokes in `color` so it sits like the other buttons'
// icons. Centered on `c`, `w` wide.
void DrawSlimeIcon(ImDrawList* dl, ImVec2 c, float w, ImU32 color)
{
    const float k = w / 270.0f; // the logo is drawn in a 380-unit square; the face is 270 wide
    auto P = [&](float x, float y) { return ImVec2(c.x + (x - 191.0f) * k, c.y + (y - 191.0f) * k); };
    const float t = std::max(2.0f, w * 0.075f);
    const ImVec2 left[] = { P(73, 192), P(110, 153), P(149, 189) }, right[] = { P(209, 188), P(247, 153), P(283, 191) };
    dl->AddPolyline(left, 3, color, 0, t);
    dl->AddPolyline(right, 3, color, 0, t);
    // The mouth: three Bezier pieces (from the logo's path).
    dl->AddBezierCubic(P(56.9f, 253.7f), P(56.9f, 253.7f), P(187.5f, 222.6f), P(304.9f, 258.7f), color, t, 24);
    dl->AddBezierCubic(P(304.9f, 258.7f), P(318.3f, 262.9f), P(325.1f, 261.7f), P(324.9f, 250.7f), color, t, 12);
    dl->AddBezierCubic(P(324.9f, 250.7f), P(324.6f, 239.8f), P(326.8f, 124.7f), P(278.9f, 119.7f), color, t, 20);
}

// The watch card's content: time and date, what's playing with its buttons, batteries.
// Returns its height; with `dl` null it only measures. Records the buttons' rectangles.
float DrawWatch(Ui& ui, ImDrawList* dl, ImVec2 p, float width)
{
    const Ui::WatchState& w = ui.watch;
    float y = p.y;
    // Time, big; the date under it.
    const float timePx = 84, datePx = 25;
    const ImVec2 ts = g_fonts.bold->CalcTextSizeA(timePx, FLT_MAX, 0.0f, w.time.c_str());
    y -= timePx * 0.14f; // the font's line box has room for accents above the digits: skip it
    if (dl) {
        for (const float r : { 7.0f, 4.0f }) // the same soft glow as the add-ons' big numbers
            for (int i = 0; i < 12; ++i) {
                const float an = 6.2831853f * (i + r * 0.1f) / 12;
                dl->AddText(g_fonts.bold, timePx, ImVec2(p.x + std::cos(an) * r, y + std::sin(an) * r), U32(col::Accent, 0.02f), w.time.c_str());
            }
        dl->AddText(g_fonts.bold, timePx, ImVec2(p.x, y), U32(col::Text), w.time.c_str());
    }
    y += ts.y * 0.92f;
    const ImVec2 ds = g_fonts.regular->CalcTextSizeA(datePx, FLT_MAX, 0.0f, w.date.c_str());
    if (dl)
        dl->AddText(g_fonts.regular, datePx, ImVec2(p.x + 3, y), U32(col::Dim), w.date.c_str());
    y += ds.y * 0.85f;
    for (ImVec4& b : ui.watchButtons)
        b = ImVec4(0, 0, 0, 0);
    {
        // The performance card's button, at the time row's right end: bars, lit while open.
        const float r = 27;
        const ImVec2 c(p.x + width - r, (p.y + y) * 0.5f);
        ui.watchButtons[3] = ImVec4(c.x - r, c.y - r, c.x + r, c.y + r);
        // Add-ons' round buttons (watch.buttons), just left of it: pressing one calls the
        // add-on's on_button(id). Up to 3, in add-on order.
        float left = c.x - r; // the left edge of everything on this row's right end
        if (ui.addons) {
            int slot = 0;
            for (const auto& a : ui.addons->List()) {
                if (!a->enabled)
                    continue;
                for (const addons::WatchButton& b : a->buttons) {
                    if (slot >= 3)
                        break;
                    const ImVec2 bc(left - 12 - r, c.y);
                    left = bc.x - r;
                    ++slot;
                    if (!dl)
                        continue;
                    int index = -1;
                    if (b.enabled && !b.id.empty()) {
                        index = static_cast<int>(ui.addonButtons.size());
                        ui.addonButtons.push_back({ 0, ImVec4(bc.x - r - kHudX, bc.y - r, bc.x + r - kHudX, bc.y + r), a.get(), b.id });
                    }
                    const bool hover = index >= 0 && ui.AddonButtonLit(index), pressed = index >= 0 && ui.addonPress == index;
                    const bool gray = b.dim || !b.enabled;
                    const ImVec4 tint = gray ? col::Dim : b.color ? HudColor(b.color) : b.active ? col::Accent : col::Text;
                    const float fade = gray ? 0.55f : 1.0f;
                    dl->AddCircleFilled(bc, r, U32(tint, (pressed ? 0.4f : b.active ? 0.2f : hover ? 0.14f : 0.06f) * fade), 40);
                    dl->AddCircle(bc, r, U32(tint, (hover || pressed ? 0.9f : 0.45f) * fade), 40, hover || pressed ? 3.0f : 1.8f);
                    if (b.icon == "@slimevr") {
                        DrawSlimeIcon(dl, bc, 2 * r - 20, U32(tint, fade));
                        continue;
                    }
                    const float ip = b.icon.size() > 2 ? 20.0f : 28.0f;
                    const ImVec2 is = g_fonts.bold->CalcTextSizeA(ip, FLT_MAX, 0.0f, b.icon.c_str());
                    dl->AddText(g_fonts.bold, ip, ImVec2(bc.x - is.x * 0.5f, bc.y - is.y * 0.5f), U32(tint, fade), b.icon.c_str());
                }
            }
        }
        if (dl && !w.session.empty() && left - 16 - 110 > p.x + ts.x + 12) { // (hidden when the buttons crowd it)
            // Time in VR this session, right-aligned just left of the buttons:
            //   IN VR
            //   1h 23m
            const float labelPx = 15, valuePx = 28, right = left - 16;
            const float lw = SpacedTextWidth(g_fonts.semibold, labelPx, "IN VR", labelPx * 0.16f);
            const ImVec2 vs = g_fonts.semibold->CalcTextSizeA(valuePx, FLT_MAX, 0.0f, w.session.c_str());
            const float top = c.y - (labelPx * 1.25f + vs.y) * 0.5f;
            AddSpacedText(dl, g_fonts.semibold, labelPx, ImVec2(right - lw, top), U32(col::Dim), "IN VR", labelPx * 0.16f);
            dl->AddText(g_fonts.semibold, valuePx, ImVec2(right - vs.x, top + labelPx * 1.25f), U32(col::Text, 0.9f), w.session.c_str());
        }
        if (dl) {
            const bool open = ui.wrist.cards[kCardStats].open, hover = ui.watchHover == 3, pressed = ui.watchPress == 3;
            const ImVec4 tint = open ? col::Accent : col::Text;
            dl->AddCircleFilled(c, r, U32(tint, pressed ? 0.4f : open ? 0.2f : hover ? 0.14f : 0.06f), 40);
            dl->AddCircle(c, r, U32(tint, hover || pressed ? 0.9f : 0.45f), 40, hover || pressed ? 3.0f : 1.8f);
            const float bw = 5, gap = 4, base = c.y + 9;
            const float heights[3] = { 8, 18, 12 };
            for (int i = 0; i < 3; ++i) {
                const float x0 = c.x - (3 * bw + 2 * gap) * 0.5f + i * (bw + gap);
                dl->AddRectFilled(ImVec2(x0, base - heights[i]), ImVec2(x0 + bw, base), U32(tint), 1.5f);
            }
        }
    }

    // What's playing, with previous / play-pause / next.
    if (ui.wrist.media && w.media.available) {
        y += 14;
        if (dl)
            dl->AddLine(ImVec2(p.x, y), ImVec2(p.x + width, y), U32(col::Line), 1.5f);
        y += 16;
        const float r = 30, gap = 12, buttonsW = 6 * r + 2 * gap;
        const float textW = width - buttonsW - 20;
        const float appPx = 17, titlePx = 30, artistPx = 23;
        std::string app = w.media.app;
        for (char& c : app)
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        const std::string title = Ellipsize(g_fonts.semibold, titlePx, w.media.title.empty() ? "Unknown title" : w.media.title, textW);
        const std::string artist = Ellipsize(g_fonts.regular, artistPx, w.media.artist, textW);
        const float appH = app.empty() ? 0 : g_fonts.semibold->CalcTextSizeA(appPx, FLT_MAX, 0.0f, "A").y;
        const float titleH = g_fonts.semibold->CalcTextSizeA(titlePx, FLT_MAX, 0.0f, "A").y;
        const float artistH = artist.empty() ? 0 : g_fonts.regular->CalcTextSizeA(artistPx, FLT_MAX, 0.0f, "A").y;
        const float textH = appH + titleH + artistH, rowH = std::max(textH, 2 * r);
        if (dl) {
            float ty = y + (rowH - textH) * 0.5f;
            if (!app.empty()) {
                AddSpacedText(dl, g_fonts.semibold, appPx, ImVec2(p.x, ty), U32(col::Accent, 0.85f), app, appPx * 0.14f);
                ty += appH;
            }
            dl->AddText(g_fonts.semibold, titlePx, ImVec2(p.x, ty), U32(col::Text), title.c_str());
            ty += titleH;
            if (!artist.empty())
                dl->AddText(g_fonts.regular, artistPx, ImVec2(p.x, ty), U32(col::Dim), artist.c_str());
        }
        const bool enabled[3] = { w.media.canPrevious, w.media.canPlayPause, w.media.canNext };
        for (int i = 0; i < 3; ++i) {
            const ImVec2 c(p.x + width - buttonsW + r + i * (2 * r + gap), y + rowH * 0.5f);
            ui.watchButtons[i] = enabled[i] ? ImVec4(c.x - r, c.y - r, c.x + r, c.y + r) : ImVec4(0, 0, 0, 0);
            if (dl)
                DrawMediaButton(dl, i, c, r, w.media.playing, enabled[i], ui.watchHover == i, ui.watchPress == i);
        }
        y += rowH;
    }

    // Battery chips: device, level, a bar under it; a bolt while charging.
    if (ui.wrist.batteries && !w.batteries.empty()) {
        y += 18;
        const float px = 24, chipH = 46, padX = 14, iconW = 30, gap = 10;
        std::vector<float> widths;
        float total = 0;
        for (const Ui::Battery& b : w.batteries) {
            char t[16];
            snprintf(t, sizeof(t), "%.0f%%", b.level * 100.0f);
            const float cw = padX + iconW + 6 + g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, t).x + (b.charging ? 18 : 0) + padX;
            widths.push_back(cw);
            total += cw;
        }
        total += gap * (widths.size() - 1);
        const float scale = total > width ? width / total : 1.0f; // many trackers: shrink to one row
        float x = p.x + (width - total * scale) * 0.5f;
        for (size_t i = 0; i < w.batteries.size(); ++i) {
            const Ui::Battery& b = w.batteries[i];
            const float cw = widths[i] * scale, h = chipH * scale;
            const ImVec4 lc = b.charging ? col::Accent : b.level > 0.5f ? col::Good : b.level > 0.2f ? col::Warn : col::Bad;
            if (dl) {
                const ImVec2 a(x, y), z(x + cw, y + h);
                dl->AddRectFilled(a, z, U32(col::Line, 0.55f), h * 0.32f);
                // The level bar along the bottom, inside the chip's rounding.
                const float inset = h * 0.3f, by = z.y - 7 * scale;
                dl->AddRectFilled(ImVec2(a.x + inset, by), ImVec2(z.x - inset, by + 3 * scale), U32(col::Bg, 0.9f), 2);
                dl->AddRectFilled(ImVec2(a.x + inset, by), ImVec2(a.x + inset + (cw - 2 * inset) * std::clamp(b.level, 0.0f, 1.0f), by + 3 * scale),
                    U32(lc), 2);
                const float cy = y + (h - 6 * scale) * 0.5f;
                DrawDeviceIcon(dl, b.kind, ImVec2(x + (padX + iconW * 0.5f) * scale, cy), 22 * scale, U32(col::Text, 0.85f));
                char t[16];
                snprintf(t, sizeof(t), "%.0f%%", b.level * 100.0f);
                const float tpx = px * scale;
                const ImVec2 tsz = g_fonts.semibold->CalcTextSizeA(tpx, FLT_MAX, 0.0f, t);
                const float tx = x + (padX + iconW + 6) * scale;
                dl->AddText(g_fonts.semibold, tpx, ImVec2(tx, cy - tsz.y * 0.5f), U32(col::Text), t);
                if (b.charging) { // lightning bolt
                    const float bx = tx + tsz.x + 9 * scale, s = 8 * scale;
                    const ImVec2 pts[] = { { bx + s * 0.2f, cy - s }, { bx - s * 0.5f, cy + s * 0.15f }, { bx, cy + s * 0.15f },
                        { bx - s * 0.2f, cy + s }, { bx + s * 0.5f, cy - s * 0.15f }, { bx, cy - s * 0.15f } };
                    dl->AddConcavePolyFilled(pts, 6, U32(col::Accent));
                }
            }
            x += cw + gap * scale;
        }
        y += chipH * scale;
    }
    return y - p.y;
}

// The wrist display: its own window, rendered to its own texture (see RenderTo). The
// watch card (when on) is centered on kHudAnchorY, the point placed on your wrist; the
// add-ons' card goes under it (or there itself without the watch).
void DrawHudWindow(Ui& ui)
{
    ui.hudList = nullptr;
    ui.hudCards[0] = ui.hudCards[1] = ImVec4(0, 0, 0, 0);
    const HudGroups groups = WristContent(ui);
    const bool watch = ui.wrist.watch;
    if (groups.empty() && !watch) {
        for (ImVec4& b : ui.watchButtons)
            b = ImVec4(0, 0, 0, 0);
        return;
    }
    ImGui::SetNextWindowPos(ImVec2(kHudX, 0));
    ImGui::SetNextWindowSize(ImVec2(static_cast<float>(kHudWidth), static_cast<float>(kHudHeight)));
    ImGui::Begin("##hud", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNav);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ui.hudList = dl;
    // pad: room around the cards for their glow and the pointer's ring.
    const float pad = 26, inner = 26, W = static_cast<float>(kHudWidth), H = static_cast<float>(kHudHeight);
    const float contentW = W - 2 * (pad + inner);
    float next = -1; // where the next card starts
    if (watch) {
        const float innerY = 20; // tighter top and bottom than the sides
        const float h = DrawWatch(ui, nullptr, ImVec2(0, 0), contentW);
        const float top = kHudAnchorY - h * 0.5f - innerY;
        DrawHudCard(dl, ImVec2(kHudX + pad, top), ImVec2(kHudX + W - pad, top + h + 2 * innerY), ui);
        ui.hudCards[0] = ImVec4(pad, top, W - pad, top + h + 2 * innerY);
        DrawWatch(ui, dl, ImVec2(kHudX + pad + inner, top + innerY), contentW);
        next = top + h + 2 * innerY + 18;
    } else {
        for (ImVec4& b : ui.watchButtons)
            b = ImVec4(0, 0, 0, 0);
    }
    if (!groups.empty()) {
        float h = DrawHudContent(groups, nullptr, ImVec2(0, 0), contentW, 1.0f);
        const float avail = next < 0 ? 2 * (kHudAnchorY - pad - inner) : H - next - pad - 2 * inner;
        const float scale = h > avail ? avail / h : 1.0f; // shrink to fit
        h *= scale;
        const float top = next < 0 ? kHudAnchorY - h * 0.5f - inner : next;
        DrawHudCard(dl, ImVec2(kHudX + pad, top), ImVec2(kHudX + W - pad, top + h + 2 * inner), ui);
        ui.hudCards[1] = ImVec4(pad, top, W - pad, top + h + 2 * inner);
        g_buttonSink = { &ui, 0, ImVec2(kHudX, 0), nullptr }; // add-on buttons can be pressed
        DrawHudContent(groups, dl, ImVec2(kHudX + pad + inner, top + inner), contentW, scale);
        g_buttonSink = ButtonSink();
    }
    if (ui.cursorOn) {
        // The other controller's tip: a ring that closes in and brightens as it gets nearer,
        // around a dot; touching turns it solid.
        const ImVec2 c(kHudX + ui.cursor.x, ui.cursor.y);
        const float closeness = std::clamp(1.0f - ui.cursorDepth / kPointerRange, 0.0f, 1.0f); // 0 at the range's end, 1 touching
        const bool touching = ui.watchHover >= 0 || ui.AddonButtonLit(ui.addonHover[0]) || ui.AddonButtonLit(ui.addonHover[1]);
        const ImVec4 color = touching ? col::Accent2 : col::Accent;
        // Clipped to the card it's on, so it never spills past the card's edge.
        for (const ImVec4& r : ui.hudCards) {
            if (!(r.z > r.x && ui.cursor.x > r.x && ui.cursor.x < r.z && ui.cursor.y > r.y && ui.cursor.y < r.w))
                continue;
            dl->PushClipRect(ImVec2(kHudX + r.x, r.y), ImVec2(kHudX + r.z, r.w), true);
            const float ring = 24 - 14 * closeness;
            dl->AddCircleFilled(c, ring, U32(color, 0.10f + 0.15f * closeness), 32);
            dl->AddCircle(c, ring, U32(color, 0.45f + 0.5f * closeness), 32, 3.0f);
            dl->AddCircleFilled(c, touching ? 8.0f : 5.0f, U32(touching ? color : col::Text, 0.95f), 20);
            dl->PopClipRect();
            break;
        }
    }
    ImGui::End();
}

// Frame time against the frame budget: green under it, amber a bit over, red well over.
ImVec4 FrameColor(float ms, float budget)
{
    return budget <= 0 ? col::Text : ms <= budget ? col::Good : ms <= budget * 1.5f ? col::Warn : col::Bad;
}

// One bar per frame, scaled so the frame budget (dashed line) sits at 60% height.
void DrawFrameGraph(ImDrawList* dl, ImVec2 a, ImVec2 b, const std::vector<float>& v, float budget)
{
    dl->AddRectFilled(a, b, U32(col::Line, 0.35f), 6);
    if (v.empty())
        return;
    const float h = b.y - a.y, top = budget > 0 ? budget / 0.6f : *std::max_element(v.begin(), v.end());
    const float bw = (b.x - a.x) / 180.0f; // the probe keeps 180 frames
    float x = b.x - bw * v.size();
    for (const float ms : v) {
        const float bh = std::min(h, h * ms / std::max(top, 0.1f));
        dl->AddRectFilled(ImVec2(x, b.y - bh), ImVec2(x + std::max(1.0f, bw - 0.4f), b.y), U32(FrameColor(ms, budget), 0.85f));
        x += bw;
    }
    if (budget > 0) {
        const float by = b.y - h * 0.6f;
        for (float dx = a.x; dx < b.x; dx += 10)
            dl->AddLine(ImVec2(dx, by), ImVec2(std::min(dx + 5, b.x), by), U32(col::Text, 0.35f), 1.5f);
    }
}

// The performance card's content. Returns its height; with `dl` null it only measures.
float DrawStats(const Ui& ui, ImDrawList* dl, ImVec2 p, float width)
{
    const perf::Stats& s = ui.perf;
    const float budget = s.targetFps > 0 ? 1000.0f / s.targetFps : 0;
    float y = p.y;
    char t[96];
    // 51 fps                                    avg 60.1
    const float fpsPx = 58;
    const ImVec4 fpsColor = s.targetFps <= 0 || s.fps <= 0 ? col::Text
                            : s.fps >= s.targetFps * 0.95f ? col::Good
                            : s.fps >= s.targetFps * 0.75f ? col::Warn
                                                           : col::Bad;
    snprintf(t, sizeof(t), "%.0f", s.fps);
    const ImVec2 fs = g_fonts.bold->CalcTextSizeA(fpsPx, FLT_MAX, 0.0f, t);
    if (dl) {
        dl->AddText(g_fonts.bold, fpsPx, ImVec2(p.x, y - fpsPx * 0.12f), U32(fpsColor), t);
        dl->AddText(g_fonts.semibold, 24, ImVec2(p.x + fs.x + 8, y + fs.y * 0.5f - 14), U32(col::Dim), "fps");
        snprintf(t, sizeof(t), "avg %.1f", s.avgFps);
        const float tw = g_fonts.semibold->CalcTextSizeA(24, FLT_MAX, 0.0f, t).x;
        dl->AddText(g_fonts.semibold, 24, ImVec2(p.x + width - tw, y + fs.y * 0.5f - 14), U32(col::Dim), t);
    }
    y += fs.y * 0.82f;
    // GPU 53% 67°C   6.4 ms        CPU 43%   14.7 ms
    // [graph]                     [graph]
    const float gap = 20, colW = (width - gap) * 0.5f, graphH = 46, px = 23;
    for (int i = 0; i < 2; ++i) {
        const float x = p.x + i * (colW + gap);
        const float ms = i == 0 ? s.gpuMs : s.cpuMs;
        if (dl) {
            dl->AddText(g_fonts.semibold, px, ImVec2(x, y), U32(col::Dim), i == 0 ? "GPU" : "CPU");
            char load[32] = "";
            const float pct = i == 0 ? s.gpuLoad : s.cpuLoad;
            if (i == 0 && s.gpuLoad >= 0 && s.gpuTempC >= 0)
                snprintf(load, sizeof(load), "%.0f%%  %.0f\xC2\xB0" "C", s.gpuLoad, s.gpuTempC);
            else if (pct >= 0)
                snprintf(load, sizeof(load), "%.0f%%", pct);
            const float lx = x + g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, "GPU").x + 10;
            dl->AddText(g_fonts.semibold, px, ImVec2(lx, y), U32(i == 0 && s.gpuTempC >= 83 ? col::Warn : col::Text), load);
            snprintf(t, sizeof(t), "%.1f ms", ms);
            const float tw = g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, t).x;
            dl->AddText(g_fonts.semibold, px, ImVec2(x + colW - tw, y), U32(FrameColor(ms, budget)), t);
            DrawFrameGraph(dl, ImVec2(x, y + px + 6), ImVec2(x + colW, y + px + 6 + graphH), i == 0 ? s.gpuHistory : s.cpuHistory, budget);
        }
    }
    y += px + 6 + graphH + 14;
    // Two columns of label / value rows.
    auto pair = [&](int column, float rowY, const char* label, const char* value, const ImVec4& color) {
        if (!dl)
            return;
        const float x = p.x + column * (colW + gap);
        dl->AddText(g_fonts.regular, px, ImVec2(x, rowY), U32(col::Dim), label);
        const float tw = g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, value).x;
        dl->AddText(g_fonts.semibold, px, ImVec2(x + colW - tw, rowY), U32(color), value);
    };
    const float rowH = 30;
    char a[48], b[48];
    if (s.vramTotalGb > 0)
        snprintf(a, sizeof(a), "%.1f / %.1f GB", s.vramUsedGb, s.vramTotalGb);
    else
        snprintf(a, sizeof(a), "-");
    snprintf(b, sizeof(b), "%.1f / %.1f GB", s.ramUsedGb, s.ramTotalGb);
    pair(0, y, "VRAM", a, s.vramTotalGb > 0 && s.vramUsedGb > s.vramTotalGb * 0.92f ? col::Warn : col::Text);
    pair(1, y, "RAM", b, s.ramTotalGb > 0 && s.ramUsedGb > s.ramTotalGb * 0.9f ? col::Warn : col::Text);
    y += rowH;
    snprintf(a, sizeof(a), "%u", s.dropped);
    snprintf(b, sizeof(b), "%.1f%%", s.reprojectedPct);
    pair(0, y, "Dropped", a, s.dropped > 0 ? col::Warn : col::Text);
    pair(1, y, "Reprojected", b, col::Text);
    y += rowH - 6;
    return y - p.y;
}

// A card's header: TITLE ............ info  [pop out / back to wrist] [close]
// Returns its height; records the buttons (window-relative) in `view`.
float DrawCardHeader(Ui& ui, int kind, ImDrawList* dl, ImVec2 p, float width, ImVec2 origin)
{
    const float labelPx = 17, r = 17, gap = 8;
    char info[48] = "";
    std::string title = "PERFORMANCE";
    if (kind == kCardStats && ui.perf.targetFps > 0)
        snprintf(info, sizeof(info), "%.0f Hz", ui.perf.targetFps);
    if (kind >= kCardAddon) {
        const addons::Panel* p = ui.addons ? ui.addons->PanelAt(kind - kCardAddon).panel : nullptr;
        title = p ? p->title : "";
        for (char& c : title)
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    Ui::CardView& view = ui.cards[kind];
    const bool floating = ui.wrist.cards[kind].floating;
    const float cy = p.y + r - 4;
    for (int i = 0; i < 2; ++i) {
        const ImVec2 c(p.x + width - r - (1 - i) * (2 * r + gap), cy); // [0] pop/attach, [1] close (rightmost)
        view.buttons[i] = ImVec4(c.x - r - origin.x, c.y - r - origin.y, c.x + r - origin.x, c.y + r - origin.y);
        if (!dl)
            continue;
        const bool hover = view.hover == i, pressed = view.press == i;
        dl->AddCircleFilled(c, r, U32(col::Text, pressed ? 0.3f : hover ? 0.16f : 0.06f), 28);
        dl->AddCircle(c, r, U32(col::Text, hover || pressed ? 0.85f : 0.35f), 28, hover || pressed ? 2.5f : 1.5f);
        const ImU32 ic = U32(col::Text, 0.9f);
        if (i == 1) { // close: x
            dl->AddLine(ImVec2(c.x - 6, c.y - 6), ImVec2(c.x + 6, c.y + 6), ic, 2.2f);
            dl->AddLine(ImVec2(c.x - 6, c.y + 6), ImVec2(c.x + 6, c.y - 6), ic, 2.2f);
        } else if (!floating) { // pop out: a frame with an arrow leaving it up and right
            dl->AddRect(ImVec2(c.x - 7, c.y - 3), ImVec2(c.x + 3, c.y + 7), ic, 2, 0, 2.0f);
            dl->AddLine(ImVec2(c.x - 1, c.y + 1), ImVec2(c.x + 7, c.y - 7), ic, 2.2f);
            dl->AddLine(ImVec2(c.x + 1, c.y - 7), ImVec2(c.x + 7, c.y - 7), ic, 2.2f);
            dl->AddLine(ImVec2(c.x + 7, c.y - 7), ImVec2(c.x + 7, c.y - 1), ic, 2.2f);
        } else { // back to the wrist: an arrow down into a bar
            dl->AddLine(ImVec2(c.x, c.y - 7), ImVec2(c.x, c.y + 3), ic, 2.2f);
            dl->AddLine(ImVec2(c.x - 5, c.y - 2), ImVec2(c.x, c.y + 3), ic, 2.2f);
            dl->AddLine(ImVec2(c.x + 5, c.y - 2), ImVec2(c.x, c.y + 3), ic, 2.2f);
            dl->AddLine(ImVec2(c.x - 7, c.y + 7), ImVec2(c.x + 7, c.y + 7), ic, 2.2f);
        }
    }
    if (dl) {
        AddSpacedText(dl, g_fonts.semibold, labelPx, ImVec2(p.x, cy - labelPx * 0.6f), U32(col::Dim), title, labelPx * 0.16f);
        if (info[0]) {
            const float tw = g_fonts.semibold->CalcTextSizeA(labelPx, FLT_MAX, 0.0f, info).x;
            dl->AddText(g_fonts.semibold, labelPx, ImVec2(p.x + width - 2 * (2 * r + gap) - tw, cy - labelPx * 0.6f), U32(col::Dim), info);
        }
    }
    return 2 * r + 10;
}

// One watch card: its own window off to the side (kCardY), rendered to its own texture and
// overlay (see RenderTo, RunOverlay). The card sits at the texture's bottom edge, so the
// overlay can be placed with that edge just above the watch.
void DrawCardWindow(Ui& ui, int kind)
{
    Ui::CardView& view = ui.cards[kind];
    view.list = nullptr;
    view.rect = ImVec4(0, 0, 0, 0);
    if (!ui.wrist.watch || !ui.wrist.cards[kind].open)
        return;
    const ImVec2 origin(kCardX[kind], kCardY[kind]);
    ImGui::SetNextWindowPos(origin);
    ImGui::SetNextWindowSize(ImVec2(static_cast<float>(kStatsWidth), static_cast<float>(kStatsHeight)));
    ImGui::Begin(kind == kCardStats ? "##card_stats" : kind == kCardAddon ? "##card_addon" : kind == kCardAddon + 1 ? "##card_addon2" : "##card_addon3", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNav);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    view.list = dl;
    const float pad = 26, inner = 26, W = static_cast<float>(kStatsWidth), H = static_cast<float>(kStatsHeight);
    const float contentW = W - 2 * (pad + inner);
    const addons::Host::SlotPanel slotPanel = kind >= kCardAddon && ui.addons ? ui.addons->PanelAt(kind - kCardAddon) : addons::Host::SlotPanel{};
    addons::Addon* addon = slotPanel.addon;
    const int slot = std::max(0, kind - kCardAddon);
    auto body = [&](ImDrawList* d, ImVec2 at) {
        if (kind == kCardStats)
            return DrawStats(ui, d, at, contentW);
        if (!addon)
            return 0.0f;
        g_buttonSink = { &ui, kind, origin, nullptr }; // its buttons press like the wrist's
        const float h = DrawHudContent({ { addon, &slotPanel.panel->lines } }, d, at, contentW, 1.0f);
        g_buttonSink = ButtonSink();
        return h;
    };
    const float headH = DrawCardHeader(ui, kind, nullptr, ImVec2(0, 0), contentW, ImVec2(0, 0));
    // The card can't be taller than its texture: an add-on panel with more lines than fit
    // scrolls (the stick, while you point at it).
    float bodyH = body(nullptr, ImVec2(0, 0)), scroll = 0;
    if (kind >= kCardAddon) {
        const float room = H - pad - 2 * inner - headH;
        ui.addonScrollMax[slot] = std::max(0.0f, bodyH - room);
        ui.addonScroll[slot] = std::clamp(ui.addonScroll[slot], 0.0f, ui.addonScrollMax[slot]);
        scroll = ui.addonScroll[slot];
        bodyH = std::min(bodyH, room);
    }
    const float h = headH + bodyH;
    // On the wrist it sits at the bottom edge (just above the watch); floating, in the
    // middle, so resizing (which scales around the middle) grows it in place.
    const bool floating = ui.wrist.cards[kind].floating;
    const float bottom = floating ? origin.y + (H + h) * 0.5f + inner : origin.y + H - pad, top = bottom - h - 2 * inner;
    DrawHudCard(dl, ImVec2(origin.x + pad, top), ImVec2(origin.x + W - pad, bottom), ui);
    view.rect = ImVec4(pad, top - origin.y, W - pad, bottom - origin.y);
    DrawCardHeader(ui, kind, dl, ImVec2(origin.x + pad + inner, top + inner), contentW, origin);
    const ImVec2 bodyAt(origin.x + pad + inner, top + inner + headH);
    if (kind >= kCardAddon && ui.addonScrollMax[slot] > 0) {
        dl->PushClipRect(bodyAt, ImVec2(bodyAt.x + contentW, bodyAt.y + bodyH), true);
        body(dl, ImVec2(bodyAt.x, bodyAt.y - scroll));
        dl->PopClipRect();
        // A thin scroll bar down the card's right edge.
        const float trackX = origin.x + W - pad - 11, full = bodyH + ui.addonScrollMax[slot];
        const float thumb = std::max(24.0f, bodyH * bodyH / full);
        const float thumbY = bodyAt.y + (bodyH - thumb) * (scroll / ui.addonScrollMax[slot]);
        dl->AddRectFilled(ImVec2(trackX - 2, bodyAt.y), ImVec2(trackX + 2, bodyAt.y + bodyH), U32(col::Text, 0.08f), 2.0f);
        dl->AddRectFilled(ImVec2(trackX - 3, thumbY), ImVec2(trackX + 3, thumbY + thumb), U32(col::Accent, 0.8f), 3.0f);
    } else {
        body(dl, bodyAt);
    }
    for (int h = 0; h < 2; ++h) { // each hand's pointer, as on the watch
        if (!view.cursorOn[h])
            continue;
        const ImVec2 c(origin.x + view.cursor[h].x, origin.y + view.cursor[h].y);
        const float range = ui.wrist.cards[kind].floating ? kFloatRange : kPointerRange;
        const float closeness = std::clamp(1.0f - view.cursorDepth[h] / range, 0.0f, 1.0f);
        const int ab = ui.addonHover[h];
        const bool onButton = view.handHover[h] >= 0 || (ab >= 0 && ab < static_cast<int>(ui.addonButtons.size()) && ui.addonButtons[ab].surface == kind);
        const ImVec4 color = onButton ? col::Accent2 : col::Accent;
        const float ring = 22 - 12 * closeness;
        dl->PushClipRect(ImVec2(origin.x + view.rect.x, origin.y + view.rect.y), ImVec2(origin.x + view.rect.z, origin.y + view.rect.w), true);
        dl->AddCircleFilled(c, ring, U32(color, 0.10f + 0.15f * closeness), 32);
        dl->AddCircle(c, ring, U32(color, 0.45f + 0.5f * closeness), 32, 3.0f);
        dl->AddCircleFilled(c, onButton ? 7.0f : 5.0f, U32(onButton ? color : col::Text, 0.95f), 20);
        dl->PopClipRect(); // never past the card's edge
    }
    ImGui::End();
}

WristSettings LoadWrist(const std::filesystem::path& folder)
{
    WristSettings w;
    for (int k = kCardAddon; k < kCardCount; ++k)
        w.cards[k].floating = true; // add-on panels open in front of you unless sent to the wrist
    std::ifstream f(folder / "wrist.ini");
    for (std::string line; std::getline(f, line);) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string k = line.substr(0, eq);
        const float v = std::strtof(line.c_str() + eq + 1, nullptr);
        if (k == "hand") w.hand = v > 0.5f ? 1.0f : 0.0f;
        else if (k == "size") w.size = std::clamp(v, 5.0f, 25.0f);
        else if (k == "along") w.along = std::clamp(v, -5.0f, 30.0f);
        else if (k == "up") w.up = std::clamp(v, -10.0f, 15.0f);
        else if (k == "side") w.side = std::clamp(v, -10.0f, 10.0f);
        else if (k == "tilt") w.tilt = std::clamp(v, 0.0f, 90.0f);
        else if (k == "watch") w.watch = v > 0.5f;
        else if (k == "media") w.media = v > 0.5f;
        else if (k == "batteries") w.batteries = v > 0.5f;
        else if (k == "look_to_show") w.lookToShow = v > 0.5f;
        else if (k == "stats") w.cards[0].open = v > 0.5f; // (before cards had their own keys)
        else if (k.rfind("card", 0) == 0 && k.size() > 5 && k[4] >= '0' && k[4] - '0' < kCardCount) {
            WristSettings::Card& c = w.cards[k[4] - '0'];
            const std::string field = k.substr(6); // "card0_open" -> "open"
            if (field == "open") c.open = v > 0.5f;
            else if (field == "floating") c.floating = v > 0.5f;
            else if (field == "width") c.width = std::clamp(v, 0.12f, 2.5f);
            else if (field == "pose") {
                float* m = &c.pose[0][0];
                if (std::sscanf(line.c_str() + eq + 1, "%f %f %f %f %f %f %f %f %f %f %f %f", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5],
                        &m[6], &m[7], &m[8], &m[9], &m[10], &m[11]) != 12)
                    c.floating = false;
            }
        }
        else if (k == "pose") {
            float* m = &w.pose[0][0];
            w.custom = std::sscanf(line.c_str() + eq + 1, "%f %f %f %f %f %f %f %f %f %f %f %f", &m[0], &m[1], &m[2], &m[3], &m[4],
                           &m[5], &m[6], &m[7], &m[8], &m[9], &m[10], &m[11]) == 12;
        }
    }
    return w;
}

void SaveWrist(const std::filesystem::path& folder, const WristSettings& w)
{
    std::ofstream f(folder / "wrist.ini");
    f << "# FragmentsVR wrist display (set on the Add-ons page)\n"
      << "hand=" << w.hand << "\nsize=" << w.size << "\nalong=" << w.along << "\nup=" << w.up << "\nside=" << w.side
      << "\ntilt=" << w.tilt << "\nwatch=" << w.watch << "\nmedia=" << w.media << "\nbatteries=" << w.batteries
      << "\nlook_to_show=" << w.lookToShow << "\n";
    for (int i = 0; i < kCardCount; ++i) {
        const WristSettings::Card& c = w.cards[i];
        f << "card" << i << "_open=" << c.open << "\ncard" << i << "_floating=" << c.floating << "\ncard" << i << "_width=" << c.width
          << "\ncard" << i << "_pose=";
        for (int r = 0; r < 3; ++r)
            for (int col = 0; col < 4; ++col)
                f << c.pose[r][col] << (r == 2 && col == 3 ? "\n" : " ");
    }
    if (w.custom) {
        f << "pose=";
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c)
                f << w.pose[r][c] << (r == 2 && c == 3 ? "\n" : " ");
    }
}

// Rigid transforms (rotation + translation) as OpenVR 3x4 matrices.
vr::HmdMatrix34_t Mul(const vr::HmdMatrix34_t& a, const vr::HmdMatrix34_t& b)
{
    vr::HmdMatrix34_t m{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c)
            m.m[r][c] = a.m[r][0] * b.m[0][c] + a.m[r][1] * b.m[1][c] + a.m[r][2] * b.m[2][c];
        m.m[r][3] += a.m[r][3];
    }
    return m;
}

vr::HmdMatrix34_t Inverse(const vr::HmdMatrix34_t& a)
{
    vr::HmdMatrix34_t m{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            m.m[r][c] = a.m[c][r];
    for (int r = 0; r < 3; ++r)
        m.m[r][3] = -(m.m[r][0] * a.m[0][3] + m.m[r][1] * a.m[1][3] + m.m[r][2] * a.m[2][3]);
    return m;
}

// The same placement on the other wrist: mirrored left/right.
void MirrorPose(float p[3][4])
{
    p[0][1] = -p[0][1];
    p[0][2] = -p[0][2];
    p[1][0] = -p[1][0];
    p[2][0] = -p[2][0];
    p[0][3] = -p[0][3];
}

// Wrist display pose relative to the controller (+Z toward you, +Y up): tilted back by
// `tilt` around X so it faces up toward your eyes.
vr::HmdMatrix34_t WristTransform(const WristSettings& w)
{
    if (w.custom) {
        vr::HmdMatrix34_t m;
        std::memcpy(m.m, w.pose, sizeof(m.m));
        return m;
    }
    const float a = -w.tilt * 3.14159265f / 180.0f, c = std::cos(a), sn = std::sin(a);
    const float side = (w.hand > 0.5f ? -1.0f : 1.0f) * w.side / 100.0f;
    return { { { 1, 0, 0, side }, { 0, c, -sn, w.up / 100.0f }, { 0, sn, c, w.along / 100.0f } } };
}

// The overlay itself: shifted so its first card (kHudAnchorY), not the texture's middle,
// sits where WristTransform says.
vr::HmdMatrix34_t HudOverlayTransform(const WristSettings& w)
{
    const float metersPerPixel = w.size / 100.0f / kHudWidth;
    const float up = (kHudHeight * 0.5f - kHudAnchorY) * metersPerPixel; // the anchor, above the middle
    const vr::HmdMatrix34_t shift = { { { 1, 0, 0, 0 }, { 0, 1, 0, -up }, { 0, 0, 1, 0 } } };
    return Mul(WristTransform(w), shift);
}

// The performance card's overlay: same plane and scale as the wrist display, placed so its
// card (at the bottom of its texture) ends just above the watch card, whose top edge is
// `watchTop` pixels down the wrist display's texture.
vr::HmdMatrix34_t StatsOverlayTransform(const WristSettings& w, float watchTop)
{
    const float metersPerPixel = w.size / 100.0f / kHudWidth; // the same for both textures (same pixel width)
    const float centerPx = watchTop - 12 + 26 - kStatsHeight * 0.5f; // in the wrist display's pixels
    const float up = (kHudHeight * 0.5f - centerPx) * metersPerPixel;
    const vr::HmdMatrix34_t shift = { { { 1, 0, 0, 0 }, { 0, 1, 0, up }, { 0, 0, 1, 0.001f } } }; // (a hair in front)
    return Mul(HudOverlayTransform(w), shift);
}

// A labeled slider in the settings pages' style: label left, value right, track below.
bool WristSlider(const char* label, float* v, float mn, float mx, float def, const char* fmt, float width)
{
    ImGui::BeginGroup();
    ImGui::PushID(label);
    // Label and value drawn directly: as ImGui text they'd shift with the line's baseline
    // when two sliders sit side by side.
    char value[32];
    snprintf(value, sizeof(value), fmt, *v);
    const float px = g_fonts.base * 0.9f;
    const ImVec2 top = ImGui::GetCursorScreenPos();
    const float vw = g_fonts.semibold->CalcTextSizeA(px, FLT_MAX, 0.0f, value).x;
    ImGui::GetWindowDrawList()->AddText(g_fonts.semibold, px, top, U32(col::Text), label);
    ImGui::GetWindowDrawList()->AddText(g_fonts.semibold, px, ImVec2(top.x + width - vw, top.y), U32(col::Accent), value);
    ImGui::Dummy(ImVec2(width, px * 1.3f));
    ImGui::SetNextItemWidth(width);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_SliderGrab, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, ImVec4(0, 0, 0, 0));
    const bool changed = ImGui::SliderFloat("##v", v, mn, mx, "");
    ImGui::PopStyleColor(5);
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    const float knob = 11 * S(), cy = (a.y + b.y) * 0.5f, x0 = a.x + knob, x1 = b.x - knob, th = 3 * S();
    const float t = std::clamp((*v - mn) / (mx - mn), 0.0f, 1.0f), kx = x0 + (x1 - x0) * t;
    const ImVec4 end = Mix(col::Accent, col::Accent2, t);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(x0 - th, cy - th), ImVec2(x1 + th, cy + th), U32(ImVec4(0.16f, 0.18f, 0.23f, 1)), th);
    GradientBar(dl, ImVec2(x0 - th, cy - th), ImVec2(kx + th, cy + th), col::Accent, end);
    const float dx = x0 + (x1 - x0) * (def - mn) / (mx - mn); // tick at the default
    dl->AddRectFilled(ImVec2(dx - 1 * S(), cy + th + 5 * S()), ImVec2(dx + 1 * S(), cy + th + 10 * S()), U32(col::Dim, 0.6f));
    if (ImGui::IsItemHovered() || ImGui::IsItemActive())
        dl->AddCircleFilled(ImVec2(kx, cy), knob + 8 * S(), U32(end, 0.25f), 32);
    dl->AddCircleFilled(ImVec2(kx, cy), knob, U32(col::Text), 32);
    dl->AddCircleFilled(ImVec2(kx, cy), knob - 4.5f * S(), U32(end), 32);
    ImGui::PopID();
    ImGui::EndGroup();
    return changed;
}

void WristCard(Ui& ui, float width)
{
    WristSettings& w = ui.wrist;
    const WristSettings before = w;
    BeginCard("wrist", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    CardLabel("PLACEMENT");
    Text(g_fonts.semibold, g_fonts.base, col::Text, "Hand");
    if (Segmented({ "Left", "Right" }, &w.hand, inner) && w.custom)
        MirrorPose(w.pose); // keep your placement, on the other wrist
    ImGui::Dummy(ImVec2(0, 8 * S()));
    // One row as tall as the switch; the labels sit in its middle.
    const float previewTop = ImGui::GetCursorPosY(), previewH = 28 * S();
    ImGui::SetCursorPosY(CenteredY(previewTop, previewH, LineHeightOf(g_fonts.semibold, g_fonts.base)));
    Text(g_fonts.semibold, g_fonts.base, col::Text, "Preview");
    ImGui::SameLine(0, 10 * S());
    ImGui::SetCursorPosY(CenteredY(previewTop, previewH, LineHeightOf(g_fonts.regular, g_fonts.base * 0.85f)));
    Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim, "With the watch off: shows a sample while you line it up.");
    ImGui::SameLine(inner - 50 * S());
    ImGui::SetCursorPosY(previewTop);
    Switch("preview", &w.preview);
    ImGui::Dummy(ImVec2(0, 10 * S()));

    const float gap = 40 * S(), colW = (inner - gap) * 0.5f;
    const WristSettings def;
    WristSlider("Size", &w.size, 5, 25, def.size, "%.0f cm", colW);
    ImGui::SameLine(0, gap);
    ImGui::BeginGroup();
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + colW);
    Text(g_fonts.semibold, g_fonts.base * 0.9f, col::Text, "Move it by hand");
    Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim,
        "With the SteamVR menu open, reach over with your other hand, hold grip on the watch and move or turn it. Let go to keep it there.");
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, 4 * S()));
    if (GhostButton("Reset position")) {
        WristSettings fresh; // only the position resets
        fresh.hand = w.hand;
        fresh.size = w.size;
        fresh.preview = w.preview;
        fresh.watch = w.watch;
        fresh.media = w.media;
        fresh.batteries = w.batteries;
        fresh.lookToShow = w.lookToShow;
        std::copy(std::begin(w.cards), std::end(w.cards), std::begin(fresh.cards));
        w = fresh;
    }
    ImGui::EndGroup();
    EndCard();
    const bool placed = before.hand != w.hand || before.size != w.size || before.custom != w.custom ||
                        std::memcmp(before.pose, w.pose, sizeof(w.pose)) != 0;
    if (placed || before.preview != w.preview)
        ++ui.wristVersion;
    if (placed && ui.addons)
        SaveWrist(ui.addons->Folder(), w);
}

void DrawWatchPage(Ui& ui, float width)
{
    WristSettings& w = ui.wrist;
    const WristSettings before = w;
    BeginCard("watch", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    CardLabel("WATCH");
    auto row = [&](const char* id, const char* title, const char* detail, bool* value, bool enabled) {
        ImGui::BeginDisabled(!enabled);
        const float y = ImGui::GetCursorPosY();
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner - 80 * S());
        Text(g_fonts.semibold, g_fonts.base, enabled ? col::Text : col::Dim, title);
        Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim, detail);
        ImGui::PopTextWrapPos();
        const float after = ImGui::GetCursorPosY();
        const float textH = after - y - ImGui::GetStyle().ItemSpacing.y; // title + detail, without the gap below
        ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + inner - 50 * S(), CenteredY(y, textH, 28 * S())));
        Switch(id, value);
        ImGui::SetCursorPosY(std::max(after, ImGui::GetCursorPosY()) + 10 * S());
        ImGui::Dummy(ImVec2(0, 0)); // (ImGui wants an item after moving the cursor)
        ImGui::EndDisabled();
    };
    row("watch", "Watch", "Time and date on your wrist. Add-ons show under it.", &w.watch, true);
    row("media", "Media",
        "What's playing on the PC (Spotify, browsers, anything in Windows' media controls), with previous, play/pause and "
        "next. Point your other controller at a button and pull the trigger.",
        &w.media, w.watch);
    row("batteries", "Batteries", "Headset, controllers and trackers that report their battery to SteamVR.", &w.batteries, w.watch);
    row("look", "Only when you look at it",
        "Fades in as you turn your wrist toward you. Always shown while the SteamVR menu is open, so you can move it.", &w.lookToShow,
        true);
    EndCard();
    if (before.watch != w.watch || before.media != w.media || before.batteries != w.batteries || before.lookToShow != w.lookToShow) {
        ++ui.wristVersion;
        if (ui.addons)
            SaveWrist(ui.addons->Folder(), w);
    }
    ImGui::Dummy(ImVec2(0, 4 * S()));
    WristCard(ui, width);
}

// The add-on store: free add-ons from the FragmentsVR repository. Get / Update downloads one into the add-ons folder.
void StoreCard(addons::Host& host, float width)
{
    if (g_store.Get().state == Store::State::Idle)
        g_store.Refresh(); // the first time the page is looked at
    const Store::Snapshot s = g_store.Get();
    BeginCard("addonstore", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    const float headY = ImGui::GetCursorPosY();
    CardLabel("ADD-ON STORE");
    const float after0 = ImGui::GetCursorPosY();
    ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + inner - 78 * S(), headY - 4 * S()));
    if (GhostButton("Refresh", ImVec2(12, 4)))
        g_store.Refresh();
    ImGui::SetCursorPosY(after0);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner - 90 * S());
    if (s.state == Store::State::Loading || (s.state == Store::State::Idle)) {
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim, "Loading the list...");
    } else if (s.state == Store::State::Failed) {
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Warn, ("Could not load the store: " + s.error).c_str());
    } else {
        Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim,
            "Free. Each add-on is checked against the checksum in the list before it goes in your add-ons folder. "
            "An update keeps your old copy as a .bak file.");
    }
    if (!s.message.empty()) {
        Text(g_fonts.semibold, g_fonts.base * 0.9f, s.messageBad ? col::Bad : col::Good, s.message.c_str());
    }
    ImGui::PopTextWrapPos();
    for (const StoreEntry& e : s.entries) {
        const addons::Addon* mine = nullptr;
        for (const auto& a : host.List())
            if (_stricmp(a->fileName.c_str(), e.file.c_str()) == 0)
                mine = a.get();
        const bool update = mine && Updater::IsNewer(e.version, mine->version.empty() ? "0" : mine->version);
        ImGui::Dummy(ImVec2(0, 0));
        ImGui::PushID(e.file.c_str());
        const float y = ImGui::GetCursorPosY();
        Text(g_fonts.semibold, g_fonts.base * 1.05f, col::Text, e.name.c_str());
        if (!e.version.empty()) {
            ImGui::SameLine(0, 10 * S());
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 3 * S());
            Tag(("v" + e.version).c_str(), col::Dim);
        }
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner - 130 * S());
        Text(g_fonts.regular, g_fonts.base * 0.88f, col::Dim, e.description.c_str());
        ImGui::PopTextWrapPos();
        const float after = ImGui::GetCursorPosY();
        ImGui::SetCursorPos(ImVec2(inner - 100 * S() + ImGui::GetStyle().WindowPadding.x * 0, y));
        const bool busy = s.busyFile == e.file;
        if (busy) {
            Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim, "Downloading...");
        } else if (mine && !update) {
            Text(g_fonts.semibold, g_fonts.base * 0.85f, col::Good, "Installed");
        } else if (GhostButton(update ? "Update" : "Get", ImVec2(14, 5))) {
            g_store.Install(e, host.Folder());
        }
        ImGui::SetCursorPosY(std::max(after, ImGui::GetCursorPosY()));
        ImGui::Dummy(ImVec2(0, 0)); // (ImGui wants an item after moving the cursor)
        ImGui::PopID();
    }
    EndCard();
    ImGui::Dummy(ImVec2(0, 4 * S()));
}

void DrawAddonsPage(Ui& ui, float width)
{
    if (!ui.addons) {
        Text(g_fonts.regular, g_fonts.base, col::Dim, "Add-ons run in the SteamVR panel.");
        return;
    }
    addons::Host& host = *ui.addons;
    BeginCard("addons_intro", width);
    CardLabel("ADD-ONS");
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
    Text(g_fonts.regular, g_fonts.base, col::Text,
        "Small Lua scripts that show things on your wrist. Some read a game's log (the VRChat add-on does), others build on what those find. "
        "Put .lua files in the add-ons folder: changes load right away. What they show appears under the watch "
        "(placed on the Watch page).");
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, 6 * S()));
    if (GhostButton("Open add-ons folder"))
        ShellExecuteW(nullptr, L"open", host.Folder().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (ImGui::IsItemHovered())
        Hint("Opens it on the desktop. README.md in there explains how to write your own.");
    ImGui::SameLine(0, 12 * S());
    const bool reload = GhostButton("Reload all");
    ImGui::SameLine(0, 18 * S());
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 10 * S());
    std::string following;
    for (const std::string& line : host.SourceStatus())
        following += (following.empty() ? "" : "   ") + line;
    if (following.empty())
        following = "No add-on is following a log right now.";
    Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim, following.c_str());
    EndCard();
    ImGui::Dummy(ImVec2(0, 4 * S()));
    StoreCard(host, width);

    if (host.List().empty()) {
        ImGui::Dummy(ImVec2(0, 4 * S()));
        Text(g_fonts.regular, g_fonts.base, col::Dim, "No add-ons installed yet. Get some from the store above.");
    }
    for (const auto& a : host.List()) {
        ImGui::Dummy(ImVec2(0, 4 * S()));
        ImGui::PushID(a->fileName.c_str());
        BeginCard("addon", width);
        const float inner = ImGui::GetContentRegionAvail().x;
        const ImVec2 start = ImGui::GetCursorPos();
        Text(g_fonts.semibold, g_fonts.base * 1.1f, a->enabled ? col::Text : col::Dim, a->name.c_str());
        if (!a->version.empty()) {
            ImGui::SameLine(0, 10 * S());
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 4 * S());
            Tag(("v" + a->version).c_str(), col::Dim);
        }
        Text(g_fonts.regular, g_fonts.base * 0.8f, col::Dim, a->fileName.c_str());
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner - 90 * S());
        if (!a->description.empty()) {
            ImGui::Dummy(ImVec2(0, 2 * S()));
            Text(g_fonts.regular, g_fonts.base * 0.9f, col::Text, a->description.c_str());
        }
        ImGui::Dummy(ImVec2(0, 4 * S()));
        if (!a->error.empty())
            Text(g_fonts.regular, g_fonts.base * 0.85f, col::Bad, ("Stopped: " + a->error).c_str());
        else if (a->enabled && !a->waiting.empty())
            Text(g_fonts.regular, g_fonts.base * 0.85f, col::Warn,
                ("Waiting for the \"" + a->waiting + "\" add-on, which this one gets its events from. Turn it on, or add it from the store.").c_str());
        else
            Text(g_fonts.semibold, g_fonts.base * 0.8f, a->enabled ? col::Good : col::Dim, a->enabled ? "Running" : "Off");
        if (a->enabled && a->L && !a->note.empty())
            Text(g_fonts.regular, g_fonts.base * 0.85f, col::Warn, a->note.c_str());
        ImGui::PopTextWrapPos();
        if (a->enabled && !a->hud.empty()) {
            // What it shows on your wrist right now.
            ImGui::Dummy(ImVec2(0, 6 * S()));
            const float pw = 300 * S(), scale = 0.55f * S();
            const float h = DrawHudContent({ { a.get(), &a->hud } }, nullptr, ImVec2(0, 0), pw, scale);
            const ImVec2 p = ImGui::GetCursorScreenPos();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(p, ImVec2(p.x + pw + 28 * S(), p.y + h + 24 * S()), U32(ImVec4(0.055f, 0.06f, 0.08f, 0.94f)), 14 * S());
            dl->AddRect(p, ImVec2(p.x + pw + 28 * S(), p.y + h + 24 * S()), U32(col::Accent, 0.45f), 14 * S(), 0, 1.5f * S());
            // This add-on's lines only.
            const float y = p.y + 12 * S() + DrawHudContent({ { a.get(), &a->hud } }, dl, ImVec2(p.x + 14 * S(), p.y + 12 * S()), pw, scale);
            ImGui::Dummy(ImVec2(pw + 28 * S(), y - p.y + 12 * S()));
        }
        const ImVec2 end = ImGui::GetCursorPos();
        // Centered on the name's line.
        ImGui::SetCursorPos(ImVec2(start.x + inner - 50 * S(),
            CenteredY(start.y, LineHeightOf(g_fonts.semibold, g_fonts.base * 1.1f), 28 * S()) + 3 * S()));
        bool on = a->enabled;
        if (Switch("on", &on))
            host.SetEnabled(*a, on);
        ImGui::SetCursorPos(end);
        ImGui::Dummy(ImVec2(0, 0)); // the switch was placed out of flow; this restores the card's extent
        EndCard();
        ImGui::PopID();
    }
    ImGui::Dummy(ImVec2(0, 8 * S()));
    Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim, "Writing your own: README.md in the add-ons folder has the whole API and an example.");
    if (reload)
        host.ReloadAll(); // after the list: it can add and remove entries
}

void DrawPanel(DriverLink& link, Ui& ui)
{
    if (!g_updaterStarted) {
        g_updaterStarted = true;
        g_updater.Init();
    }
    g_updater.Tick();
    ui.Record(link);
    ui.sys = &link.system;
    link.SetLevelsWanted(std::strcmp(kPages[ui.page], "Audio") == 0); // meters poll fast; only when looked at
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("FragmentsVR", nullptr,
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBringToFrontOnFocus);
    const float k = S();
    const ImVec2 D = io.DisplaySize;
    ImDrawList* bg = ImGui::GetWindowDrawList();
    const bool streaming = link.connected && link.StatB("streaming");

    // ---- backdrop: flat near-black (no glows or effects: they cost frame time in VR)
    bg->AddRectFilled(ImVec2(0, 0), D, U32(col::Bg));

    // ---- top bar: logo, tabs, connection state
    const float barH = 72 * k;
    bg->AddLine(ImVec2(0, barH), ImVec2(D.x, barH), U32(col::Line), 1.0f);
    if (ui.logo) {
        ImGui::SetCursorPos(ImVec2(24 * k, (barH - 46 * k) * 0.5f));
        ImGui::Image(ImTextureRef(ui.logo), ImVec2(46 * k, 46 * k));
    }
    const bool faceEyes = HasFaceEyes(link);
    {
        float x = 24 * k + 46 * k + 22 * k;
        const float tabH = 46 * k, tabY = (barH - tabH) * 0.5f, padX = 15 * k, gap = 4 * k;
        for (int i = 0; i < IM_ARRAYSIZE(kPages); ++i) {
            if (!faceEyes && std::strcmp(kPages[i], "Face & eyes") == 0) {
                if (ui.page == i)
                    ui.page = 0; // was open when the headset changed
                continue;
            }
            const bool selected = ui.page == i;
            ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.92f);
            const ImVec2 ts = ImGui::CalcTextSize(kPages[i]);
            ImGui::PopFont();
            const ImVec2 size(ts.x + padX * 2, tabH);
            ImGui::SetCursorPos(ImVec2(x, tabY));
            const ImVec2 p = ImGui::GetCursorScreenPos();
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("nav", size))
                ui.page = i;
            const bool hovered = ImGui::IsItemHovered();
            ImGui::PopID();
            if (selected) {
                bg->AddRectFilled(ImVec2(p.x + 2.5f * k, p.y + 2.5f * k), ImVec2(p.x + size.x + 2.5f * k, p.y + size.y + 2.5f * k), U32(col::Accent2), size.y * 0.5f);
                bg->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), U32(col::Accent), size.y * 0.5f);
                bg->AddRect(p, ImVec2(p.x + size.x, p.y + size.y), U32(col::Ink), size.y * 0.5f, 0, 1.5f * k);
            } else if (hovered) {
                bg->AddRect(p, ImVec2(p.x + size.x, p.y + size.y), U32(col::Line), size.y * 0.5f, 0, 1.5f * k);
            }
            bg->AddText(g_fonts.semibold, g_fonts.base * 0.92f, ImVec2(p.x + padX, p.y + (size.y - ts.y) * 0.5f),
                selected ? U32(col::Ink) : U32(hovered ? col::Text : col::Dim), kPages[i]);
            x += size.x + gap;
        }
    }
    const float contentX = 40 * k;
    const float contentW = D.x - contentX * 2;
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
        ImGui::SetCursorPos(ImVec2(D.x - 24 * k - pillW, (barH - 38 * k) * 0.5f));
        Pill(state, c);
    }

    // ---- page content
    const float top = barH + 18 * k;
    ImGui::SetCursorPos(ImVec2(contentX, top));
    ImGui::BeginChild("page", ImVec2(contentW + 14 * k, D.y - top), ImGuiChildFlags_None);
    if (g_shotScroll > 0)
        ImGui::SetScrollY(static_cast<float>(g_shotScroll));
    if (std::strcmp(kPages[ui.page], "Add-ons") == 0) {
        DrawAddonsPage(ui, contentW); // works without the driver
    } else if (std::strcmp(kPages[ui.page], "Watch") == 0) {
        DrawWatchPage(ui, contentW);
    } else if (std::strcmp(kPages[ui.page], "Play space") == 0) {
        DrawPlaySpacePage(ui, contentW);
    } else if (!link.connected) {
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
    // Breathing room at the end; settings pages leave space for the floating Undo / restart bars.
    ImGui::Dummy(ImVec2(0, (ui.page == 0 ? 24 : 150) * k));
    ImGui::EndChild();
    ImGui::End();
    DrawBottomBars(link, ui, contentX, contentW);
    DrawBreakdown(link, ui);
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
    bool Create(ID3D11Device* device, int width = kPanelWidth, int height = kPanelHeight)
    {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = width;
        td.Height = height;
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

// One ImGui frame: the panel (into `rtv`, if given) and the wrist display (into `hudRtv`, if
// given). `drawPanel` false skips the panel's UI when only the wrist display needs drawing.
void RenderTo(ID3D11DeviceContext* context, ID3D11RenderTargetView* rtv, DriverLink& link, Ui& ui,
    ID3D11RenderTargetView* hudRtv = nullptr, bool drawPanel = true, ID3D11RenderTargetView* const* cardRtvs = nullptr)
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

// ---------------------------------------------------------------- play space

// SteamVR needs a calibrated play space for our universe (see kUniverseId in the driver):
// without one it keeps asking for Room Setup and space drag (OVR Advanced Settings) has
// nothing to move. The Quest already tracks the floor and Guardian, so set up the same
// thing SteamVR's "Standing only" room setup makes: standing origin = the Quest's own
// floor origin. SteamVR refuses a space with no boundary at all, so the boundary is a
// 20 x 20 m square: its walls are always far away and never fade in on top of Guardian,
// which does the real safety work. Only when no calibration exists; never overwrites one.
void EnsurePlaySpace()
{
    vr::IVRChaperoneSetup* setup = vr::VRChaperoneSetup();
    if (!setup)
        return;
    setup->RevertWorkingCopy(); // load what's saved for the current universe
    vr::HmdMatrix34_t standing{};
    if (setup->GetWorkingStandingZeroPoseToRawTrackingPose(&standing)) {
        Log("play space: already calibrated");
        return;
    }
    const vr::HmdMatrix34_t identity = { { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 } } };
    vr::HmdMatrix34_t seated = identity;
    seated.m[1][3] = 1.2f; // seated apps' origin: roughly a seated head height above the floor
    setup->SetWorkingStandingZeroPoseToRawTrackingPose(&identity);
    setup->SetWorkingSeatedZeroPoseToRawTrackingPose(&seated);
    setup->SetWorkingPlayAreaSize(2.0f, 2.0f);
    const float half = 10.0f, top = 2.4f;
    const float xs[4] = { -half, half, half, -half }, zs[4] = { -half, -half, half, half };
    vr::HmdQuad_t walls[4];
    for (int i = 0; i < 4; ++i) {
        const int j = (i + 1) % 4;
        walls[i].vCorners[0] = { { xs[i], 0, zs[i] } };
        walls[i].vCorners[1] = { { xs[i], top, zs[i] } };
        walls[i].vCorners[2] = { { xs[j], top, zs[j] } };
        walls[i].vCorners[3] = { { xs[j], 0, zs[j] } };
    }
    setup->SetWorkingCollisionBoundsInfo(walls, 4);
    const bool ok = setup->CommitWorkingCopy(vr::EChaperoneConfigFile_Live);
    Log("play space: created a standing space with far-away walls (%s)", ok ? "saved" : "commit failed");
}

// ---------------------------------------------------------------- the watch

std::string Utf8String(const wchar_t* w)
{
    char buf[256];
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, buf, sizeof(buf), nullptr, nullptr);
    return n > 0 ? std::string(buf, n - 1) : std::string();
}

// Now, the way Windows is set to show it: "21:55" (or "9:55 PM"), "29/11/2026 Sunday".
void FormatClock(std::string* time, std::string* date)
{
    wchar_t t[64] = {}, d[64] = {}, day[32] = {};
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, nullptr, nullptr, t, 64);
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, nullptr, nullptr, d, 64, nullptr);
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, nullptr, L"dddd", day, 32, nullptr);
    *time = Utf8String(t);
    *date = Utf8String(d) + " " + Utf8String(day);
}

// How far ahead the frame being made now will be on screen (the usual OpenVR estimate:
// the rest of this frame plus the display's own delay).
float SecondsToPhotons()
{
    vr::IVRSystem* sys = vr::VRSystem();
    if (!sys)
        return 0.0f;
    float sinceVsync = 0;
    uint64_t frame = 0;
    if (!sys->GetTimeSinceLastVsync(&sinceVsync, &frame))
        return 0.0f;
    const float hz = sys->GetFloatTrackedDeviceProperty(vr::k_unTrackedDeviceIndex_Hmd, vr::Prop_DisplayFrequency_Float);
    const float toPhotons = sys->GetFloatTrackedDeviceProperty(vr::k_unTrackedDeviceIndex_Hmd, vr::Prop_SecondsFromVsyncToPhotons_Float);
    const float frameTime = hz > 1 ? 1.0f / hz : 1.0f / 90.0f;
    return std::clamp(frameTime - sinceVsync + toPhotons, 0.0f, 0.1f);
}

// Where a controller's laser starts and points, relative to the controller: its render
// model's "tip" component (-Z = the pointing direction), as SteamVR's own pointer uses.
bool ControllerTip(vr::TrackedDeviceIndex_t device, bool right, vr::HmdMatrix34_t* out)
{
    vr::IVRSystem* sys = vr::VRSystem();
    vr::IVRRenderModels* models = vr::VRRenderModels();
    if (!sys || !models)
        return false;
    char model[256] = {};
    sys->GetStringTrackedDeviceProperty(device, vr::Prop_RenderModelName_String, model, sizeof(model));
    if (!model[0])
        return false;
    vr::RenderModel_ControllerMode_State_t mode{};
    vr::RenderModel_ComponentState_t state{};
    vr::VRInputValueHandle_t hand = vr::k_ulInvalidInputValueHandle;
    if (vr::VRInput() && vr::VRInput()->GetInputSourceHandle(right ? "/user/hand/right" : "/user/hand/left", &hand) == vr::VRInputError_None &&
        models->GetComponentStateForDevicePath(model, vr::k_pch_Controller_Component_Tip, hand, &mode, &state)) {
        *out = state.mTrackingToComponentLocal;
        return true;
    }
    vr::VRControllerState_t controller{}; // (the tip doesn't move with buttons: any state does)
    if (models->GetComponentState(model, vr::k_pch_Controller_Component_Tip, &controller, &mode, &state)) {
        *out = state.mTrackingToComponentLocal;
        return true;
    }
    return false;
}

// When this SteamVR session began: vrserver's start time (the panel itself can restart
// mid-session). 0 if it can't be found.
uint64_t SteamVrStartTime()
{
    uint64_t start = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return 0;
    PROCESSENTRY32W e{ sizeof(e) };
    for (BOOL ok = Process32FirstW(snap, &e); ok && !start; ok = Process32NextW(snap, &e)) {
        if (_wcsicmp(e.szExeFile, L"vrserver.exe") != 0)
            continue;
        if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID)) {
            FILETIME created, exited, kernel, user;
            if (GetProcessTimes(h, &created, &exited, &kernel, &user))
                start = (uint64_t(created.dwHighDateTime) << 32) | created.dwLowDateTime;
            CloseHandle(h);
        }
    }
    CloseHandle(snap);
    return start;
}

// "23m", "1h 05m".
std::string SessionLength(uint64_t startFileTime)
{
    if (!startFileTime)
        return {};
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    const uint64_t n = (uint64_t(now.dwHighDateTime) << 32) | now.dwLowDateTime;
    const uint64_t minutes = n > startFileTime ? (n - startFileTime) / 600000000ull : 0; // 100 ns units
    char b[32];
    if (minutes < 60)
        snprintf(b, sizeof(b), "%llum", static_cast<unsigned long long>(minutes));
    else
        snprintf(b, sizeof(b), "%lluh %02llum", static_cast<unsigned long long>(minutes / 60), static_cast<unsigned long long>(minutes % 60));
    return b;
}

// Every SteamVR device that reports a battery: headset first, then left and right
// controllers, then trackers.
std::vector<Ui::Battery> ReadBatteries()
{
    std::vector<Ui::Battery> out;
    vr::IVRSystem* sys = vr::VRSystem();
    if (!sys)
        return out;
    for (vr::TrackedDeviceIndex_t i = 0; i < vr::k_unMaxTrackedDeviceCount; ++i) {
        if (!sys->IsTrackedDeviceConnected(i))
            continue;
        const vr::ETrackedDeviceClass cls = sys->GetTrackedDeviceClass(i);
        if (cls != vr::TrackedDeviceClass_HMD && cls != vr::TrackedDeviceClass_Controller && cls != vr::TrackedDeviceClass_GenericTracker)
            continue;
        vr::ETrackedPropertyError err = vr::TrackedProp_Success;
        if (!sys->GetBoolTrackedDeviceProperty(i, vr::Prop_DeviceProvidesBatteryStatus_Bool, &err) || err != vr::TrackedProp_Success)
            continue;
        const float level = sys->GetFloatTrackedDeviceProperty(i, vr::Prop_DeviceBatteryPercentage_Float, &err);
        if (err != vr::TrackedProp_Success)
            continue;
        Ui::Battery b;
        b.level = std::clamp(level, 0.0f, 1.0f);
        b.charging = sys->GetBoolTrackedDeviceProperty(i, vr::Prop_DeviceIsCharging_Bool);
        if (cls == vr::TrackedDeviceClass_HMD) {
            b.kind = 0;
        } else if (cls == vr::TrackedDeviceClass_Controller) {
            const vr::ETrackedControllerRole role = sys->GetControllerRoleForTrackedDeviceIndex(i);
            b.kind = role == vr::TrackedControllerRole_LeftHand ? 1 : role == vr::TrackedControllerRole_RightHand ? 2 : 3;
        } else {
            b.kind = 3;
        }
        out.push_back(b);
    }
    std::stable_sort(out.begin(), out.end(), [](const Ui::Battery& a, const Ui::Battery& b) { return a.kind < b.kind; });
    return out;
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
    EnsurePlaySpace();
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

    // Add-ons and their wrist display: a small overlay on the left controller, like a watch.
    addons::Host addonHost;
    addonHost.SetLogger([](const std::string& line) { Log("%s", line.c_str()); });
    addonHost.Start(ExeDir() / "addons");
    ui.addons = &addonHost;
    ui.wrist = LoadWrist(addonHost.Folder());
    // Play space tools (space drag, gravity, floor, saved spots) and the body-tracking view.
    playspace::Engine playEngine;
    playEngine.Init(addonHost.Folder(), true);
    playEngine.buzz = [](int hand) {
        char reply[16];
        if (vr::IVRDebug* debug = vr::VRDebug())
            debug->DriverDebugRequest(vr::k_unTrackedDeviceIndex_Hmd, hand ? "buzz 1" : "buzz 0", reply, sizeof(reply));
    };
    ui.play = &playEngine;
    auto lastPlay = std::chrono::steady_clock::now(), lastBody = lastPlay;
    Offscreen hudTexture;
    hudTexture.Create(device.Get(), kHudWidth, kHudHeight);
    vr::VROverlayHandle_t hud = vr::k_ulOverlayHandleInvalid;
    vr::VROverlay()->CreateOverlay(kHudKey, "FragmentsVR add-ons", &hud);
    uint64_t hudShownVersion = 0, hudShownWrist = 0, wristPlaced = 0;
    bool hudShown = false;
    std::error_code ec;
    auto wristFileTime = std::filesystem::last_write_time(addonHost.Folder() / "wrist.ini", ec);
    auto lastHudPlace = std::chrono::steady_clock::now() - std::chrono::seconds(10);
    // Grabbing the wrist display (SteamVR menu open): the other hand's grip, from the driver.
    vr::HmdMatrix34_t grabOffset{};
    bool gripWasDown = false;
    const int watchPage = static_cast<int>(std::find_if(std::begin(kPages), std::end(kPages),
                                               [](const char* p) { return std::strcmp(p, "Watch") == 0; }) - std::begin(kPages));
    // The watch: what's playing (its own thread), the time, batteries.
    media::Player player;
    player.log = [](const std::string& line) { Log("%s", line.c_str()); };
    player.Start();
    ui.player = &player;
    uint64_t mediaSeen = 0, watchVersion = 1, hudShownWatch = 0;
    const uint64_t sessionStart = SteamVrStartTime(); // the watch's "in VR" timer counts from here
    // The watch's cards (performance, people): each its own overlay and texture, above the
    // watch or popped out into the room.
    struct CardRuntime
    {
        Offscreen texture;
        vr::VROverlayHandle_t overlay = vr::k_ulOverlayHandleInvalid;
        bool shown = false;
        uint64_t version = 1, shownVersion = 0;
        float placedTop = -1;     // attached: the watch card top it was placed for
        uint64_t placedFor = 0;   // ... and the wrist settings version
        bool placedFloating = false, moved = true;
        int holder = -1, scaler = -1; // hands dragging / resizing it
        vr::TrackedDeviceIndex_t holderDevice = vr::k_unTrackedDeviceIndexInvalid; // it rides this controller while held
        bool onHand = false;          // placed relative to that controller right now
        // Two hands holding: the spot each hand gripped, fixed in that hand's coordinates
        // (where its pointer was on the card), and the card as it was when the second hand
        // gripped. The card moves, turns and scales so both spots stay under their pointers.
        float pin[2][3] = {};
        float pinStart[2][3] = {};
        vr::HmdMatrix34_t twoHandStart{};
        float twoHandStartWidth = 0;
        vr::HmdMatrix34_t grabOffset{};
        float scaleStartDist = 0, scaleStartWidth = 0;
    } cardRt[kCardCount];
    for (int k = 0; k < kCardCount; ++k) {
        cardRt[k].texture.Create(device.Get(), kStatsWidth, kStatsHeight);
        vr::VROverlay()->CreateOverlay(kCardKeys[k], k == kCardStats ? "FragmentsVR performance" : "FragmentsVR people", &cardRt[k].overlay);
    }
    perf::Probe probe;
    uint64_t addonPanelSeen = 0;                     // add-on panel content, as last drawn
    struct { const addons::Addon* addon = nullptr; std::string id; } slotWas[kPanelSlots]; // to notice a panel opening
    auto lastBatteryPoll = std::chrono::steady_clock::now() - std::chrono::seconds(10);
    float hudAlpha = -1; // faded in while you look at it (lookToShow)
    bool triggerWasDown[2] = {}, gripWasDownHand[2] = {};
    // Each controller's laser tip, relative to the controller (see ControllerTip).
    vr::TrackedDeviceIndex_t tipDevice[2] = { vr::k_unTrackedDeviceIndexInvalid, vr::k_unTrackedDeviceIndexInvalid };
    vr::HmdMatrix34_t tipOffset[2] = { { { { 1, 0, 0, 0 }, { 0, 1, 0, -0.01f }, { 0, 0, 1, -0.10f } } },
        { { { 1, 0, 0, 0 }, { 0, 1, 0, -0.01f }, { 0, 0, 1, -0.10f } } } };
    bool tipFound[2] = {};
    auto tipTried = std::chrono::steady_clock::now();
    auto pressedAt = std::chrono::steady_clock::now(), lastFade = pressedAt, cardPressedAt = pressedAt;
    auto saveWrist = [&] {
        SaveWrist(addonHost.Folder(), ui.wrist);
        wristFileTime = std::filesystem::last_write_time(addonHost.Folder() / "wrist.ini", ec);
    };
    auto submitHud = [&] {
        vr::Texture_t t{ hudTexture.texture.Get(), vr::TextureType_DirectX, vr::ColorSpace_Auto };
        vr::VROverlay()->SetOverlayTexture(hud, &t);
        hudShownVersion = addonHost.HudVersion();
        hudShownWrist = ui.wristVersion;
        hudShownWatch = watchVersion;
    };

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

        addonHost.Update();
        const bool dashboardOpen = vr::VROverlay()->IsDashboardVisible();
        const bool adjusting = dashboardOpen && visible && ui.page == watchPage;
        {
            // ---- Play space: hands and head in the raw tracking universe + the buttons from our driver.
            playspace::Frame f;
            f.dashboardOpen = dashboardOpen;
            f.dt = std::clamp(std::chrono::duration<float>(now - lastPlay).count(), 0.001f, 0.1f);
            lastPlay = now;
            vr::IVRSystem* sys = vr::VRSystem();
            vr::TrackedDevicePose_t raw[vr::k_unMaxTrackedDeviceCount];
            sys->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseRawAndUncalibrated, 0, raw, vr::k_unMaxTrackedDeviceCount);
            if (raw[vr::k_unTrackedDeviceIndex_Hmd].bPoseIsValid) {
                f.hasHead = true;
                std::memcpy(f.head.m, raw[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking.m, sizeof(f.head.m));
            }
            for (int h = 0; h < 2; ++h) {
                const vr::TrackedDeviceIndex_t d = sys->GetTrackedDeviceIndexForControllerRole(
                    h ? vr::TrackedControllerRole_RightHand : vr::TrackedControllerRole_LeftHand);
                if (d < vr::k_unMaxTrackedDeviceCount && raw[d].bPoseIsValid) {
                    f.hasHand[h] = true;
                    std::memcpy(f.hand[h].m, raw[d].mDeviceToAbsoluteTracking.m, sizeof(f.hand[h].m));
                }
            }
            char reply[256] = {};
            if (vr::IVRDebug* debug = vr::VRDebug())
                debug->DriverDebugRequest(vr::k_unTrackedDeviceIndex_Hmd, "grips", reply, sizeof(reply));
            float in[8] = {};
            unsigned buttons[2] = {};
            if (std::sscanf(reply, "%f %f %f %f %f %f %f %f %u %u", &in[0], &in[1], &in[2], &in[3], &in[4], &in[5], &in[6], &in[7],
                    &buttons[0], &buttons[1]) >= 10) {
                f.in.valid = true;
                f.in.grip[0] = in[0], f.in.grip[1] = in[1], f.in.trigger[0] = in[2], f.in.trigger[1] = in[3];
                f.in.buttons[0] = buttons[0], f.in.buttons[1] = buttons[1];
            }
            playEngine.Update(f);
            std::string note;
            if (playEngine.TakeNotice(&note)) {
                ui.playNotice = note;
                ui.playNoticeAt = ImGui::GetTime();
            }

            // ---- Body view (Overview page), ~30 times a second, only while that page is showing.
            if (visible && ui.page == 0 && now - lastBody > std::chrono::milliseconds(33)) {
                lastBody = now;
                vr::TrackedDevicePose_t st[vr::k_unMaxTrackedDeviceCount];
                sys->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding, 0, st, vr::k_unMaxTrackedDeviceCount);
                Ui::BodyView& b = ui.body;
                b.trackers.clear();
                b.valid = st[vr::k_unTrackedDeviceIndex_Hmd].bPoseIsValid;
                if (b.valid) {
                    const vr::HmdMatrix34_t& E = st[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking;
                    b.head[0] = E.m[0][3], b.head[1] = E.m[1][3], b.head[2] = E.m[2][3];
                    float fx = -E.m[0][2], fz = -E.m[2][2];
                    const float len = std::sqrt(fx * fx + fz * fz);
                    if (len > 0.2f) { // looking straight up or down: keep the last facing
                        b.headFwd[0] = fx / len, b.headFwd[1] = fz / len;
                    }
                    for (int h = 0; h < 2; ++h) {
                        const vr::TrackedDeviceIndex_t d = sys->GetTrackedDeviceIndexForControllerRole(
                            h ? vr::TrackedControllerRole_RightHand : vr::TrackedControllerRole_LeftHand);
                        b.hand[h] = d < vr::k_unMaxTrackedDeviceCount && st[d].bPoseIsValid;
                        if (b.hand[h])
                            for (int a = 0; a < 3; ++a)
                                b.handPos[h][a] = st[d].mDeviceToAbsoluteTracking.m[a][3];
                    }
                    for (vr::TrackedDeviceIndex_t d = 0; d < vr::k_unMaxTrackedDeviceCount; ++d) {
                        if (!sys->IsTrackedDeviceConnected(d) || sys->GetTrackedDeviceClass(d) != vr::TrackedDeviceClass_GenericTracker ||
                            !st[d].bPoseIsValid)
                            continue;
                        Ui::BodyView::Tracker t;
                        for (int a = 0; a < 3; ++a)
                            t.p[a] = st[d].mDeviceToAbsoluteTracking.m[a][3];
                        char kind[128] = {};
                        vr::ETrackedPropertyError err = vr::TrackedProp_Success;
                        sys->GetStringTrackedDeviceProperty(d, vr::Prop_ControllerType_String, kind, sizeof(kind), &err);
                        std::string ks = kind;
                        std::transform(ks.begin(), ks.end(), ks.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
                        if (ks.find("waist") != std::string::npos || ks.find("hip") != std::string::npos)
                            t.role = 0;
                        else if (ks.find("left_foot") != std::string::npos || ks.find("leftfoot") != std::string::npos)
                            t.role = 1;
                        else if (ks.find("right_foot") != std::string::npos || ks.find("rightfoot") != std::string::npos)
                            t.role = 2;
                        else { // guess from where it is
                            const float rel = t.p[1] / std::max(b.head[1], 1.0f);
                            const float side = (t.p[0] - b.head[0]) * E.m[0][0] + (t.p[2] - b.head[2]) * E.m[2][0];
                            t.role = rel > 0.4f && rel < 0.75f ? 0 : rel <= 0.4f ? (side < 0 ? 1 : 2) : 3;
                        }
                        if (sys->GetBoolTrackedDeviceProperty(d, vr::Prop_DeviceProvidesBatteryStatus_Bool, &err))
                            t.battery = std::clamp(sys->GetFloatTrackedDeviceProperty(d, vr::Prop_DeviceBatteryPercentage_Float, &err), 0.0f, 1.0f);
                        b.trackers.push_back(std::move(t));
                    }
                }
            }
        }
        // The watch's content: the clock each minute, media as it changes, batteries every 2 s.
        if (ui.wrist.watch) {
            std::string time, date;
            FormatClock(&time, &date);
            std::string session = SessionLength(sessionStart);
            if (time != ui.watch.time || date != ui.watch.date || session != ui.watch.session) {
                ui.watch.time = time;
                ui.watch.date = date;
                ui.watch.session = std::move(session);
                ++watchVersion;
            }
            if (player.Version() != mediaSeen) {
                mediaSeen = player.Version();
                ui.watch.media = player.Get();
                ++watchVersion;
            }
            if (now - lastBatteryPoll > std::chrono::seconds(2)) {
                lastBatteryPoll = now;
                std::vector<Ui::Battery> batteries = ReadBatteries();
                if (batteries != ui.watch.batteries) {
                    ui.watch.batteries = std::move(batteries);
                    ++watchVersion;
                }
            }
        }
        if (adjusting != ui.wristAdjusting) {
            ui.wristAdjusting = adjusting;
            ++ui.wristVersion;
        }
        if (hud != vr::k_ulOverlayHandleInvalid && !ui.wristGrabbed &&
            (now - lastHudPlace > std::chrono::seconds(1) || ui.wristVersion != wristPlaced)) {
            lastHudPlace = now;
            // Changed in the desktop window (another process)? Pick that up.
            const auto t = std::filesystem::last_write_time(addonHost.Folder() / "wrist.ini", ec);
            if (!ec && t != wristFileTime) {
                wristFileTime = t;
                const bool preview = ui.wrist.preview;
                ui.wrist = LoadWrist(addonHost.Folder());
                ui.wrist.preview = preview;
                ++ui.wristVersion;
            }
            wristPlaced = ui.wristVersion;
            // Follow the chosen hand's controller (it can reconnect under another index);
            // hide when there's nothing to show.
            const vr::TrackedDeviceIndex_t hand = vr::VRSystem()->GetTrackedDeviceIndexForControllerRole(
                ui.wrist.hand > 0.5f ? vr::TrackedControllerRole_RightHand : vr::TrackedControllerRole_LeftHand);
            const bool want = (ui.wrist.watch || addonHost.HasHud() || ui.wrist.preview) && hand != vr::k_unTrackedDeviceIndexInvalid;
            if (want) {
                const vr::HmdMatrix34_t pose = HudOverlayTransform(ui.wrist);
                vr::VROverlay()->SetOverlayWidthInMeters(hud, ui.wrist.size / 100.0f);
                vr::VROverlay()->SetOverlayTransformTrackedDeviceRelative(hud, hand, &pose);
            }
            if (want != hudShown) {
                hudShown = want;
                want ? vr::VROverlay()->ShowOverlay(hud) : vr::VROverlay()->HideOverlay(hud);
            }
        }
        // Grab it with the other hand while the SteamVR menu is open: it follows that hand,
        // keeping the offset and angle you grabbed it at; letting go saves where it is now,
        // relative to the wrist.
        if (hud != vr::k_ulOverlayHandleInvalid && hudShown && dashboardOpen) {
            const bool right = ui.wrist.hand > 0.5f;
            const vr::TrackedDeviceIndex_t watch = vr::VRSystem()->GetTrackedDeviceIndexForControllerRole(
                right ? vr::TrackedControllerRole_RightHand : vr::TrackedControllerRole_LeftHand);
            const vr::TrackedDeviceIndex_t other = vr::VRSystem()->GetTrackedDeviceIndexForControllerRole(
                right ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand);
            char reply[256] = {};
            if (vr::IVRDebug* debug = vr::VRDebug())
                debug->DriverDebugRequest(vr::k_unTrackedDeviceIndex_Hmd, "grips", reply, sizeof(reply));
            float grips[2] = {};
            std::sscanf(reply, "%f %f", &grips[0], &grips[1]);
            const float grip = grips[right ? 0 : 1]; // the other hand's
            vr::TrackedDevicePose_t poses[vr::k_unMaxTrackedDeviceCount];
            vr::VRSystem()->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding, 0, poses, vr::k_unMaxTrackedDeviceCount);
            if (watch < vr::k_unMaxTrackedDeviceCount && other < vr::k_unMaxTrackedDeviceCount && poses[watch].bPoseIsValid &&
                poses[other].bPoseIsValid) {
                const vr::HmdMatrix34_t& H = poses[watch].mDeviceToAbsoluteTracking;
                const vr::HmdMatrix34_t& O = poses[other].mDeviceToAbsoluteTracking;
                const vr::HmdMatrix34_t W = Mul(H, WristTransform(ui.wrist)); // display in the room
                const float dx = O.m[0][3] - W.m[0][3], dy = O.m[1][3] - W.m[1][3], dz = O.m[2][3] - W.m[2][3];
                const bool within = std::sqrt(dx * dx + dy * dy + dz * dz) < 0.18f;
                const bool down = grip > 0.75f;
                if (!ui.wristGrabbed && down && !gripWasDown && within) {
                    ui.wristGrabbed = true;
                    grabOffset = Mul(Inverse(O), W);
                    ++ui.wristVersion;
                } else if (ui.wristGrabbed && grip < 0.4f) {
                    ui.wristGrabbed = false;
                    SaveWrist(addonHost.Folder(), ui.wrist);
                    wristFileTime = std::filesystem::last_write_time(addonHost.Folder() / "wrist.ini", ec);
                    ++ui.wristVersion;
                }
                if (ui.wristGrabbed) {
                    const vr::HmdMatrix34_t t = Mul(Inverse(H), Mul(O, grabOffset));
                    std::memcpy(ui.wrist.pose, t.m, sizeof(t.m));
                    ui.wrist.custom = true;
                    const vr::HmdMatrix34_t placed = HudOverlayTransform(ui.wrist);
                    vr::VROverlay()->SetOverlayTransformTrackedDeviceRelative(hud, watch, &placed);
                }
                if (within != ui.wristHot) {
                    ui.wristHot = within;
                    ++ui.wristVersion;
                }
                gripWasDown = down;
            }
        } else {
            if (ui.wristGrabbed) { // menu closed mid-grab: keep it where it is
                ui.wristGrabbed = false;
                SaveWrist(addonHost.Folder(), ui.wrist);
                ++ui.wristVersion;
            }
            if (ui.wristHot) { // menu closed with a hand near it: no longer grabbable
                ui.wristHot = false;
                ++ui.wristVersion;
            }
            gripWasDown = false;
        }

        // ---- The wrist display and the watch's cards: fading in, the controllers' lasers,
        // trigger presses, and dragging / pushing / resizing popped-out cards.
        // The add-on panel card is open while some add-on has its panel open (panel.show).
        // One opening on the wrist puts the performance card away there (they share the spot).
        for (int slot = 0; slot < kPanelSlots; ++slot) {
            const int card = kCardAddon + slot;
            const addons::Host::SlotPanel sp = addonHost.PanelAt(slot);
            const bool opened = sp.panel && (slotWas[slot].addon != sp.addon || slotWas[slot].id != sp.panel->id);
            slotWas[slot].addon = sp.addon;
            slotWas[slot].id = sp.panel ? sp.panel->id : std::string();
            ui.wrist.cards[card].open = sp.panel != nullptr;
            if (opened && ui.wrist.cards[card].floating) {
            // A panel opening appears in front of you: straight ahead (by where you face, not
            // your head's tilt), 70 cm away and 25 cm below your eyes so it's out of your line
            // of sight, upright and turned to face you. (If you last sent it to the wrist, it
            // opens there instead: that's remembered.)
            vr::TrackedDevicePose_t head{};
            vr::VRSystem()->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding, 0, &head, 1);
            if (head.bPoseIsValid) {
                const vr::HmdMatrix34_t& E = head.mDeviceToAbsoluteTracking;
                float fx = -E.m[0][2], fz = -E.m[2][2]; // where you face, flattened
                const float len = std::sqrt(fx * fx + fz * fz);
                if (len > 0.1f) {
                    fx /= len;
                    fz /= len;
                    const float dist = 0.7f, below = 0.25f;
                    // Panels open side by side: the first ahead, the next to its right, then its left.
                    const float side = slot == 0 ? 0.0f : slot == 1 ? 0.45f : -0.45f;
                    const float px = E.m[0][3] + fx * dist - fz * side, py = E.m[1][3] - below, pz = E.m[2][3] + fz * dist + fx * side;
                    // Its +Z (the side you see) points back at your eyes; +Y stays mostly up.
                    float zx = E.m[0][3] - px, zy = E.m[1][3] - py, zz = E.m[2][3] - pz;
                    const float zl = std::sqrt(zx * zx + zy * zy + zz * zz);
                    zx /= zl, zy /= zl, zz /= zl;
                    float xx = zz, xz = -zx; // x = up x z, kept level
                    const float xl = std::sqrt(xx * xx + xz * xz);
                    xx /= xl, xz /= xl;
                    const float yx = zy * xz - 0 * zz, yy = zz * xx - zx * xz, yz = zx * 0 - zy * xx; // y = z x x
                    WristSettings::Card& c = ui.wrist.cards[card];
                    const float pose[3][4] = { { xx, yx, zx, px }, { 0, yy, zy, py }, { xz, yz, zz, pz } };
                    std::memcpy(c.pose, pose, sizeof(pose));
                    c.width = 0.42f;
                    c.floating = true;
                    cardRt[card].moved = true;
                    saveWrist();
                }
            }
        }
            if (opened && !ui.wrist.cards[card].floating && ui.wrist.cards[kCardStats].open && !ui.wrist.cards[kCardStats].floating) {
                ui.wrist.cards[kCardStats].open = false;
                saveWrist();
            }
        }
        {
            const int wearHand = ui.wrist.hand > 0.5f ? 1 : 0;
            vr::TrackedDeviceIndex_t handDev[2] = {
                vr::VRSystem()->GetTrackedDeviceIndexForControllerRole(vr::TrackedControllerRole_LeftHand),
                vr::VRSystem()->GetTrackedDeviceIndexForControllerRole(vr::TrackedControllerRole_RightHand),
            };
            // Where everything will be when this frame reaches your eyes, as SteamVR draws the
            // controllers: so pointers and resizing keep up instead of trailing.
            vr::TrackedDevicePose_t poses[vr::k_unMaxTrackedDeviceCount];
            vr::VRSystem()->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding, SecondsToPhotons(), poses, vr::k_unMaxTrackedDeviceCount);
            auto valid = [&](vr::TrackedDeviceIndex_t d) { return d < vr::k_unMaxTrackedDeviceCount && poses[d].bPoseIsValid; };
            const vr::TrackedDeviceIndex_t wearer = handDev[wearHand];
            const vr::HmdMatrix34_t H = valid(wearer) ? poses[wearer].mDeviceToAbsoluteTracking : vr::HmdMatrix34_t{};
            bool anyFloating = false;
            for (int k = 0; k < kCardCount; ++k)
                anyFloating |= ui.wrist.watch && ui.wrist.cards[k].open && ui.wrist.cards[k].floating;

            // Controller input from our driver, only while something here can use it.
            float in[8] = {};
            unsigned buttons[2] = {};
            if (hudShown || anyFloating) {
                char reply[256] = {};
                if (vr::IVRDebug* debug = vr::VRDebug())
                    debug->DriverDebugRequest(vr::k_unTrackedDeviceIndex_Hmd, "grips", reply, sizeof(reply));
                std::sscanf(reply, "%f %f %f %f %f %f %f %f %u %u", &in[0], &in[1], &in[2], &in[3], &in[4], &in[5], &in[6], &in[7], &buttons[0],
                    &buttons[1]);
            }
            const float grip[2] = { in[0], in[1] }, trigger[2] = { in[2], in[3] }, stickY[2] = { in[5], in[7] };
            auto driver = [](const char* cmd) {
                char reply[16];
                if (vr::IVRDebug* debug = vr::VRDebug())
                    debug->DriverDebugRequest(vr::k_unTrackedDeviceIndex_Hmd, cmd, reply, sizeof(reply));
            };
            auto buzz = [&](int hand) { driver(hand ? "buzz 1" : "buzz 0"); };

            // Fade in while you look at it (always shown while the SteamVR menu is open).
            float target = 1.0f;
            if (hudShown && valid(wearer) && valid(vr::k_unTrackedDeviceIndex_Hmd) && ui.wrist.lookToShow && !dashboardOpen) {
                const vr::HmdMatrix34_t anchor = Mul(H, WristTransform(ui.wrist));
                const vr::HmdMatrix34_t& E = poses[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking;
                float v[3] = { E.m[0][3] - anchor.m[0][3], E.m[1][3] - anchor.m[1][3], E.m[2][3] - anchor.m[2][3] };
                const float len = std::max(1e-4f, std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]));
                const float facing = (anchor.m[0][2] * v[0] + anchor.m[1][2] * v[1] + anchor.m[2][2] * v[2]) / len;
                target = facing > 0.57f ? 1.0f : 0.0f; // facing your eyes within ~55 degrees
            }
            if (hudShown) {
                const float dt = std::min(0.1f, std::chrono::duration<float>(now - lastFade).count());
                const float before = hudAlpha;
                hudAlpha = hudAlpha < 0 ? target : target > hudAlpha ? std::min(target, hudAlpha + dt * 6.0f) : std::max(target, hudAlpha - dt * 4.0f);
                if (std::fabs(hudAlpha - before) > 0.001f)
                    vr::VROverlay()->SetOverlayAlpha(hud, hudAlpha);
            }
            const float dt = std::min(0.1f, std::chrono::duration<float>(now - lastFade).count());
            lastFade = now;

            // What can be pointed at: [0] the wrist display, [1 + k] card k.
            struct Target
            {
                bool on = false;
                vr::HmdMatrix34_t world{};
                float widthM = 0, texW = 0, texH = 0, range = 0;
                int onlyHand = -1; // the hand not wearing the watch, for things on the wrist
            } targets[1 + kCardCount];
            targets[0] = { hudShown && valid(wearer) && hudAlpha > 0.5f, Mul(H, HudOverlayTransform(ui.wrist)), ui.wrist.size / 100.0f,
                static_cast<float>(kHudWidth), static_cast<float>(kHudHeight), kPointerRange, 1 - wearHand };
            for (int k = 0; k < kCardCount; ++k) {
                const WristSettings::Card& c = ui.wrist.cards[k];
                Target& t = targets[1 + k];
                if (!cardRt[k].shown || !c.open || !ui.wrist.watch)
                    continue;
                t.texW = static_cast<float>(kStatsWidth);
                t.texH = static_cast<float>(kStatsHeight);
                if (c.floating) {
                    t.on = true;
                    std::memcpy(t.world.m, c.pose, sizeof(c.pose));
                    t.widthM = c.width;
                    t.range = kFloatRange;
                } else {
                    t.on = valid(wearer) && hudAlpha > 0.5f && cardRt[k].placedTop >= 0;
                    t.world = Mul(H, StatsOverlayTransform(ui.wrist, cardRt[k].placedTop));
                    t.widthM = ui.wrist.size / 100.0f * kStatsWidth / kHudWidth;
                    t.range = kPointerRange;
                    t.onlyHand = 1 - wearHand;
                }
            }

            // Each hand's laser: the nearest thing it points at.
            struct Hit
            {
                int target = -1;
                float u = 0, v = 0, t = 0;
            } hit[2];
            vr::HmdMatrix34_t handPose[2]{};
            for (int h = 0; h < 2; ++h) {
                if (!valid(handDev[h]))
                    continue;
                handPose[h] = poses[handDev[h]].mDeviceToAbsoluteTracking;
                if (handDev[h] != tipDevice[h] || (!tipFound[h] && now - tipTried > std::chrono::seconds(3))) {
                    tipDevice[h] = handDev[h];
                    tipTried = now;
                    tipFound[h] = ControllerTip(handDev[h], h == 1, &tipOffset[h]);
                    Log("watch: %s pointer aims from %s", h ? "right" : "left",
                        tipFound[h] ? "the controller's laser tip" : "the controller's front (no tip found)");
                }
                const vr::HmdMatrix34_t T = Mul(handPose[h], tipOffset[h]);
                for (int i = 0; i < 1 + kCardCount; ++i) {
                    const Target& tg = targets[i];
                    if (!tg.on || (tg.onlyHand >= 0 && tg.onlyHand != h))
                        continue;
                    const vr::HmdMatrix34_t L = Inverse(tg.world);
                    float o[3], d[3]; // the ray in the target's own coordinates
                    for (int r = 0; r < 3; ++r) {
                        o[r] = L.m[r][0] * T.m[0][3] + L.m[r][1] * T.m[1][3] + L.m[r][2] * T.m[2][3] + L.m[r][3];
                        d[r] = -(L.m[r][0] * T.m[0][2] + L.m[r][1] * T.m[1][2] + L.m[r][2] * T.m[2][2]);
                    }
                    if (!(o[2] > -0.03f && d[2] < -0.05f))
                        continue; // behind it, or not aiming at it
                    const float t = -o[2] / d[2];
                    const float heightM = tg.widthM * tg.texH / tg.texW;
                    const float u = ((o[0] + d[0] * t) / tg.widthM + 0.5f) * tg.texW, v = (0.5f - (o[1] + d[1] * t) / heightM) * tg.texH;
                    // Only over a card itself (the rest of the image is see-through): the
                    // watch's / add-ons' cards on the wrist display, or this card.
                    auto over = [&](const ImVec4& r) { return r.z > r.x && u > r.x && u < r.z && v > r.y && v < r.w; };
                    const bool inside = i > 0 ? over(ui.cards[i - 1].rect) : over(ui.hudCards[0]) || over(ui.hudCards[1]);
                    if (inside && t > -0.03f && t < tg.range && (hit[h].target < 0 || t < hit[h].t))
                        hit[h] = { i, u, v, t };
                }
            }
            auto pointedBy = [&](int i) { // the hand pointing at target i (the nearer if both), or -1
                int best = -1;
                for (int h = 0; h < 2; ++h)
                    if (hit[h].target == i && (best < 0 || hit[h].t < hit[best].t))
                        best = h;
                return best;
            };
            auto inButton = [](const ImVec4& b, float u, float v, float margin) {
                return b.z > b.x && u > b.x - margin && u < b.z + margin && v > b.y - margin && v < b.w + margin;
            };

            // The pointer dots and what they're on: the watch's own buttons, the cards' header
            // buttons, and add-on buttons (on the wrist display: surface 0; on the add-on
            // panel card: surface 1). Each hand has its own dot and presses what it's on.
            auto findAddonButton = [&](int surface, float u, float v) {
                for (size_t j = 0; j < ui.addonButtons.size(); ++j)
                    if (ui.addonButtons[j].surface == surface && inButton(ui.addonButtons[j].rect, u, v, 4))
                        return static_cast<int>(j);
                return -1;
            };
            int handButton[2] = { -1, -1 }; // the watch / card header button each hand is on
            int handAddon[2] = { -1, -1 };  // the add-on button each hand is on
            {
                // The wrist display: only the hand not wearing it points there, so one dot.
                const int h = pointedBy(0);
                const bool on = h >= 0;
                const float u = on ? hit[h].u : 0, v = on ? hit[h].v : 0, depth = on ? hit[h].t : 0;
                if (on != ui.cursorOn || (on && (std::fabs(u - ui.cursor.x) > 1.0f || std::fabs(v - ui.cursor.y) > 1.0f ||
                                                    std::fabs(depth - ui.cursorDepth) > 0.002f))) {
                    ui.cursorOn = on;
                    ui.cursor = ImVec2(u, v);
                    ui.cursorDepth = depth;
                    ++watchVersion;
                }
                int hover = -1;
                for (int b = 0; on && b < 4; ++b)
                    if (inButton(ui.watchButtons[b], u, v, 5))
                        hover = b;
                if (hover != ui.watchHover) {
                    ui.watchHover = hover;
                    ++watchVersion;
                }
                if (on) {
                    handButton[h] = hover;
                    if (hover < 0)
                        handAddon[h] = findAddonButton(0, u, v);
                }
            }
            for (int k = 0; k < kCardCount; ++k) {
                Ui::CardView& view = ui.cards[k];
                int anyHover = -1;
                for (int h = 0; h < 2; ++h) {
                    const bool on = hit[h].target == 1 + k;
                    const float u = on ? hit[h].u : 0, v = on ? hit[h].v : 0, depth = on ? hit[h].t : 0;
                    if (on != view.cursorOn[h] || (on && (std::fabs(u - view.cursor[h].x) > 1.0f || std::fabs(v - view.cursor[h].y) > 1.0f ||
                                                             std::fabs(depth - view.cursorDepth[h]) > 0.004f))) {
                        view.cursorOn[h] = on;
                        view.cursor[h] = ImVec2(u, v);
                        view.cursorDepth[h] = depth;
                        ++cardRt[k].version;
                    }
                    int hover = -1;
                    for (int b = 0; on && b < 2; ++b)
                        if (inButton(view.buttons[b], u, v, 4))
                            hover = b;
                    if (hover != view.handHover[h]) {
                        view.handHover[h] = hover;
                        ++cardRt[k].version;
                    }
                    if (on) {
                        handButton[h] = hover;
                        if (hover < 0 && k >= kCardAddon)
                            handAddon[h] = findAddonButton(k, u, v);
                    }
                    if (hover >= 0)
                        anyHover = hover;
                }
                view.hover = anyHover;
            }
            auto redrawPanels = [&] { // (add-on buttons live on the panel cards too)
                for (int k = kCardAddon; k < kCardCount; ++k)
                    ++cardRt[k].version;
            };
            for (int h = 0; h < 2; ++h)
                if (handAddon[h] != ui.addonHover[h]) {
                    ui.addonHover[h] = handAddon[h];
                    ++watchVersion;
                    redrawPanels();
                }

            // Opening a card on the wrist puts any other wrist card away (they share the spot).
            auto closePanelCard = [&](int k) { // an add-on's own: closing it tells the add-on
                if (const addons::Host::SlotPanel sp = addonHost.PanelAt(k - kCardAddon); sp.panel)
                    addonHost.ClosePanel(*sp.addon, sp.panel->id);
            };
            auto openCard = [&](int k, bool open) {
                if (k >= kCardAddon) {
                    if (!open)
                        closePanelCard(k);
                } else {
                    ui.wrist.cards[k].open = open;
                }
                if (open && !ui.wrist.cards[k].floating)
                    for (int j = 0; j < kCardCount; ++j)
                        if (j != k && !ui.wrist.cards[j].floating && ui.wrist.cards[j].open) {
                            if (j >= kCardAddon)
                                closePanelCard(j);
                            else
                                ui.wrist.cards[j].open = false;
                        }
                saveWrist();
                ++watchVersion;
            };

            // Trigger presses: each hand acts on what its own laser is on. While it's on one
            // of our buttons, games don't see that trigger (no shooting while changing songs).
            for (int h = 0; h < 2; ++h) {
                const bool pulled = trigger[h] > 0.7f && !triggerWasDown[h];
                triggerWasDown[h] = trigger[h] > 0.7f || (triggerWasDown[h] && trigger[h] > 0.3f);
                const int i = hit[h].target;
                const int button = handButton[h];
                const bool onAddonButton = handAddon[h] >= 0;
                if (i < 0 || (button < 0 && !onAddonButton))
                    continue;
                driver(h ? "hold 1 2" : "hold 0 2");
                if (!pulled)
                    continue;
                buzz(h);
                if (onAddonButton) { // the add-on's own button: its on_button(id) runs
                    const Ui::AddonButton b = ui.addonButtons[handAddon[h]];
                    Log("watch: pressed %s's \"%s\"", b.addon->fileName.c_str(), b.id.c_str());
                    addonHost.PressButton(*b.addon, b.id);
                    ui.addonPress = handAddon[h];
                    pressedAt = now;
                    ++watchVersion;
                    redrawPanels();
                } else if (i == 0) {
                    static const char* const kNames[] = { "previous", "play/pause", "next", "performance" };
                    Log("watch: pressed %s", kNames[button]);
                    if (button == 3) {
                        openCard(kCardStats, !ui.wrist.cards[kCardStats].open);
                    } else if (ui.player) {
                        ui.player->Send(button == 0 ? media::Command::Previous : button == 1 ? media::Command::PlayPause : media::Command::Next);
                        if (button == 1) // show the new state right away; the real one follows
                            ui.watch.media.playing = !ui.watch.media.playing;
                    }
                    ui.watchPress = button;
                    pressedAt = now;
                    ++watchVersion;
                } else {
                    const int k = i - 1;
                    WristSettings::Card& c = ui.wrist.cards[k];
                    Log("watch: %s card: %s", k == kCardStats ? "performance" : "add-on",
                        button == 1 ? "closed" : c.floating ? "back on the wrist" : "popped out");
                    if (button == 1) {
                        openCard(k, false);
                    } else if (!c.floating) { // pop out: stays exactly where it is, now in the room
                        // Floating cards are drawn in the middle of their image, not at its
                        // bottom: move the overlay down by that much so the card stays put.
                        const ImVec4& r = ui.cards[k].rect;
                        const float shiftM = ((r.y + r.w) * 0.5f - kStatsHeight * 0.5f) * targets[i].widthM / kStatsWidth;
                        const vr::HmdMatrix34_t down = { { { 1, 0, 0, 0 }, { 0, 1, 0, -shiftM }, { 0, 0, 1, 0 } } };
                        const vr::HmdMatrix34_t placed = Mul(targets[i].world, down);
                        std::memcpy(c.pose, placed.m, sizeof(c.pose));
                        c.width = targets[i].widthM;
                        c.floating = true;
                        saveWrist();
                    } else {
                        c.floating = false;
                        openCard(k, true);
                    }
                    cardRt[k].moved = true;
                    ui.cards[k].press = button;
                    cardPressedAt = now;
                    ++cardRt[k].version;
                }
            }
            if ((ui.watchPress >= 0 || ui.addonPress >= 0) && now - pressedAt > std::chrono::milliseconds(250)) {
                ui.watchPress = ui.addonPress = -1;
                ++watchVersion;
                redrawPanels();
            }
            for (int k = 0; k < kCardCount; ++k)
                if (ui.cards[k].press >= 0 && now - cardPressedAt > std::chrono::milliseconds(250)) {
                    ui.cards[k].press = -1;
                    ++cardRt[k].version;
                }

            // Pointing at an add-on panel that has more lines than fit: the stick scrolls it
            // (and games don't see that stick meanwhile).
            for (int h = 0; h < 2; ++h) {
                const int card = hit[h].target - 1, slot = card - kCardAddon;
                if (slot < 0 || !ui.wrist.cards[card].open || ui.addonScrollMax[slot] <= 0 || cardRt[card].holder == h || grip[h] > 0.4f)
                    continue;
                driver(h ? "hold 1 1" : "hold 0 1");
                const float s = std::fabs(stickY[h]) > 0.15f ? stickY[h] : 0.0f;
                if (s != 0.0f) {
                    const float before = ui.addonScroll[slot];
                    ui.addonScroll[slot] = std::clamp(ui.addonScroll[slot] - s * 520.0f * dt, 0.0f, ui.addonScrollMax[slot]); // stick up = earlier lines
                    if (ui.addonScroll[slot] != before)
                        ++cardRt[card].version;
                }
            }

            // Grip a popped-out card while pointing at it to drag it; the stick pushes it away
            // or pulls it in along the laser. Gripping it with the other hand too: each hand
            // pins the spot its pointer is on, and the card moves, turns and scales so both
            // spots stay under their pointers.
            auto toHand = [](const vr::HmdMatrix34_t& hand, const float world[3], float out[3]) { // a world point, in hand coordinates
                const vr::HmdMatrix34_t inv = Inverse(hand);
                for (int r = 0; r < 3; ++r)
                    out[r] = inv.m[r][0] * world[0] + inv.m[r][1] * world[1] + inv.m[r][2] * world[2] + inv.m[r][3];
            };
            auto toWorld = [](const vr::HmdMatrix34_t& m, const float p[3], float out[3]) {
                for (int r = 0; r < 3; ++r)
                    out[r] = m.m[r][0] * p[0] + m.m[r][1] * p[1] + m.m[r][2] * p[2] + m.m[r][3];
            };
            auto hitPoint = [&](int h, float out[3]) { // where hand h's pointer is on its target, in the room
                const Target& tg = targets[hit[h].target];
                const float heightM = tg.widthM * tg.texH / tg.texW;
                const float local[3] = { (hit[h].u / tg.texW - 0.5f) * tg.widthM, (0.5f - hit[h].v / tg.texH) * heightM, 0.0f };
                toWorld(tg.world, local, out);
            };
            auto startTwoHands = [&](CardRuntime& rt, const WristSettings::Card& c) {
                std::memcpy(rt.twoHandStart.m, c.pose, sizeof(c.pose));
                rt.twoHandStartWidth = c.width;
                toWorld(handPose[rt.holder], rt.pin[rt.holder], rt.pinStart[rt.holder]);
                toWorld(handPose[rt.scaler], rt.pin[rt.scaler], rt.pinStart[rt.scaler]);
            };
            for (int h = 0; h < 2; ++h) {
                const bool gripped = grip[h] > 0.75f && !gripWasDownHand[h];
                gripWasDownHand[h] = grip[h] > 0.75f || (gripWasDownHand[h] && grip[h] > 0.4f);
                const int i = hit[h].target;
                if (!gripped || i < 1 || !ui.wrist.cards[i - 1].floating)
                    continue;
                const int k = i - 1;
                CardRuntime& rt = cardRt[k];
                float spot[3];
                hitPoint(h, spot);
                if (rt.holder < 0) {
                    rt.holder = h;
                    rt.holderDevice = handDev[h];
                    rt.grabOffset = Mul(Inverse(handPose[h]), targets[i].world);
                    toHand(handPose[h], spot, rt.pin[h]);
                    buzz(h);
                } else if (rt.holder != h && rt.scaler < 0) {
                    rt.scaler = h;
                    toHand(handPose[h], spot, rt.pin[h]);
                    // The holder's pin: where its pointer is now (or, if it's off the card,
                    // where it gripped).
                    if (hit[rt.holder].target == i) {
                        float other[3];
                        hitPoint(rt.holder, other);
                        toHand(handPose[rt.holder], other, rt.pin[rt.holder]);
                    }
                    startTwoHands(rt, ui.wrist.cards[k]);
                    buzz(h);
                }
            }
            for (int k = 0; k < kCardCount; ++k) {
                CardRuntime& rt = cardRt[k];
                WristSettings::Card& c = ui.wrist.cards[k];
                if (rt.holder < 0)
                    continue;
                if (!c.floating || !c.open) {
                    rt.holder = rt.scaler = -1;
                    continue;
                }
                // One of two hands letting go: the other keeps holding it, from where it is now.
                if (rt.scaler >= 0 && (grip[rt.scaler] < 0.4f || !valid(handDev[rt.scaler])))
                    rt.scaler = -1;
                if (grip[rt.holder] < 0.4f || !valid(handDev[rt.holder])) {
                    if (rt.scaler < 0) { // let go: stays there
                        rt.holder = -1;
                        rt.moved = true; // back to a fixed spot in the room
                        saveWrist();
                        continue;
                    }
                    rt.holder = rt.scaler;
                    rt.scaler = -1;
                    rt.holderDevice = handDev[rt.holder];
                    vr::HmdMatrix34_t now_;
                    std::memcpy(now_.m, c.pose, sizeof(c.pose));
                    rt.grabOffset = Mul(Inverse(handPose[rt.holder]), now_); // the other hand carries on from here
                }
                const int h = rt.holder;
                if (rt.scaler < 0) {
                    // One hand: it rides that hand (see the placement below).
                    rt.holderDevice = handDev[h];
                    // The stick pushes / pulls along where the laser points (its direction in
                    // the hand's own coordinates), and games don't see that stick meanwhile.
                    driver(h ? "hold 1 1" : "hold 0 1");
                    const float s = std::fabs(stickY[h]) > 0.15f ? stickY[h] : 0.0f;
                    if (s != 0.0f) {
                        const float dir[3] = { -tipOffset[h].m[0][2], -tipOffset[h].m[1][2], -tipOffset[h].m[2][2] };
                        const float step = s * 1.5f * dt; // up to 1.5 m/s
                        float p[3] = { rt.grabOffset.m[0][3] + dir[0] * step, rt.grabOffset.m[1][3] + dir[1] * step,
                            rt.grabOffset.m[2][3] + dir[2] * step };
                        const float dist = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
                        if ((dist > 0.12f || s > 0) && (dist < 5.0f || s < 0)) {
                            for (int r = 0; r < 3; ++r) {
                                rt.pin[h][r] += p[r] - rt.grabOffset.m[r][3]; // the grabbed spot moves with it
                                rt.grabOffset.m[r][3] = p[r];
                            }
                        }
                    }
                    const vr::HmdMatrix34_t held = Mul(handPose[h], rt.grabOffset);
                    std::memcpy(c.pose, held.m, sizeof(c.pose));
                    rt.moved = true;
                    continue;
                }
                // Two hands: from the card as it was when both gripped, turn by how the line
                // between the two pinned spots turned, scale by how much it stretched, and
                // anchor at the holder's spot. Both spots then land exactly under their hands.
                const int g = rt.scaler;
                float a[3], b[3];
                toWorld(handPose[h], rt.pin[h], a);
                toWorld(handPose[g], rt.pin[g], b);
                const float* a0 = rt.pinStart[h];
                const float* b0 = rt.pinStart[g];
                float v0[3] = { b0[0] - a0[0], b0[1] - a0[1], b0[2] - a0[2] }, v[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
                const float l0 = std::sqrt(v0[0] * v0[0] + v0[1] * v0[1] + v0[2] * v0[2]);
                const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                if (l0 < 0.01f || l < 0.01f)
                    continue;
                const float scale = std::clamp(l / l0, 0.12f / rt.twoHandStartWidth, 2.5f / rt.twoHandStartWidth);
                for (float& x : v0)
                    x /= l0;
                for (float& x : v)
                    x /= l;
                // The rotation taking v0 onto v (Rodrigues).
                const float axis[3] = { v0[1] * v[2] - v0[2] * v[1], v0[2] * v[0] - v0[0] * v[2], v0[0] * v[1] - v0[1] * v[0] };
                const float sn = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
                const float cs = v0[0] * v[0] + v0[1] * v[1] + v0[2] * v[2];
                float R[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
                if (sn > 1e-5f) {
                    const float kx = axis[0] / sn, ky = axis[1] / sn, kz = axis[2] / sn;
                    const float K[3][3] = { { 0, -kz, ky }, { kz, 0, -kx }, { -ky, kx, 0 } };
                    float K2[3][3];
                    for (int r = 0; r < 3; ++r)
                        for (int col2 = 0; col2 < 3; ++col2)
                            K2[r][col2] = K[r][0] * K[0][col2] + K[r][1] * K[1][col2] + K[r][2] * K[2][col2];
                    for (int r = 0; r < 3; ++r)
                        for (int col2 = 0; col2 < 3; ++col2)
                            R[r][col2] += sn * K[r][col2] + (1 - cs) * K2[r][col2];
                }
                const vr::HmdMatrix34_t& P0 = rt.twoHandStart;
                vr::HmdMatrix34_t P{};
                for (int r = 0; r < 3; ++r) {
                    for (int col2 = 0; col2 < 3; ++col2)
                        P.m[r][col2] = R[r][0] * P0.m[0][col2] + R[r][1] * P0.m[1][col2] + R[r][2] * P0.m[2][col2];
                    const float d[3] = { P0.m[0][3] - a0[0], P0.m[1][3] - a0[1], P0.m[2][3] - a0[2] };
                    P.m[r][3] = a[r] + scale * (R[r][0] * d[0] + R[r][1] * d[1] + R[r][2] * d[2]);
                }
                std::memcpy(c.pose, P.m, sizeof(c.pose));
                c.width = rt.twoHandStartWidth * scale;
                // When one hand lets go, the other carries on holding it from here.
                rt.grabOffset = Mul(Inverse(handPose[h]), P);
                rt.moved = true;
            }
        }

        // The cards: shown, placed and measured only while open (and, on the wrist, while
        // the watch is in view).
        bool cardDirty[kCardCount] = {};
        const bool panelsChanged = addonHost.HudVersion() != addonPanelSeen;
        addonPanelSeen = addonHost.HudVersion();
        for (int k = 0; k < kCardCount; ++k) {
            CardRuntime& rt = cardRt[k];
            const WristSettings::Card& c = ui.wrist.cards[k];
            if (rt.overlay == vr::k_ulOverlayHandleInvalid)
                continue;
            const bool wanted = ui.wrist.watch && c.open && (c.floating || (hudShown && hudAlpha > 0.05f));
            if (wanted && k == kCardStats && probe.Update()) {
                ui.perf = probe.Get();
                ++rt.version;
            }
            if (k >= kCardAddon && panelsChanged) // an add-on changed a panel
                ++rt.version;
            if (wanted) {
                if (c.floating && rt.holder >= 0 && rt.scaler < 0) {
                    // Held in one hand: it rides the controller, so SteamVR moves it in lockstep
                    // with your hand (no lag); the stick's push / pull updates it here. (Held in
                    // two, it's placed in the room each frame from both hands, below.)
                    vr::VROverlay()->SetOverlayWidthInMeters(rt.overlay, c.width);
                    vr::VROverlay()->SetOverlayTransformTrackedDeviceRelative(rt.overlay, rt.holderDevice, &rt.grabOffset);
                    vr::VROverlay()->SetOverlayAlpha(rt.overlay, 1.0f);
                    rt.onHand = true;
                    rt.placedFloating = false;
                } else if (c.floating) {
                    if (rt.moved || !rt.placedFloating || rt.onHand) {
                        rt.onHand = false;
                        vr::HmdMatrix34_t pose;
                        std::memcpy(pose.m, c.pose, sizeof(c.pose));
                        vr::VROverlay()->SetOverlayWidthInMeters(rt.overlay, c.width);
                        vr::VROverlay()->SetOverlayTransformAbsolute(rt.overlay, vr::TrackingUniverseStanding, &pose);
                        vr::VROverlay()->SetOverlayAlpha(rt.overlay, 1.0f);
                        rt.placedFloating = true;
                        rt.moved = false;
                    }
                } else {
                    // Just above the watch card (re-placed when the watch moves or resizes).
                    if (ui.hudCards[0].w > 0 &&
                        (ui.hudCards[0].y != rt.placedTop || rt.placedFor != ui.wristVersion || rt.placedFloating || rt.onHand)) {
                        rt.onHand = false;
                        rt.placedTop = ui.hudCards[0].y;
                        rt.placedFor = ui.wristVersion;
                        rt.placedFloating = false;
                        const vr::TrackedDeviceIndex_t hand = vr::VRSystem()->GetTrackedDeviceIndexForControllerRole(
                            ui.wrist.hand > 0.5f ? vr::TrackedControllerRole_RightHand : vr::TrackedControllerRole_LeftHand);
                        const vr::HmdMatrix34_t pose = StatsOverlayTransform(ui.wrist, rt.placedTop);
                        vr::VROverlay()->SetOverlayWidthInMeters(rt.overlay, ui.wrist.size / 100.0f * kStatsWidth / kHudWidth);
                        vr::VROverlay()->SetOverlayTransformTrackedDeviceRelative(rt.overlay, hand, &pose);
                    }
                    vr::VROverlay()->SetOverlayAlpha(rt.overlay, hudAlpha);
                }
            } else if (rt.shown) {
                rt.shown = false;
                vr::VROverlay()->HideOverlay(rt.overlay);
                rt.shownVersion = 0;
                rt.placedTop = -1;
                rt.holder = rt.scaler = -1;
                if (k == kCardStats) {
                    probe.Reset(); // no history carried across a closed card
                    ui.perf = perf::Stats();
                }
            }
            cardDirty[k] = wanted && (rt.version != rt.shownVersion || !rt.shown);
        }
        auto submitCards = [&] {
            for (int k = 0; k < kCardCount; ++k) {
                if (!cardDirty[k])
                    continue;
                CardRuntime& rt = cardRt[k];
                vr::Texture_t t{ rt.texture.texture.Get(), vr::TextureType_DirectX, vr::ColorSpace_Auto };
                vr::VROverlay()->SetOverlayTexture(rt.overlay, &t);
                if (!rt.shown) { // after the first texture, so it never flashes empty
                    vr::VROverlay()->ShowOverlay(rt.overlay);
                    rt.shown = true;
                }
                rt.shownVersion = rt.version;
            }
        };
        ID3D11RenderTargetView* cardRtvs[kCardCount] = {};
        bool anyCardDirty = false;
        for (int k = 0; k < kCardCount; ++k) {
            cardRtvs[k] = cardDirty[k] ? cardRt[k].texture.rtv.Get() : nullptr;
            anyCardDirty |= cardDirty[k];
        }
        bool anyCardShown = false;
        for (const CardRuntime& rt : cardRt)
            anyCardShown |= rt.shown;

        const bool hudDirty = hud != vr::k_ulOverlayHandleInvalid &&
                              (addonHost.HudVersion() != hudShownVersion || ui.wristVersion != hudShownWrist || watchVersion != hudShownWatch);

        if (!visible && drawnOnce) {
            wasVisible = false;
            if (hudDirty || anyCardDirty) { // only the wrist display / cards changed: draw just those
                io.DeltaTime = std::max(0.001f, std::chrono::duration<float>(now - last).count());
                last = now;
                RenderTo(context.Get(), nullptr, link, ui, hudDirty ? hudTexture.rtv.Get() : nullptr, false, cardRtvs);
                if (hudDirty)
                    submitHud();
                submitCards();
            }
            // Smooth while something can be grabbed, fades, can be pressed or dragged.
            Sleep((hudShown && (dashboardOpen || ui.wrist.watch)) || anyCardShown ? 11 : 50);
            continue;
        }
        const bool refreshed = link.Sync();
        if (hadInput)
            lastInput = now;
        wasVisible = visible;
        const bool recentInput = now - lastInput < std::chrono::milliseconds(300);
        if (recentInput || refreshed || ImGui::IsAnyItemActive() || !drawnOnce || hudDirty || anyCardDirty) {
            drawnOnce = true;
            io.DeltaTime = std::max(0.001f, std::chrono::duration<float>(now - last).count());
            last = now;
            RenderTo(context.Get(), panel.rtv.Get(), link, ui, hudDirty ? hudTexture.rtv.Get() : nullptr, true, cardRtvs);
            if (hudDirty)
                submitHud();
            submitCards();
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
bool g_shotStore = false; // --demo-store
int g_shotUpdate = 0; // --demo-update N: 1 available, 2 downloading, 3 ready, 4 failed
int g_shotBindEdit = -1;   // --bind-edit N: the Play space controls editor open on binding N
bool g_shotFloor = false;  // --floor: the Set floor steps showing
bool g_demoHealthy = false; // --screenshot ... --demo --healthy: no problems to show

void FillDemo(DriverLink& link, int step)
{
    const float wobble = std::sin(step * 0.7f);
    link.connected = true;
    link.stats = { { "connected", "1" }, { "streaming", "1" }, { "headset", "Quest Pro (FragmentsVR)" },
        { "headsetIp", "192.168.68.116" }, { "sendFps", std::to_string(89.5f + wobble * 0.6f) },
        { "mbps", std::to_string(144.0f + wobble * 9.0f) }, { "encodeMs", std::to_string(7.6f + wobble * 0.5f) },
        { "trackingHz", std::to_string(90.0f + wobble) }, { "gameAudio", "1" }, { "mic", "1" }, { "eyes", "1" }, { "face", "1" },
        { "headsetBattery", "73" }, { "headsetCharging", "0" }, { "wifiLinkMbps", "1201" }, { "wifiMhz", "5220" },
        { "wifiRssi", "-49" }, { "tuneState", "2" }, { "tuneRun", "1" }, { "tuneMaxOkMbps", "180" }, { "tuneFailedAtMbps", "200" },
        { "tuneRecommendedMbps", "155" }, { "tuneEncodeMs", "7.9" }, { "tuneRttMs", "4" }, { "renderFps", "61" },
        { "frameWaitMs", "9.4" }, { "gpuPriority", "high" }, { "videoLostRecent", "6" }, { "autoBitrate", "1" } };
    if (g_demoHealthy) {
        link.stats["renderFps"] = "90";
        link.stats["frameWaitMs"] = "0.4";
        link.stats["videoLostRecent"] = "0";
    }
    link.system.valid = true;
    link.system.gpuName = "NVIDIA GeForce RTX 2060 SUPER";
    // A few fake settings so pages, the restart bar and Undo can be checked without touching real ones.
    if (link.settings.empty()) {
        auto row = [](const char* key, const char* group, const char* label, const char* unit, const char* kind, float mn, float mx,
                       float v, bool live, float def, const char* desc, bool pending) {
            SettingRow r;
            r.key = key; r.group = group; r.label = label; r.unit = unit; r.kind = kind;
            r.min = mn; r.max = mx; r.value = v; r.live = live; r.defaultValue = def; r.description = desc; r.pending = pending;
            return r;
        };
        link.settings = {
            row("bitrateMbps", "Picture", "Bitrate", "Mbps", "int", 30, 200, 155, true, 150, "More bits = sharper image in motion.", false),
            row("autoBitrate", "Picture", "Auto bitrate", "", "bool", 0, 1, 1, true, 1, "Drops the bitrate for a moment when Wi-Fi starts losing video.", false),
            row("foveationDensity", "Picture", "Foveation: center detail", "x", "float", 1, 2, 1.4f, false, 1.3f,
                "How much extra detail the center of each lens gets compared to the edges.", true),
        };
    }
    link.system.cpu = 23;
    link.system.ramUsedMb = 14600;
    link.system.ramTotalMb = 32700;
    link.system.gpu = 88;
    link.system.vramUsedMb = 6240;
    link.system.vramTotalMb = 8192;
    link.system.procs = { { "VRChat.exe", 1, 9.5f, 4200, 61, 3100 }, { "Discord.exe", 2, 1.2f, 380, 2, 2700 },
        { "Discord.exe", 3, 0.4f, 210, 0, 2700 }, { "vrserver.exe", 4, 3.1f, 290, 8, 318 }, { "vrcompositor.exe", 5, 2.2f, 180, 14, 260 },
        { "fvr_settings.exe", 6, 0.3f, 45, 0.5f, 9 }, { "dwm.exe", 7, 0.8f, 120, 4, 640 }, { "chrome.exe", 8, 0.6f, 900, 1, 180 } };
    link.levels = { { "micRms", std::to_string(-22.0f + wobble * 4) }, { "micPeak", std::to_string(-9.0f + wobble * 3) },
        { "gameRms", std::to_string(-16.0f - wobble * 2) }, { "gamePeak", std::to_string(-4.0f - wobble) } };
    ++link.syncs;
    ++link.statsVersion;
}

bool g_shotNoWatch = false, g_shotNoMedia = false, g_shotStats = false; // --no-watch, --no-media, --stats
bool g_shotFloating = false; // --floating: cards as popped out
std::string g_shotPress;     // --press <id>: press add-ons' button <id> (after --wrist-replay)
int g_shotHover = -1;                               // --hover N: a watch button as if touched
std::wstring g_wristReplayLog; // --wrist-replay
double g_wristReplayAt = 0;    // --at

int RunScreenshot(const std::filesystem::path& out, int page, float baseSize, bool demo, int breakdown)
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
    ui.breakdown = breakdown;
    // Play space and body tracking with sample content (no SteamVR here).
    playspace::Engine playEngine;
    {
        playEngine.Init(std::filesystem::temp_directory_path() / "fvr_shot_play", false);
        playEngine.s.gravity = true;
        playEngine.s.gravityPreset = 3;
        playEngine.s.snap = 1;
        playspace::Offset o;
        o.x = 0.3f, o.z = -0.6f, o.yaw = 15.0f;
        playEngine.SetOffset(o);
        playEngine.spots = { { "Spot 1", o }, { "Spot 2", {} } };
        ui.play = &playEngine;
        if (g_shotBindEdit >= 0) {
            ui.bindEdit.key = g_shotBindEdit;
            ui.bindEdit.draft = playEngine.s.bind[g_shotBindEdit];
            ui.bindEdit.found = "Detected: stick click on the right controller";
        }
        if (g_shotFloor)
            playEngine.FloorBegin();
        Ui::BodyView& b = ui.body;
        b.valid = true;
        b.head[0] = 0.1f, b.head[1] = 1.68f, b.head[2] = -0.2f;
        b.headFwd[0] = 0.0f, b.headFwd[1] = -1.0f;
        b.hand[0] = b.hand[1] = true;
        const float hl[3] = { -0.28f, 1.05f, -0.45f }, hr[3] = { 0.42f, 1.15f, -0.5f };
        std::copy(hl, hl + 3, b.handPos[0]);
        std::copy(hr, hr + 3, b.handPos[1]);
        Ui::BodyView::Tracker t;
        t.role = 0, t.battery = 0.86f, t.p[0] = 0.1f, t.p[1] = 0.98f, t.p[2] = -0.2f;
        b.trackers.push_back(t);
        t.role = 1, t.battery = 0.88f, t.p[0] = -0.05f, t.p[1] = 0.1f, t.p[2] = -0.1f;
        b.trackers.push_back(t);
        t.role = 2, t.battery = 0.18f, t.p[0] = 0.27f, t.p[1] = 0.12f, t.p[2] = -0.3f;
        b.trackers.push_back(t);
        ui.viewYaw = 24, ui.viewPitch = 12;
    }
    g_updaterStarted = true; // no real check in a screenshot
    if (g_shotStore) { // --demo-store: a fixed list (one installed, one with an update, one new) and a result message
        g_store.DebugSet(Store::State::Ready,
            { { "slashco.lua", "SlashCo", "Round timer and the round's special items, on your wrist, plus your health.", "1.8", std::string(64, 'a') },
              { "vrchat.lua", "VRChat", "Time in the current instance, with the world's name and how many people are in it.", "1.4", std::string(64, 'b') },
              { "bingo.lua", "Bingo", "A bingo card on your wrist that ticks itself off as things happen in the world.", "1.0", std::string(64, 'c') } },
            "Updated SlashCo. Your old copy is kept as slashco.lua.bak");
    }
    if (g_shotUpdate) {
        const char* notes = "Quest app: pairing steps in the installer. SlashCo timer fixes. Several small bug fixes.";
        const Updater::State st[] = { Updater::State::Available, Updater::State::Available, Updater::State::Downloading,
            Updater::State::Ready, Updater::State::Failed };
        g_updater.DebugSet(st[std::clamp(g_shotUpdate, 1, 4)], "0.2.0-beta", notes, 0.42f, "The download did not match its checksum, so it was thrown away");
    }
    LoadLogo(device.Get(), ui);
    addons::Host addonHost;
    if (!g_wristReplayLog.empty() && g_wristReplayAt > 0)
        addonHost.TestRun(ExeDir() / "addons", g_wristReplayLog, g_wristReplayAt);
    else if (demo)
        addonHost.FillDemo();
    else
        addonHost.Start(ExeDir() / "addons");
    ui.addons = &addonHost;
    Offscreen hudTexture;
    hudTexture.Create(device.Get(), kHudWidth, kHudHeight);
    // The watch, with fixed sample content (--no-watch: without it; --no-media: nothing playing).
    ui.wrist.watch = !g_shotNoWatch;
    ui.watch.time = "21:55";
    ui.watch.date = "29/11/2026 Sunday";
    ui.watch.session = "2h 14m";
    if (!g_shotNoMedia)
        ui.watch.media = { true, "Let Me In", "Snowmine", "Spotify", true, true, true, true };
    // Headset and five trackers: what shows today (controllers need the DUMP grant).
    ui.watch.batteries = { { 0, 0.73f, false }, { 3, 0.86f, false }, { 3, 0.88f, false }, { 3, 0.89f, false }, { 3, 0.18f, false },
        { 3, 0.52f, true } };
    ui.watchHover = g_shotHover;
    // --stats: the performance card open, with sample numbers (out_stats.png). --press <id>:
    // add-ons' button <id> pressed, so an add-on can open its panel (out_panel.png).
    // --floating: cards as popped out.
    Offscreen cardTextures[kCardCount];
    for (Offscreen& t : cardTextures)
        t.Create(device.Get(), kStatsWidth, kStatsHeight);
    for (size_t from = 0; !g_shotPress.empty() && from <= g_shotPress.size();) { // --press a,b: several buttons, in order
        const size_t comma = g_shotPress.find(',', from);
        const std::string id = g_shotPress.substr(from, comma == std::string::npos ? std::string::npos : comma - from);
        for (auto& a : addonHost.List())
            addonHost.PressButton(*a, id);
        if (comma == std::string::npos)
            break;
        from = comma + 1;
    }
    ui.wrist.cards[kCardStats].open = g_shotStats;
    for (int s = 0; s < kPanelSlots; ++s)
        ui.wrist.cards[kCardAddon + s].open = addonHost.PanelAt(s).panel != nullptr;
    for (WristSettings::Card& c : ui.wrist.cards)
        c.floating = g_shotFloating;
    if (g_shotStats) {
        perf::Stats& s = ui.perf;
        s.valid = true;
        s.fps = 87;
        s.avgFps = 84.6f;
        s.targetFps = 90;
        s.gpuMs = 8.9f;
        s.cpuMs = 12.4f;
        for (int i = 0; i < 180; ++i) {
            s.gpuHistory.push_back(8.0f + 2.5f * std::sin(i * 0.21f) + (i % 37 == 0 ? 6 : 0));
            s.cpuHistory.push_back(9.5f + 3.5f * std::sin(i * 0.13f + 1) + (i % 23 == 0 ? 9 : 0));
        }
        s.gpuLoad = 53;
        s.gpuTempC = 67;
        s.vramUsedGb = 5.7f;
        s.vramTotalGb = 8.0f;
        s.cpuLoad = 43;
        s.ramUsedGb = 22.6f;
        s.ramTotalGb = 31.9f;
        s.dropped = 3980;
        s.reprojectedPct = 0;
    }

    const bool vr = !demo && InitVr(vr::VRApplication_Background, 1);
    DriverLink link;
    if (demo) {
        ui.tuneApplied = 1;                                      // show the finder's result
        if (!g_shotNoToast)
            ui.Changed("Applied the best settings", { { "bitrateMbps", 150.0f } }); // and an Undo toast
        for (int i = 0; i < 40; ++i) {
            FillDemo(link, i);
            io.DeltaTime = 1.0f / 60.0f;
            RenderTo(context.Get(), panel.rtv.Get(), link, ui);
        }
    } else {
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
    for (int i = 0; i < 8; ++i) { // a few frames so layout settles (auto-sized cards take a couple)
        io.DeltaTime = 1.0f / 60.0f;
        if (g_shotHover >= 0 && g_shotHover < 3 && ui.watchButtons[g_shotHover].z > 0) { // --hover: the pointer dot on it too
            const ImVec4& b = ui.watchButtons[g_shotHover];
            ui.cursorOn = true;
            ui.cursor = ImVec2((b.x + b.z) * 0.5f + 6, (b.y + b.w) * 0.5f + 4);
            ui.cursorDepth = 0.03f;
        }
        addonHost.Update();
        ID3D11RenderTargetView* rtvs[kCardCount] = {};
        for (int k = 0; k < kCardCount; ++k)
            rtvs[k] = cardTextures[k].rtv.Get();
        RenderTo(context.Get(), panel.rtv.Get(), link, ui, hudTexture.rtv.Get(), true, rtvs);
    }
    bool ok = SavePng(device.Get(), context.Get(), panel.texture.Get(), out);
    if (addonHost.HasHud() || ui.wrist.watch) { // the wrist display too, next to it
        std::filesystem::path hudOut = out;
        hudOut.replace_filename(out.stem().string() + "_wrist.png");
        ok = SavePng(device.Get(), context.Get(), hudTexture.texture.Get(), hudOut) && ok;
    }
    for (int k = 0; k < kCardCount; ++k) {
        if (!ui.wrist.cards[k].open)
            continue;
        std::filesystem::path cardOut = out;
        cardOut.replace_filename(out.stem().string() + (k == kCardStats ? "_stats.png" : k == kCardAddon ? "_panel.png" : "_panel" + std::to_string(k - kCardAddon + 1) + ".png"));
        ok = SavePng(device.Get(), context.Get(), cardTextures[k].texture.Get(), cardOut) && ok;
    }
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
    addons::Host addonHost;
    addonHost.SetLogger([](const std::string& line) { Log("%s", line.c_str()); });
    addonHost.Start(ExeDir() / "addons");
    ui.addons = &addonHost;
    ui.wrist = LoadWrist(addonHost.Folder());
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

// ---------------------------------------------------------------- restart helper

// `fvr_settings.exe --restart-steamvr "<SteamVR folder>"`, started by the panel's Restart
// button: closes SteamVR the way a user does (closing its status window: a normal shutdown,
// so SteamVR saves settings), waits for it to exit, then starts it again. The headset app
// reconnects by itself. Only force-closes if SteamVR is still running after 20 s.
std::vector<DWORD> FindProcesses(const wchar_t* exe)
{
    std::vector<DWORD> pids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return pids;
    PROCESSENTRY32W e{ sizeof(e) };
    for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e))
        if (_wcsicmp(e.szExeFile, exe) == 0)
            pids.push_back(e.th32ProcessID);
    CloseHandle(snap);
    return pids;
}

// Asks a process to close the way clicking its window's X does, and waits for it to exit.
bool CloseProcessNormally(DWORD pid, int timeoutMs)
{
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h)
        return true; // already gone
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            DWORD owner = 0;
            GetWindowThreadProcessId(hwnd, &owner);
            if (owner == static_cast<DWORD>(lp) && IsWindowVisible(hwnd))
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return TRUE;
        },
        static_cast<LPARAM>(pid));
    const bool exited = WaitForSingleObject(h, timeoutMs) == WAIT_OBJECT_0;
    CloseHandle(h);
    return exited;
}

int RunRestartSteamVr(const std::wstring& steamVrDir, DWORD gamePid)
{
    // A running game makes SteamVR ask "this will also quit <game>" on the desktop, where a
    // headset user can't see it. The user already confirmed in the panel, so close the game
    // first, normally, and SteamVR then shuts down without asking.
    if (gamePid) {
        Log("restart: closing the running game (pid %lu)", gamePid);
        if (!CloseProcessNormally(gamePid, 15000))
            Log("restart: the game didn't close in 15 s; SteamVR may ask on the desktop");
    }
    Log("restart: closing SteamVR");
    // Close vrmonitor's visible windows (the SteamVR status window), like the user would.
    const std::vector<DWORD> monitors = FindProcesses(L"vrmonitor.exe");
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            const auto* pids = reinterpret_cast<const std::vector<DWORD>*>(lp);
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (IsWindowVisible(hwnd) && std::find(pids->begin(), pids->end(), pid) != pids->end())
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&monitors));
    // Wait for a normal shutdown.
    for (int i = 0; i < 200 && !FindProcesses(L"vrserver.exe").empty(); ++i)
        Sleep(100);
    if (!FindProcesses(L"vrserver.exe").empty()) {
        Log("restart: SteamVR didn't close in 20 s; closing it forcibly");
        for (const wchar_t* exe : { L"vrmonitor.exe", L"vrserver.exe", L"vrcompositor.exe", L"vrdashboard.exe", L"vrwebhelper.exe" }) {
            for (DWORD pid : FindProcesses(exe)) {
                if (HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pid)) {
                    TerminateProcess(h, 1);
                    CloseHandle(h);
                }
            }
        }
        Sleep(1500);
    }
    Sleep(1000); // let SteamVR's helpers finish exiting
    std::wstring exe = steamVrDir + L"\\bin\\win64\\vrstartup.exe";
    std::wstring cmd = L"\"" + exe + L"\"";
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        Log("restart: couldn't start %ls (%lu)", exe.c_str(), GetLastError());
        return 1;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    Log("restart: SteamVR started again");
    return 0;
}

// Starts the restart helper as its own process (it has to outlive SteamVR and this panel).
bool StartRestartHelper(DWORD gamePid)
{
    char runtime[MAX_PATH * 2] = {};
    uint32_t needed = 0;
    if (!vr::VR_GetRuntimePath(runtime, sizeof(runtime), &needed))
        return false;
    wchar_t wruntime[MAX_PATH * 2] = {};
    MultiByteToWideChar(CP_UTF8, 0, runtime, -1, wruntime, MAX_PATH * 2);
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --restart-steamvr \"" + wruntime + L"\"";
    if (gamePid)
        cmd += L" --close-pid " + std::to_wstring(gamePid);
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr, nullptr, &si, &pi))
        return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR args, int)
{
    const std::wstring a = args ? args : L"";
    const size_t restart = a.find(L"--restart-steamvr");
    if (restart != std::wstring::npos) {
        OpenLog(L"fvr_restart.log");
        // --restart-steamvr "<SteamVR folder>" [--close-pid N]
        DWORD gamePid = 0;
        std::wstring rest = a.substr(restart + 17);
        const size_t cp = rest.find(L"--close-pid");
        if (cp != std::wstring::npos) {
            gamePid = static_cast<DWORD>(_wtoi(rest.c_str() + cp + 11));
            rest = rest.substr(0, cp);
        }
        rest.erase(0, rest.find_first_not_of(L" \""));
        rest.erase(rest.find_last_not_of(L" \"") + 1);
        return RunRestartSteamVr(rest, gamePid);
    }
    if (a.find(L"--vrview") != std::wstring::npos) {
        OpenLog(L"fvr_vrview.log");
        return RunVrView(inst);
    }
    OpenLog(L"fvr_settings.log");
    if (a.find(L"--desktop") != std::wstring::npos)
        return RunDesktop(inst);
    if (a.find(L"--test-updater") != std::wstring::npos) {
        // Check, download and verify against FVR_UPDATE_API (see updater.cpp); prints to fvr_updater_test.log, never installs.
        OpenLog(L"fvr_updater_test.log");
        Log("IsNewer 0.2.0-beta>0.1.0-beta %d, 0.1.0>0.1.0-beta %d, 0.1.0-beta>0.1.0 %d, 0.1.0-beta10>0.1.0-beta9 %d, same %d",
            Updater::IsNewer("0.2.0-beta", "0.1.0-beta"), Updater::IsNewer("0.1.0", "0.1.0-beta"),
            Updater::IsNewer("0.1.0-beta", "0.1.0"), Updater::IsNewer("0.1.0-beta10", "0.1.0-beta9"), Updater::IsNewer("0.1.0-beta", "0.1.0-beta"));
        g_updater.CheckNow();
        for (int i = 0; i < 200 && g_updater.Get().state == Updater::State::Checking; ++i)
            Sleep(100);
        Updater::Snapshot s = g_updater.Get();
        Log("check: state %d latest '%s' error '%s' page '%s' notes '%.60s'", (int)s.state, s.latest.c_str(), s.error.c_str(), s.pageUrl.c_str(), s.notes.c_str());
        if (s.state == Updater::State::Available) {
            g_updater.Download();
            for (int i = 0; i < 600 && g_updater.Get().state == Updater::State::Downloading; ++i)
                Sleep(100);
            s = g_updater.Get();
            Log("download: state %d error '%s' progress %.2f", (int)s.state, s.error.c_str(), s.progress);
        }
        return 0;
    }
    if (const size_t ts = a.find(L"--test-store"); ts != std::wstring::npos) {
        // --test-store <folder>: loads the store list (FVR_STORE_URL, see store.cpp) and installs every entry into <folder>.
        OpenLog(L"fvr_store_test.log");
        std::wstring folder = a.substr(ts + 12);
        folder.erase(0, folder.find_first_not_of(L" \""));
        folder.erase(folder.find_last_not_of(L" \"") + 1);
        std::filesystem::create_directories(folder);
        g_store.Refresh();
        for (int i = 0; i < 200 && g_store.Get().state == Store::State::Loading; ++i)
            Sleep(100);
        Store::Snapshot s = g_store.Get();
        Log("list: state %d, %d entries, error '%s'", (int)s.state, (int)s.entries.size(), s.error.c_str());
        for (const StoreEntry& e : s.entries) {
            g_store.Install(e, folder);
            Sleep(300);
            for (int i = 0; i < 300 && !g_store.Get().busyFile.empty(); ++i)
                Sleep(100);
            const Store::Snapshot r = g_store.Get();
            Log("install %s v%s: %s%s", e.file.c_str(), e.version.c_str(), r.messageBad ? "FAILED: " : "", r.message.c_str());
        }
        Log("safe names: '../x.lua' %d, 'a.lua' %d, 'a b.lua' %d, 'a.exe' %d", Store::SafeFileName("../x.lua"), Store::SafeFileName("a.lua"),
            Store::SafeFileName("a b.lua"), Store::SafeFileName("a.exe"));
        return 0;
    }
    if (const size_t tb = a.find(L"--test-bundled"); tb != std::wstring::npos) {
        // --test-bundled <bundled folder>: starts the add-on host with that bundled folder (user folder: FVR_ADDONS_DIR) and logs what it did.
        OpenLog(L"fvr_bundled_test.log");
        std::wstring dir = a.substr(tb + 14);
        dir.erase(0, dir.find_first_not_of(L" \""));
        dir.erase(dir.find_last_not_of(L" \"") + 1);
        addons::Host host;
        host.SetLogger([](const std::string& line) { Log("%s", line.c_str()); });
        host.Start(dir);
        Log("started");
        // The plugin setup, live: the VRChat add-on follows the real log and the others get its events.
        auto show = [&](const char* label) {
            for (int i = 0; i < 6; ++i) {
                host.Update();
                Sleep(150);
            }
            Log("--- %s", label);
            for (const auto& a : host.List()) {
                std::string hud;
                for (const auto& l : a->hud)
                    hud += " | " + l.text;
                Log("%s: %s%s%s%s", a->fileName.c_str(), a->L ? "running" : "stopped", a->waiting.empty() ? "" : (" (waiting for " + a->waiting + ")").c_str(),
                    a->error.empty() ? "" : (" ERROR " + a->error).c_str(), (hud + (a->note.empty() ? "" : "  NOTE: " + a->note)).c_str());
            }
            for (const std::string& line : host.SourceStatus())
                Log("source %s", line.c_str());
        };
        show("after start");
        for (const auto& a : host.List())
            if (a->fileName == "vrchat.lua") {
                host.SetEnabled(*a, false);
                show("vrchat.lua turned off");
                host.SetEnabled(*a, true);
                show("vrchat.lua turned on again");
                break;
            }
        return 0;
    }
    const size_t addonTest = a.find(L"--test-addons");
    if (addonTest != std::wstring::npos) {
        // --test-addons "<VRChat log>": run the bundled add-ons over it (see addons::Host::TestRun).
        OpenLog(L"fvr_addon_test.log");
        std::wstring file = a.substr(addonTest + 13);
        file.erase(0, file.find_first_not_of(L" \""));
        file.erase(file.find_last_not_of(L" \"") + 1);
        addons::Host host;
        host.SetLogger([](const std::string& line) { Log("%s", line.c_str()); });
        host.TestRun(ExeDir() / "addons", file);
        return 0;
    }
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
        const size_t bd = a.find(L"--breakdown");
        const int breakdown = bd == std::wstring::npos ? -1 : std::clamp(_wtoi(a.c_str() + bd + 11), 0, 3);
        g_demoHealthy = a.find(L"--healthy") != std::wstring::npos;
        g_shotStore = a.find(L"--demo-store") != std::wstring::npos;
        if (const size_t du = a.find(L"--demo-update"); du != std::wstring::npos)
            g_shotUpdate = _wtoi(a.c_str() + du + 13);
        g_shotNoToast = a.find(L"--no-toast") != std::wstring::npos;
        if (const size_t be = a.find(L"--bind-edit"); be != std::wstring::npos) // Play space page with the controls editor open
            g_shotBindEdit = std::clamp(_wtoi(a.c_str() + be + 11), 0, 3);
        g_shotFloor = a.find(L"--floor") != std::wstring::npos;
        if (const size_t sc = a.find(L"--scroll"); sc != std::wstring::npos)
            g_shotScroll = _wtoi(a.c_str() + sc + 8);
        g_shotNoWatch = a.find(L"--no-watch") != std::wstring::npos;
        g_shotNoMedia = a.find(L"--no-media") != std::wstring::npos;
        g_shotStats = a.find(L"--stats") != std::wstring::npos;
        if (const size_t pr = a.find(L"--press "); pr != std::wstring::npos) {
            std::wistringstream pin(a.substr(pr + 8));
            std::wstring id;
            pin >> id;
            g_shotPress = std::string(id.begin(), id.end());
        }
        g_shotFloating = a.find(L"--floating") != std::wstring::npos;
        if (const size_t hv = a.find(L"--hover"); hv != std::wstring::npos)
            g_shotHover = _wtoi(a.c_str() + hv + 7);
        // --wrist-replay <VRChat log> --at 2026.11.28-23:51:25: the wrist display as the
        // bundled add-ons drew it at that moment of the log.
        const size_t wr = a.find(L"--wrist-replay");
        const size_t at = a.find(L"--at");
        if (wr != std::wstring::npos && at != std::wstring::npos) {
            std::wistringstream logIn(a.substr(wr + 14));
            logIn >> g_wristReplayLog;
            std::tm tm{};
            if (swscanf_s(a.c_str() + at + 4, L" %d.%d.%d-%d:%d:%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
                    &tm.tm_hour, &tm.tm_min, &tm.tm_sec) == 6) {
                tm.tm_year -= 1900;
                tm.tm_mon -= 1;
                tm.tm_isdst = -1;
                g_wristReplayAt = static_cast<double>(std::mktime(&tm));
            }
        }
        return RunScreenshot(path, page, size, a.find(L"--demo") != std::wstring::npos, breakdown);
    }
    return RunOverlay();
}
