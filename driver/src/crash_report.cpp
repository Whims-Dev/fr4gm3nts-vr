#include "crash_report.h"

#include "log.h"

#include <windows.h>
#include <dbghelp.h>
#include <shlobj.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fvr {

namespace {

// Our last log lines, newest last (a ring; a line being written while it's read can come out
// torn, which is fine for a crash report).
constexpr int kLines = 120, kLineLen = 300;
char g_lines[kLines][kLineLen];
std::atomic<unsigned> g_lineCount{ 0 };

std::wstring g_folder;   // Documents\FragmentsVR\Crash reports
std::wstring g_flagPath; // %LOCALAPPDATA%\FragmentsVR\driver_running.txt: there while a session runs
HMODULE g_module = nullptr;
std::atomic<bool> g_reported{ false };
EXCEPTION_POINTERS* g_info = nullptr;
DWORD g_thread = 0;
wchar_t g_dumpPath[MAX_PATH * 2];
LPTOP_LEVEL_EXCEPTION_FILTER g_previousFilter = nullptr;
std::atomic<bool> g_clean{ false }; // MarkCleanShutdown ran
wchar_t g_exitPath[MAX_PATH * 2];   // %LOCALAPPDATA%\FragmentsVR\last_exit.txt

std::wstring KnownFolder(const KNOWNFOLDERID& id)
{
    PWSTR p = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &p)))
        out = p;
    CoTaskMemFree(p);
    return out;
}

// "2026-12-09 16-04-43" (file names can't have ':').
void Stamp(wchar_t* out, size_t n, const SYSTEMTIME& t)
{
    swprintf_s(out, n, L"%04d-%02d-%02d %02d-%02d-%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
}

const char* CodeName(DWORD code)
{
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: return "access violation (bad memory read or write)";
    case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
    case EXCEPTION_PRIV_INSTRUCTION: return "privileged instruction";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer divide by zero";
    case EXCEPTION_IN_PAGE_ERROR: return "in-page error (memory that couldn't be read in)";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "array bounds exceeded";
    case 0xC0000409: return "stack buffer overrun / fail fast";
    case 0xE06D7363: return "uncaught C++ exception";
    default: return "exception";
    }
}

bool Fatal(DWORD code)
{
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION:
    case EXCEPTION_STACK_OVERFLOW:
    case EXCEPTION_ILLEGAL_INSTRUCTION:
    case EXCEPTION_PRIV_INSTRUCTION:
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
    case EXCEPTION_IN_PAGE_ERROR:
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
        return true;
    default:
        return false;
    }
}

void WriteAll(HANDLE f, const char* s)
{
    DWORD written = 0;
    WriteFile(f, s, static_cast<DWORD>(std::strlen(s)), &written, nullptr);
}

// Our remembered log lines, oldest first.
void WriteLogLines(HANDLE f)
{
    const unsigned count = g_lineCount.load();
    const unsigned first = count > kLines ? count - kLines : 0;
    for (unsigned i = first; i < count; ++i) {
        char line[kLineLen + 2];
        std::memcpy(line, g_lines[i % kLines], kLineLen);
        line[kLineLen - 1] = 0;
        strcat_s(line, "\r\n");
        WriteAll(f, line);
    }
}

DWORD WINAPI DumpThread(void*) // (its own stack: the crash may be a stack overflow)
{
    HANDLE f = CreateFileW(g_dumpPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return 1;
    MINIDUMP_EXCEPTION_INFORMATION mei{ g_thread, g_info, FALSE };
    const auto type = static_cast<MINIDUMP_TYPE>(MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules);
    const BOOL ok = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), f, type, g_info ? &mei : nullptr, nullptr, nullptr);
    CloseHandle(f);
    return ok ? 0 : 1;
}

// The linker's stamp in our own file. Built with /Brepro it is a hash of the contents ("dumpbin /headers" shows it
// as the time date stamp). Not __DATE__: that made every build differ, so every update looked like a driver update.
DWORD BuildId()
{
    const auto* base = reinterpret_cast<const unsigned char*>(g_module);
    if (!base)
        return 0;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    return reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew)->FileHeader.TimeDateStamp;
}

