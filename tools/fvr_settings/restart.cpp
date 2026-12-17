// Restarting SteamVR from a separate process (so the panel can close with it).

#include "panel.h"

namespace panel {

// `fvr_settings.exe --restart-steamvr "<SteamVR folder>"`, started by the panel's Restart
// button: closes SteamVR the way a user does (closing its status window: a normal shutdown,
// so SteamVR saves settings), waits for it to exit, then starts it again. The headset app
// reconnects by itself. Only force-closes if SteamVR is still running after 20 s.
static std::vector<DWORD> FindProcesses(const wchar_t* exe)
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
static bool CloseProcessNormally(DWORD pid, int timeoutMs)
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

} // namespace panel
