// Logging, fonts and style, PNG load/save (WIC).

#include "panel.h"
#include "emoji_font.h"
#include <dbghelp.h>
#include <shlobj.h>
#include <atomic>
#include <csignal>
#include <exception>

namespace panel {

Fonts g_fonts;
static FILE* g_log = nullptr;
static std::wstring g_logPath; // (a crash report copies it)
static long long g_logBytes = 0; // written this run: past kLogMax it stops (a chatty add-on could fill a disk)
constexpr long long kLogMax = 32ll << 20;

void Log(const char* fmt, ...)
{
    if (!g_log)
        return;
    static std::mutex mutex; // the media thread logs too: keep lines whole
    std::lock_guard lock(mutex);
    if (g_logBytes > kLogMax)
        return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    int n = fprintf(g_log, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list args;
    va_start(args, fmt);
    n += vfprintf(g_log, fmt, args);
    va_end(args);
    fputc('\n', g_log);
    g_logBytes += n + 1;
    if (g_logBytes > kLogMax)
        fputs("(log full: nothing more is written this run)\n", g_log);
    fflush(g_log);
}

std::filesystem::path ExeDir()
{
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    return std::filesystem::path(exe).parent_path();
}

static void PruneCrashReports();

void OpenLog(const wchar_t* name)
{
    // The last run's log is kept as <name>.prev.log: after a crash, starting again would
    // otherwise wipe the only record of it.
    const std::filesystem::path path = ExeDir() / name;
    std::filesystem::path prev = path;
    prev.replace_extension(L".prev.log");
    MoveFileExW(path.c_str(), prev.c_str(), MOVEFILE_REPLACE_EXISTING);
    g_log = _wfsopen(path.c_str(), L"w", _SH_DENYNO); // readable while we run
    g_logPath = path.wstring();
    InstallCrashHandler();
    PruneCrashReports();
}

// ---- crash reports: a minidump and a copy of this run's log in Documents\FragmentsVR\Crash reports
// ("<date time> Panel.dmp" / ".txt", where the Debug page lists them), and a last log line.
static std::wstring g_crashFolder;
static wchar_t g_dumpPath[MAX_PATH * 2];

std::filesystem::path CrashFolder()
{
    PWSTR p = nullptr;
    std::filesystem::path out;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_CREATE, nullptr, &p)))
        out = std::filesystem::path(p) / L"FragmentsVR" / L"Crash reports";
    CoTaskMemFree(p);
    return out;
}
// Keeps the newest 10 crash reports (a dump and its log share a name; dumps can be tens of MB each).
static void PruneCrashReports()
{
    std::error_code ec;
    const std::filesystem::path dir = CrashFolder();
    if (dir.empty() || !std::filesystem::is_directory(dir, ec))
        return;
    std::map<std::wstring, std::filesystem::file_time_type> newest; // by name without extension
    for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
        if (!e.is_regular_file(ec))
            continue;
        const auto t = e.last_write_time(ec);
        auto& n = newest[e.path().stem().wstring()];
        n = std::max(n, t);
    }
    if (newest.size() <= 10)
        return;
    std::vector<std::pair<std::filesystem::file_time_type, std::wstring>> order;
    for (const auto& [stem, t] : newest)
        order.emplace_back(t, stem);
    std::sort(order.begin(), order.end(), std::greater<>());
    for (size_t i = 10; i < order.size(); ++i)
        for (const auto& e : std::filesystem::directory_iterator(dir, ec))
            if (e.path().stem().wstring() == order[i].second)
                std::filesystem::remove(e.path(), ec);
}
static EXCEPTION_POINTERS* g_crashInfo = nullptr;
static DWORD g_crashThread = 0;

static DWORD WINAPI WriteDumpThread(void*) // (its own stack: the crash may be a stack overflow)
{
    HANDLE f = CreateFileW(g_dumpPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return 1;
    MINIDUMP_EXCEPTION_INFORMATION mei{ g_crashThread, g_crashInfo, FALSE };
    const auto type = static_cast<MINIDUMP_TYPE>(MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules);
    const BOOL ok = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), f, type, g_crashInfo ? &mei : nullptr, nullptr, nullptr);
    CloseHandle(f);
    return ok ? 0 : 1;
}

static void CrashReport(const char* what, EXCEPTION_POINTERS* info)
{
    static std::atomic<bool> once{ false };
    if (once.exchange(true))
        return;
    SYSTEMTIME now;
    GetLocalTime(&now);
    wchar_t stamp[32];
    swprintf_s(stamp, L"%04d-%02d-%02d %02d-%02d-%02d", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    const wchar_t* folder = g_crashFolder.empty() ? L"." : g_crashFolder.c_str();
    swprintf_s(g_dumpPath, L"%s\\%s Panel.dmp", folder, stamp);
    if (g_log) { // (no Log(): its lock may be held by the thread that crashed)
        SYSTEMTIME t;
        GetLocalTime(&t);
        void* at = info && info->ExceptionRecord ? info->ExceptionRecord->ExceptionAddress : nullptr;
        const DWORD code = info && info->ExceptionRecord ? info->ExceptionRecord->ExceptionCode : 0;
        HMODULE mod = nullptr;
        char modName[MAX_PATH] = "?";
        if (at && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(at), &mod))
            GetModuleFileNameA(mod, modName, MAX_PATH);
        fprintf(g_log, "%02d:%02d:%02d.%03d CRASH: %s (code 0x%08lX at %p, %s+0x%llX, thread %lu), writing %ls\n", t.wHour, t.wMinute,
            t.wSecond, t.wMilliseconds, what, code, at, modName,
            static_cast<unsigned long long>(static_cast<const char*>(at) - reinterpret_cast<const char*>(mod)), GetCurrentThreadId(), g_dumpPath);
        fflush(g_log);
        // This run's log (ending with that line) next to it, as the report's summary.
        wchar_t txt[MAX_PATH * 2];
        swprintf_s(txt, L"%s\\%s Panel.txt", folder, stamp);
        if (!g_logPath.empty())
            CopyFileW(g_logPath.c_str(), txt, FALSE);
    }
    g_crashInfo = info;
    g_crashThread = GetCurrentThreadId();
    if (HANDLE th = CreateThread(nullptr, 0, WriteDumpThread, nullptr, 0, nullptr)) {
        WaitForSingleObject(th, 30000);
        CloseHandle(th);
    }
}