void Report(const char* how, EXCEPTION_POINTERS* info)
{
    if (g_reported.exchange(true) || g_folder.empty())
        return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t stamp[32];
    Stamp(stamp, 32, t);
    swprintf_s(g_dumpPath, L"%s\\%s SteamVR driver.dmp", g_folder.c_str(), stamp);
    wchar_t txtPath[MAX_PATH * 2];
    swprintf_s(txtPath, L"%s\\%s SteamVR driver.txt", g_folder.c_str(), stamp);

    const DWORD code = info && info->ExceptionRecord ? info->ExceptionRecord->ExceptionCode : 0;
    void* at = info && info->ExceptionRecord ? info->ExceptionRecord->ExceptionAddress : nullptr;
    HMODULE mod = nullptr;
    char modPath[MAX_PATH] = "?";
    if (at && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(at), &mod))
        GetModuleFileNameA(mod, modPath, MAX_PATH);
    const char* modName = std::strrchr(modPath, '\\') ? std::strrchr(modPath, '\\') + 1 : modPath;
    const unsigned long long offset = mod ? static_cast<unsigned long long>(static_cast<const char*>(at) - reinterpret_cast<const char*>(mod)) : 0;

    // The summary first (a crash file can be big and slow): it's what gets read.
    HANDLE f = CreateFileW(txtPath, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        char head[1200];
        snprintf(head, sizeof(head),
            "FragmentsVR crash report\r\n"
            "What: SteamVR (vrserver.exe) crashed\r\n"
            "When: %04d-%02d-%02d %02d:%02d:%02d\r\n"
            "Caught by: %s\r\n"
            "Problem: %s (code 0x%08lX)\r\n"
            "Where: %s+0x%llX (%s)\r\n"
            "In our code: %s\r\n"
            "Thread: %lu\r\n"
            "Driver build: %08lX\r\n"
            "Crash file: %ls\r\n"
            "\r\nOur last log lines:\r\n",
            t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, how, CodeName(code), code, modName, offset, modPath,
            mod == g_module ? "yes (driver_fragments.dll)" : "no", GetCurrentThreadId(), BuildId(), g_dumpPath);
        WriteAll(f, head);
        WriteLogLines(f);
        CloseHandle(f);
    }
    g_info = info;
    g_thread = GetCurrentThreadId();
    if (HANDLE th = CreateThread(nullptr, 0, DumpThread, nullptr, 0, nullptr)) {
        WaitForSingleObject(th, 30000);
        CloseHandle(th);
    }
    if (!g_flagPath.empty())
        DeleteFileW(g_flagPath.c_str()); // reported: next start needn't say it ended unexpectedly
}

// Sees every exception first. Only a fatal one in our own code is reported here; nothing is
// handled (SteamVR's own crash handling, if any, carries on as before).
LONG WINAPI OnVectored(EXCEPTION_POINTERS* info)
{
    if (!info || !info->ExceptionRecord || !Fatal(info->ExceptionRecord->ExceptionCode))
        return EXCEPTION_CONTINUE_SEARCH;
    HMODULE mod = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            static_cast<LPCWSTR>(info->ExceptionRecord->ExceptionAddress), &mod) &&
        mod == g_module)
        Report("our crash watch (a crash in the FragmentsVR driver)", info);
    return EXCEPTION_CONTINUE_SEARCH;
}

LONG WINAPI OnUnhandled(EXCEPTION_POINTERS* info)
{
    Report("Windows' unhandled-exception filter (a crash anywhere in SteamVR)", info);
    return g_previousFilter ? g_previousFilter(info) : EXCEPTION_CONTINUE_SEARCH;
}

// vrserver is quitting through Windows' normal exit (it called exit itself) without our Cleanup.
// A process killed from outside (TerminateProcess: Task Manager, a watchdog, another program) never
// gets here, so the next start can tell the two apart; the stack says who called the exit.
// Runs from DllMain under the loader lock, every other thread already gone: kernel32 and snprintf only.
void WriteExitRecord()
{
    if (g_clean.load() || !g_exitPath[0])
        return;
    HANDLE f = CreateFileW(g_exitPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    char line[400];
    snprintf(line, sizeof(line), "Exited: %04d-%02d-%02d %02d:%02d:%02d.%03d, thread %lu\r\nWho called the exit (innermost first):\r\n",
        t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, GetCurrentThreadId());
    WriteAll(f, line);
    void* frames[48];
    const USHORT n = CaptureStackBackTrace(0, 48, frames, nullptr);
    for (USHORT i = 0; i < n; ++i) {
        HMODULE mod = nullptr;
        char path[MAX_PATH] = "?";
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(frames[i]), &mod))
            GetModuleFileNameA(mod, path, MAX_PATH);
        const char* name = std::strrchr(path, '\\') ? std::strrchr(path, '\\') + 1 : path;
        const unsigned long long offset = mod ? static_cast<unsigned long long>(static_cast<const char*>(frames[i]) - reinterpret_cast<const char*>(mod)) : 0;
        snprintf(line, sizeof(line), "  %s+0x%llX\r\n", name, offset);
        WriteAll(f, line);
    }
    CloseHandle(f);
}

std::string ReadAll(const std::filesystem::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// SteamVR's log folder, from %LOCALAPPDATA%\openvr\openvrpaths.vrpath ("log" : [ "O:\\...\\logs" ]).
std::filesystem::path SteamVrLogFolder()
{
    const std::string j = ReadAll(std::filesystem::path(KnownFolder(FOLDERID_LocalAppData)) / L"openvr" / L"openvrpaths.vrpath");
    size_t k = j.find("\"log\"");
    if (k == std::string::npos || (k = j.find('[', k)) == std::string::npos || (k = j.find('"', k)) == std::string::npos)
        return {};
    std::string out;
    for (size_t i = k + 1; i < j.size() && j[i] != '"'; ++i) {
        if (j[i] == '\\' && i + 1 < j.size())
            ++i;
        out += j[i];
    }
    return std::filesystem::path(std::u8string(out.begin(), out.end()));
}

// The last session left its flag: SteamVR ended without our Cleanup and nothing caught a crash.
// exitRecord: what WriteExitRecord left (empty: the process didn't go through Windows' exit).
void ReportUnexpectedEnd(const std::string& startedAt, const std::string& exitRecord)
{
    const std::filesystem::path logs = SteamVrLogFolder();
    std::string prev = logs.empty() ? std::string() : ReadAll(logs / L"vrserver.previous.txt");
    // That file can hold several sessions (SteamVR restarted without rotating it): only the last
    // run of our driver counts.
    const size_t lastStart = prev.rfind("fragments: driver starting");
    if (lastStart != std::string::npos && prev.find("fragments: driver shutting down", lastStart) != std::string::npos)
        return; // it did shut down (the flag just wasn't removed)
    std::vector<std::string> lines;
    size_t pos = 0;
    while (pos < prev.size()) {
        size_t end = prev.find('\n', pos);
        if (end == std::string::npos)
            end = prev.size();
        std::string l = prev.substr(pos, end - pos);
        if (!l.empty() && l.back() == '\r')
            l.pop_back();
        lines.push_back(std::move(l));
        pos = end + 1;
    }
    const size_t first = lines.size() > 80 ? lines.size() - 80 : 0;
    const std::string lastLine = lines.empty() ? std::string() : lines.back();

    // When the PC last started ("YYYY-MM-DD HH:MM:SS" sorts like the time it is).
    FILETIME nowFt;
    GetSystemTimeAsFileTime(&nowFt);
    ULARGE_INTEGER u{};
    u.LowPart = nowFt.dwLowDateTime;
    u.HighPart = nowFt.dwHighDateTime;
    u.QuadPart -= GetTickCount64() * 10'000ull;
    FILETIME bootFt{ u.LowPart, u.HighPart }, bootLocal{};
    SYSTEMTIME boot{};
    FileTimeToLocalFileTime(&bootFt, &bootLocal);
    FileTimeToSystemTime(&bootLocal, &boot);
    char bootText[40];
    snprintf(bootText, sizeof(bootText), "%04d-%02d-%02d %02d:%02d:%02d", boot.wYear, boot.wMonth, boot.wDay, boot.wHour, boot.wMinute, boot.wSecond);
    const bool rebooted = std::string(bootText) > startedAt;

    const char* what = !exitRecord.empty()
        ? "SteamVR (vrserver.exe) quit on its own: it called Windows' exit without shutting the driver down"
        : rebooted ? "SteamVR (vrserver.exe) ended with the PC: Windows restarted (or lost power) during the session"
                   : "SteamVR (vrserver.exe) ended without going through Windows' exit: most likely killed from outside "
                     "(Task Manager, a watchdog, another program)";

    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t stamp[32];
    Stamp(stamp, 32, t);
    const std::filesystem::path txt = std::filesystem::path(g_folder) / (std::wstring(stamp) + L" SteamVR closed unexpectedly.txt");
    std::ofstream out(txt, std::ios::binary);
    out << "FragmentsVR crash report\r\n"
        << "What: " << what << "\r\n"
        << "No crash was caught. Noticed: when SteamVR started again\r\n"
        << "That session started: " << startedAt << "\r\n"
        << "Its log ended with: " << lastLine.substr(0, 24) << "\r\n"
        << "The PC started: " << bootText << "\r\n";
    if (!exitRecord.empty())
        out << "\r\n" << exitRecord;
    out << "\r\nThe end of SteamVR's log from that session (" << (logs / L"vrserver.previous.txt").string() << "):\r\n";
    for (size_t i = first; i < lines.size(); ++i)
        out << lines[i] << "\r\n";
    Log("crash report: the last SteamVR session ended unexpectedly (%s); saved %ls",
        !exitRecord.empty() ? "it quit on its own" : rebooted ? "the PC restarted" : "most likely killed from outside", txt.c_str());
}

} // namespace