static LONG WINAPI OnUnhandled(EXCEPTION_POINTERS* info)
{
    CrashReport("unhandled exception", info);
    return EXCEPTION_EXECUTE_HANDLER; // (ends the process)
}

static void CrashHere(const char* what)
{
    // A real context for the dump: raise and catch a structured exception here.
    __try {
        RaiseException(0xE0465652, 0, 0, nullptr); // 'FVR'
    } __except (CrashReport(what, GetExceptionInformation()), EXCEPTION_EXECUTE_HANDLER) {
    }
    TerminateProcess(GetCurrentProcess(), 3);
}

void InstallCrashHandler()
{
    static bool done = false;
    if (done)
        return;
    done = true;
    std::error_code ec;
    const std::filesystem::path folder = CrashFolder();
    if (!folder.empty())
        std::filesystem::create_directories(folder, ec);
    if (!folder.empty() && std::filesystem::is_directory(folder, ec))
        g_crashFolder = folder.wstring();
    else
        g_crashFolder = ExeDir().wstring(); // (no Documents: next to the exe, as before)
    SetUnhandledExceptionFilter(OnUnhandled);
    std::set_terminate([] { CrashHere("std::terminate (an uncaught C++ exception)"); });
    _set_invalid_parameter_handler([](const wchar_t*, const wchar_t*, const wchar_t*, unsigned, uintptr_t) { CrashHere("invalid parameter to a C runtime function"); });
    _set_purecall_handler([] { CrashHere("pure virtual call"); });
    signal(SIGABRT, [](int) { CrashHere("abort()"); });
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
}
void SetupStyle(float baseSize)
{
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // nothing to remember about window layout
    g_fonts.base = baseSize;
    // Segoe UI, with Windows' Japanese, Chinese, Korean and symbol fonts behind it for
    // characters it lacks (VRChat names are full of them). Glyphs load only when used.
    // The files are mapped read-only, once each, and shared by every weight: reading them in
    // (ImGui's AddFontFromFileTTF) cost ~60 MB per weight, ~180 MB of RAM for the fallbacks.
    // Mapped, only the pages a glyph lookup touches are loaded, and they're the file's, not ours.
    auto addFont = [&](const char* path) -> ImFont* {
        auto add = [&](const char* file, ImFontConfig cfg) -> ImFont* {
            static std::map<std::string, std::pair<void*, int>> mapped; // kept for the process's life
            auto it = mapped.find(file);
            if (it == mapped.end()) {
                std::pair<void*, int> view(nullptr, 0);
                const HANDLE f = CreateFileA(file, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (f != INVALID_HANDLE_VALUE) {
                    LARGE_INTEGER size{};
                    if (GetFileSizeEx(f, &size) && size.QuadPart > 0 && size.QuadPart < INT_MAX) {
                        if (const HANDLE m = CreateFileMappingA(f, nullptr, PAGE_READONLY, 0, 0, nullptr)) {
                            if (void* data = MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0))
                                view = { data, static_cast<int>(size.QuadPart) };
                            CloseHandle(m); // the view keeps the mapping alive
                        }
                    }
                    CloseHandle(f);
                }
                it = mapped.emplace(file, view).first;
            }
            if (!it->second.first)
                return nullptr;
            cfg.FontDataOwnedByAtlas = false; // (ImGui must never free or copy the mapped view)
            return io.Fonts->AddFontFromMemoryTTF(it->second.first, it->second.second, baseSize, &cfg);
        };
        ImFont* font = add(path, ImFontConfig());
        if (!font)
            return nullptr;
        { // emoji in color, right behind the letters (emoji_font.cpp; it only answers for emoji)
            ImFontConfig emoji;
            emoji.MergeMode = true;
            emoji.DstFont = font;
            emoji.FontLoader = EmojiFontLoader();
            io.Fonts->AddFont(&emoji);
        }
        for (const char* fallback : { "C:\\Windows\\Fonts\\seguisym.ttf", "C:\\Windows\\Fonts\\YuGothM.ttc", "C:\\Windows\\Fonts\\msyh.ttc",
                 "C:\\Windows\\Fonts\\malgun.ttf", "C:\\Windows\\Fonts\\seguiemj.ttf" }) {
            ImFontConfig merge;
            merge.MergeMode = true;
            merge.DstFont = font;
            add(fallback, merge);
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
    g_fonts.impact = addFont("C:\\Windows\\Fonts\\impact.ttf");
    if (!g_fonts.impact)
        g_fonts.impact = g_fonts.bold;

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

// ---------------------------------------------------------------- images (WIC)

static ComPtr<IWICImagingFactory> Wic()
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

} // namespace panel