void RememberLogLine(const char* line)
{
    SYSTEMTIME t;
    GetLocalTime(&t);
    const unsigned i = g_lineCount.fetch_add(1) % kLines;
    snprintf(g_lines[i], kLineLen, "%02d:%02d:%02d.%03d %s", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, line);
}

void InstallCrashRecorder()
{
    static bool done = false;
    if (done)
        return;
    done = true;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&InstallCrashRecorder), &g_module);
    const std::wstring docs = KnownFolder(FOLDERID_Documents);
    if (!docs.empty()) {
        std::error_code ec;
        const std::filesystem::path folder = std::filesystem::path(docs) / L"FragmentsVR" / L"Crash reports";
        std::filesystem::create_directories(folder, ec);
        g_folder = folder.wstring();
    }
    const std::wstring local = KnownFolder(FOLDERID_LocalAppData);
    if (!local.empty()) {
        std::error_code ec;
        const std::filesystem::path dir = std::filesystem::path(local) / L"FragmentsVR";
        std::filesystem::create_directories(dir, ec);
        g_flagPath = (dir / L"driver_running.txt").wstring();
        const std::wstring exitPath = (dir / L"last_exit.txt").wstring();
        const std::string startedAt = ReadAll(g_flagPath);
        const std::string exitRecord = ReadAll(exitPath);
        DeleteFileW(exitPath.c_str());
        if (!startedAt.empty() && !g_folder.empty())
            ReportUnexpectedEnd(startedAt, exitRecord);
        wcsncpy_s(g_exitPath, exitPath.c_str(), _TRUNCATE);
        SYSTEMTIME t;
        GetLocalTime(&t);
        char now[40];
        snprintf(now, sizeof(now), "%04d-%02d-%02d %02d:%02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        std::ofstream(g_flagPath, std::ios::binary) << now;
    }
    AddVectoredExceptionHandler(1, OnVectored);
    g_previousFilter = SetUnhandledExceptionFilter(OnUnhandled);
    Log("crash reports go to %ls", g_folder.c_str());
}

void MarkCleanShutdown()
{
    g_clean = true;
    if (!g_flagPath.empty())
        DeleteFileW(g_flagPath.c_str());
}

} // namespace fvr

// lpReserved set on DLL_PROCESS_DETACH: the whole process is exiting, not just this DLL unloading.
extern "C" BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_DETACH && reserved)
        fvr::WriteExitRecord();
    return TRUE;
}
