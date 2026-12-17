// FragmentsVR installer. One exe: the wizard (ImGui on D3D11, styled like docs/installer-mockup)
// with the files to install appended to the end of it (see scripts\make_installer.ps1).
//
//   fvr_setup.exe                 install wizard
//   fvr_setup.exe /uninstall      remove FragmentsVR (the installed copy of this exe, minus the payload)
//   /dryrun                       practice run: every screen works but nothing is written, registered or started
//   /skipreg                      test switch: leave SteamVR's driver list alone
//   /dir=<path>                   install folder (default %LOCALAPPDATA%\FragmentsVR)
//   /silent                       install (or uninstall) without a window; exit code 0 = done
//   uninstall.exe /quest          only the Your Quest page: puts the installed APK on a headset over USB
//                                 (the panel offers it when the Quest app is too old to update itself)
//   /update [/closepid=<pid>]     the panel's one-click update, no window: closes the game (pid) and SteamVR
//                                 normally, installs, starts SteamVR again; the result goes to
//                                 %LOCALAPPDATA%\FragmentsVR\update_result.txt for the panel to show
//   /update /live /panelpid=<pid> the same when only the panel changes: closes nothing. Waits for that panel to
//                                 quit, swaps the files (running ones are renamed out of the way), starts the new
//                                 panel. Refuses, changing nothing, if the driver differs (tools/live_files.h)
//   --shot <folder>               render every screen to PNG files and exit (no install)
//
// Payload layout, appended to the exe:  "FVRPAY01" u32 count { u16 pathLen, path (utf8, '/'), u64 size, bytes }...
// then the footer: u64 offsetOfPayload, "FVRFOOT1".
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
#include <iphlpapi.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <setupapi.h>
#include <newdev.h>
#include <softpub.h>
#include <wintrust.h>
#include <tlhelp32.h>
#include <wincodec.h>
#include <mmreg.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <atomic>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "../live_files.h"
#include "../version.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

namespace {

constexpr const char* kVersion = FVR_VERSION;
int kWidth = 980, kHeight = 620; // logical pixels, scaled by the monitor's DPI (the uninstaller is smaller)
constexpr wchar_t kUninstallKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\FragmentsVR";
constexpr wchar_t kAppKey[] = L"Software\\FragmentsVR";
// Voice Lab (the voice changer on the desktop) is optional: this file is skipped, and its Start menu shortcut not made, when it's off.
constexpr char kVoiceLabFile[] = "fragments/bin/win64/fvr_voicelab.exe";

// ---------------------------------------------------------------- strings, processes

std::string Narrow(const std::wstring& w)
{
    if (w.empty())
        return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring Widen(const std::string& s)
{
    if (s.empty())
        return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

// Runs a command hidden and returns its exit code (-1 if it could not start); output (stdout+stderr) in *out.
int RunProcess(const std::wstring& cmdLine, std::string* out = nullptr, DWORD timeoutMs = 120000)
{
    SECURITY_ATTRIBUTES sa{ sizeof sa, nullptr, TRUE };
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0))
        return -1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{ sizeof si };
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = nullptr;
    PROCESS_INFORMATION pi{};
    std::wstring mutableCmd = cmdLine;
    BOOL ok = CreateProcessW(nullptr, mutableCmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(wr);
    if (!ok) {
        CloseHandle(rd);
        return -1;
    }
    std::string text;
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(rd, buf, sizeof buf, &got, nullptr) && got)
        text.append(buf, got);
    CloseHandle(rd);
    DWORD code = (DWORD)-1;
    if (WaitForSingleObject(pi.hProcess, timeoutMs) == WAIT_OBJECT_0)
        GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    if (out)
        *out = text;
    return (int)code;
}

bool ProcessRunning(const wchar_t* exeName)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return false;
    PROCESSENTRY32W e{ sizeof e };
    bool found = false;
    for (BOOL more = Process32FirstW(snap, &e); more; more = Process32NextW(snap, &e))
        if (_wcsicmp(e.szExeFile, exeName) == 0) {
            found = true;
            break;
        }
    CloseHandle(snap);
    return found;
}

bool SteamVrRunning()
{
    return ProcessRunning(L"vrserver.exe") || ProcessRunning(L"vrmonitor.exe") || ProcessRunning(L"fvr_settings.exe");
}

fs::path SelfPath()
{
    wchar_t buf[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, buf, (DWORD)std::size(buf));
    return buf;
}

// ---------------------------------------------------------------- registry

std::wstring RegGet(const wchar_t* key, const wchar_t* name)
{
    wchar_t buf[1024];
    DWORD size = sizeof buf;
    if (RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS)
        return buf;
    return {};
}

void RegSet(const wchar_t* key, const wchar_t* name, const std::wstring& value)
{
    RegSetKeyValueW(HKEY_CURRENT_USER, key, name, REG_SZ, value.c_str(), (DWORD)((value.size() + 1) * sizeof(wchar_t)));
}

void RegSetDword(const wchar_t* key, const wchar_t* name, DWORD value)
{
    RegSetKeyValueW(HKEY_CURRENT_USER, key, name, REG_DWORD, &value, sizeof value);
}

// ---------------------------------------------------------------- SteamVR paths

// Entries of one list ("runtime", "external_drivers") in SteamVR's openvrpaths.vrpath.
std::vector<fs::path> ReadVrPathList(const std::string& key)
{
    std::vector<fs::path> result;
    wchar_t* local = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)))
        return result;
    std::ifstream in(fs::path(local) / L"openvr" / L"openvrpaths.vrpath");
    CoTaskMemFree(local);
    std::string line;
    bool inList = false;
    while (std::getline(in, line)) {
        size_t a = line.find_first_not_of(" \t\r");
        if (a == std::string::npos)
            continue;
        line = line.substr(a);
        if (line.rfind("\"" + key + "\"", 0) == 0) {
            inList = true;
        } else if (inList && line[0] == ']') {
            break;
        } else if (inList && line[0] == '"') {
            size_t q = line.find('"', 1);
            std::string p = line.substr(1, q == std::string::npos ? std::string::npos : q - 1);
            std::string unescaped;
            for (size_t i = 0; i < p.size(); ++i)
                if (p[i] == '\\' && i + 1 < p.size() && p[i + 1] == '\\')
                    unescaped += p[i++];
                else
                    unescaped += p[i];
            result.push_back(Widen(unescaped));
        }
    }
    return result;
}

fs::path FindSteamVrRuntime()
{
    std::error_code ec;
    for (const auto& p : ReadVrPathList("runtime"))
        if (fs::exists(p / L"bin" / L"win64" / L"vrpathreg.exe", ec))
            return p;
    std::wstring steam = RegGet(L"Software\\Valve\\Steam", L"SteamPath");
    std::replace(steam.begin(), steam.end(), L'/', L'\\');
    fs::path p = fs::path(steam) / L"steamapps" / L"common" / L"SteamVR";
    return fs::exists(p / L"bin" / L"win64" / L"vrpathreg.exe", ec) ? p : fs::path();
}

bool EndsWithFragments(const fs::path& p)
{
    std::wstring s = p.wstring();
    std::transform(s.begin(), s.end(), s.begin(), ::towlower);
    return s.size() >= 10 && s.compare(s.size() - 10, 10, L"\\fragments") == 0;
}

// Other registered copies of this driver (e.g. a development build), apart from `target`.
std::vector<fs::path> OtherDrivers(const fs::path& target)
{
    std::vector<fs::path> r;
    for (const auto& p : ReadVrPathList("external_drivers"))
        if (EndsWithFragments(p) && _wcsicmp(p.c_str(), target.c_str()) != 0)
            r.push_back(p);
    return r;
}

void VrPathReg(const fs::path& runtime, const wchar_t* verb, const fs::path& driver)
{
    RunProcess(L"\"" + (runtime / L"bin" / L"win64" / L"vrpathreg.exe").wstring() + L"\" " + verb + L" \"" + driver.wstring() + L"\"");
}

// ---------------------------------------------------------------- payload

struct PayloadEntry
{
    std::string path;
    uint64_t offset = 0, size = 0;
};

struct Payload
{
    fs::path exe;
    uint64_t start = 0; // where the payload begins in the exe (= size of the installer program itself)
    std::vector<PayloadEntry> entries;
    uint64_t total = 0, driverBytes = 0, voiceLabBytes = 0;
    bool valid() const { return !entries.empty(); }
};

Payload LoadPayload()
{
    Payload p;
    p.exe = SelfPath();
    std::ifstream in(p.exe, std::ios::binary);
    if (!in)
        return p;
    in.seekg(0, std::ios::end);
    uint64_t size = (uint64_t)in.tellg();
    if (size < 16)
        return p;
    char foot[16];
    in.seekg((std::streamoff)size - 16);
    in.read(foot, 16);
    if (memcmp(foot + 8, "FVRFOOT1", 8) != 0)
        return p;
    memcpy(&p.start, foot, 8);
    in.seekg((std::streamoff)p.start);
    char magic[8];
    uint32_t count = 0;
    in.read(magic, 8);
    in.read((char*)&count, 4);
    if (!in || memcmp(magic, "FVRPAY01", 8) != 0)
        return p;
    for (uint32_t i = 0; i < count && in; ++i) {
        uint16_t len = 0;
        PayloadEntry e;
        in.read((char*)&len, 2);
        e.path.resize(len);
        in.read(e.path.data(), len);
        in.read((char*)&e.size, 8);
        e.offset = (uint64_t)in.tellg();
        in.seekg((std::streamoff)e.size, std::ios::cur);
        if (!in)
            break;
        p.total += e.size;
        if (e.path == kVoiceLabFile)
            p.voiceLabBytes += e.size;
        else if (e.path.rfind("fragments/", 0) == 0)
            p.driverBytes += e.size;
        p.entries.push_back(e);
    }
    return p;
}

// ---------------------------------------------------------------- install state (shared with worker threads)

enum class Phase { Idle, Running, Ok, Failed };

struct Quest
{
    std::mutex mutex;
    struct Device
    {
        std::string serial, name;
    };
    std::vector<Device> devices;
    int unauthorized = 0, offline = 0;
    bool scanned = false;
    std::atomic<bool> scanning{ false };
    std::atomic<double> scanBegan{ 0 }; // when the running scan started: adb waits while Windows asks about its firewall prompt
    std::atomic<Phase> install{ Phase::Idle };
    std::atomic<float> pct{ 0 };
    std::string message; // result or error of the install
    std::string installedOn;
    double lastScan = -100;
};

struct Check
{
    std::string name, val;
    int level = 0; // 0 ok, 1 tip, 2 blocker
};

struct App
{
    bool removeSettings = false, removeAddons = false, confirmed = false;
    bool uninstallMode = false, skipReg = false, shotMode = false, dryRun = false;
    bool questOnly = false; // /quest: only the Your Quest page, with the installed APK (from the panel)
    bool updateMode = false; // /update: the panel's one-click update (no prompts)
    bool live = false; // /live: SteamVR keeps running, only the files in live_files.h may change
    fs::path dir;
    fs::path runtime;
    Payload payload;
    int step = 0; // 0 PC, 1 Install, 2 Quest, 3 Done, 4 All set
    bool scanning = true;
    double scanStart = 0;
    std::vector<Check> checks;
    bool canContinue = false;
    bool startSteam = true, helpOpen = false;
    bool voiceLab = true; // Install step: Voice Lab (remembered in the registry for updates)
    std::atomic<Phase> files{ Phase::Idle };
    std::atomic<float> filesPct{ 0 };
    std::mutex mutex;
    std::string filesError;
    std::string audioResult; // InstallSteamAudio's message, shown under the install progress
    Quest quest;
    bool closeAfterUninstall = false;
    bool adbUsed = false;
} g;

fs::path AdbExe() { return g.dir / L"tools" / L"adb" / L"adb.exe"; }

// ---------------------------------------------------------------- PC checks

std::string Trim(std::string s);

// A cable to the router is the best case for streaming.
bool HasWiredConnection()
{
    ULONG size = 0;
    GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_GATEWAYS, nullptr, nullptr, &size);
    std::vector<uint8_t> buf(size);
    auto* adapter = (IP_ADAPTER_ADDRESSES*)buf.data();
    if (size == 0 || GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_GATEWAYS, nullptr, adapter, &size) != NO_ERROR)
        return false;
    for (; adapter; adapter = adapter->Next)
        if (adapter->IfType == IF_TYPE_ETHERNET_CSMACD && adapter->OperStatus == IfOperStatusUp && adapter->FirstGatewayAddress)
            return true;
    return false;
}

// The channel of the Wi-Fi network this PC is on (1-14 is 2.4 GHz, higher is 5 or 6 GHz), 0 if unknown.
int WifiChannel()
{
    std::string out;
    RunProcess(L"netsh wlan show interfaces", &out, 8000);
    size_t pos = 0;
    while (pos < out.size()) {
        size_t nl = out.find('\n', pos);
        std::string line = Trim(out.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos));
        pos = nl == std::string::npos ? out.size() : nl + 1;
        if (line.size() > 7 && _strnicmp(line.c_str(), "Channel", 7) == 0) {
            size_t colon = line.find(':');
            if (colon != std::string::npos)
                return atoi(line.c_str() + colon + 1);
        }
    }
    return 0;
}

// ---------------------------------------------------------------- Steam's virtual audio devices
// The driver sends game sound to the headset and plays the headset mic through two virtual audio
// devices that come with Steam: "Steam Streaming Speakers" and "Steam Streaming Microphone". Steam
// only adds them the first time something streams from the PC (Remote Play, Steam Link), so many
// PCs don't have them. Steam keeps them in <Steam>\bin\drivers.exe, a zip archive signed by Valve
// whose drivers are signed by Microsoft: this unpacks the two from the PC's own Steam (with
// Windows' tar) and adds them the way Steam does, as root-enumerated devices.

const GUID kMediaClass = { 0x4d36e96c, 0xe325, 0x11ce, { 0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18 } };
const GUID kVerifyV2 = { 0xaac56b, 0xcd44, 0x11d0, { 0x8c, 0xc2, 0x00, 0xc0, 0x4f, 0xc2, 0x95, 0xee } }; // WINTRUST_ACTION_GENERIC_VERIFY_V2

struct SteamAudioDevice
{
    const wchar_t* hardwareId;
    const wchar_t* file; // in drivers/Windows10/x64/ (.inf, .sys; the .cat is lower case)
};
const SteamAudioDevice kSteamAudio[] = { { L"ROOT\\SteamStreamingSpeakers", L"SteamStreamingSpeakers" },
    { L"ROOT\\SteamStreamingMicrophone", L"SteamStreamingMicrophone" } };

// Goes through the present devices with this hardware ID; `visit` gets each one's instance ID
// ("ROOT\STEAMSTREAMINGMICROPHONE\0000") and returns false to stop.
template <typename Visit>
void ForEachDevice(const wchar_t* hardwareId, Visit visit)
{
    HDEVINFO set = SetupDiGetClassDevsW(&kMediaClass, nullptr, nullptr, DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE)
        return;
    SP_DEVINFO_DATA info{ sizeof(info) };
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &info); ++i) {
        wchar_t ids[1024] = {};
        if (!SetupDiGetDeviceRegistryPropertyW(set, &info, SPDRP_HARDWAREID, nullptr, reinterpret_cast<BYTE*>(ids), sizeof(ids) - 4, nullptr))
            continue;
        bool match = false;
        for (const wchar_t* p = ids; *p; p += wcslen(p) + 1)
            match = match || _wcsicmp(p, hardwareId) == 0;
        wchar_t instance[512] = {};
        if (match && SetupDiGetDeviceInstanceIdW(set, &info, instance, 512, nullptr) && !visit(set, info, std::wstring(instance)))
            break;
    }
    SetupDiDestroyDeviceInfoList(set);
}

std::vector<std::wstring> DeviceInstances(const wchar_t* hardwareId)
{
    std::vector<std::wstring> r;
    ForEachDevice(hardwareId, [&](HDEVINFO, SP_DEVINFO_DATA&, const std::wstring& id) { r.push_back(id); return true; });
    return r;
}

bool DevicePresent(const wchar_t* hardwareId)
{
    return !DeviceInstances(hardwareId).empty();
}

bool SteamAudioPresent()
{
    return std::all_of(std::begin(kSteamAudio), std::end(kSteamAudio), [](const SteamAudioDevice& d) { return DevicePresent(d.hardwareId); });
}

// Older FragmentsVR installers (0.1.3, 0.1.4) added the devices as ROOT\MEDIA\000N. Steam doesn't
// see those as its own and adds its pair (ROOT\STEAMSTREAMING...\0000) the next time it needs them,
// and with two copies of the same device the headset mic came through broken up and barely
// audible. Ours are the ROOT\MEDIA ones.
bool IsOurOldInstance(const std::wstring& id)
{
    return _wcsnicmp(id.c_str(), L"ROOT\\MEDIA\\", 11) == 0;
}

bool SteamAudioDuplicated()
{
    for (const auto& d : kSteamAudio)
        if (DeviceInstances(d.hardwareId).size() > 1)
            return true;
    return false;
}

// Removes our old copies where there are two (keeps Steam's own, or one of ours if all are ours).
// Needs administrator rights. Returns how many were removed, -1 if one couldn't be.
int RemoveDuplicateSteamAudio()
{
    int removed = 0;
    for (const auto& d : kSteamAudio) {
        const std::vector<std::wstring> all = DeviceInstances(d.hardwareId);
        if (all.size() < 2)
            continue;
        const bool steamHasOne = std::any_of(all.begin(), all.end(), [](const std::wstring& id) { return !IsOurOldInstance(id); });
        bool keptOne = steamHasOne;
        for (const std::wstring& id : all) {
            if (!IsOurOldInstance(id))
                continue;
            if (!keptOne) { // all are ours: keep the first
                keptOne = true;
                continue;
            }
            HDEVINFO set = SetupDiCreateDeviceInfoList(&kMediaClass, nullptr);
            SP_DEVINFO_DATA info{ sizeof(info) };
            const bool ok = set != INVALID_HANDLE_VALUE && SetupDiOpenDeviceInfoW(set, id.c_str(), nullptr, 0, &info) &&
                            SetupDiCallClassInstaller(DIF_REMOVE, set, &info);
            if (set != INVALID_HANDLE_VALUE)
                SetupDiDestroyDeviceInfoList(set);
            if (!ok)
                return -1;
            ++removed;
        }
    }
    return removed;
}

// IPolicyConfig: the undocumented interface the Sound control panel uses (EarTrumpet and SoundSwitch
// use it too). Only the vtable order up to SetEndpointVisibility matters.
MIDL_INTERFACE("f8679f50-850a-41cf-9c72-430f290290c8")
IPolicyConfig : public IUnknown
{
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, WAVEFORMATEX**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, INT, WAVEFORMATEX**) = 0;
    virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, WAVEFORMATEX*, WAVEFORMATEX*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR, INT, PINT64, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR, ERole) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetEndpointVisibility(PCWSTR, INT) = 0;
};
const CLSID kPolicyConfigClient = { 0x870af99c, 0x171d, 0x4f9e, { 0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9 } };
const PROPERTYKEY kEndpointFriendlyName = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14 };

// IDs of the Steam endpoints the FragmentsVR driver uses that are turned off in Sound settings: the
// playback side of both devices and the mic's recording side. Others (Steam's speakers also have
// recording endpoints such as "Internal AUX Jack") are left as they are.
std::vector<std::wstring> DisabledSteamEndpoints()
{
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    std::vector<std::wstring> r;
    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> en;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) {
        for (const auto& [flow, needle] : { std::pair{ eRender, L"Steam Streaming" }, std::pair{ eCapture, L"Steam Streaming Microphone" } }) {
            Microsoft::WRL::ComPtr<IMMDeviceCollection> list;
            UINT count = 0;
            if (FAILED(en->EnumAudioEndpoints(flow, DEVICE_STATE_DISABLED, &list)) || FAILED(list->GetCount(&count)))
                continue;
            for (UINT i = 0; i < count; ++i) {
                Microsoft::WRL::ComPtr<IMMDevice> dev;
                Microsoft::WRL::ComPtr<IPropertyStore> props;
                if (FAILED(list->Item(i, &dev)) || FAILED(dev->OpenPropertyStore(STGM_READ, &props)))
                    continue;
                PROPVARIANT name;
                PropVariantInit(&name);
                const bool steam = SUCCEEDED(props->GetValue(kEndpointFriendlyName, &name)) && name.vt == VT_LPWSTR &&
                                   wcsstr(name.pwszVal, needle) != nullptr;
                PropVariantClear(&name);
                LPWSTR id = nullptr;
                if (steam && SUCCEEDED(dev->GetId(&id))) {
                    r.push_back(id);
                    CoTaskMemFree(id);
                }
            }
        }
    }
    en.Reset(); // before CoUninitialize
    if (SUCCEEDED(init))
        CoUninitialize();
    return r;
}

// Turns Steam's audio endpoints back on where someone turned them off in Sound settings. The
// FragmentsVR driver only uses active ones, so a disabled pair means no headset sound or mic (seen
// when a duplicate pair had been disabled by hand and an update then removed the other copy).
// No administrator rights needed. Returns how many were turned on, -1 if one couldn't be.
int EnableSteamAudioEndpoints()
{
    const std::vector<std::wstring> ids = DisabledSteamEndpoints();
    if (ids.empty())
        return 0;
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int enabled = 0;
    {
        Microsoft::WRL::ComPtr<IPolicyConfig> policy;
        CoCreateInstance(kPolicyConfigClient, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&policy));
        for (const std::wstring& id : ids)
            if (enabled >= 0)
                enabled = policy && SUCCEEDED(policy->SetEndpointVisibility(id.c_str(), TRUE)) ? enabled + 1 : -1;
    }
    if (SUCCEEDED(init))
        CoUninitialize();
    return enabled;
}

// <Steam>\bin\drivers.exe, if Steam is installed.
fs::path SteamDriversArchive()
{
    wchar_t path[MAX_PATH] = {};
    DWORD size = sizeof(path);
    fs::path steam;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, path, &size) == ERROR_SUCCESS)
        steam = path;
    size = sizeof(path);
    if (steam.empty() &&
        RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam", L"InstallPath", RRF_RT_REG_SZ, nullptr, path, &size) == ERROR_SUCCESS)
        steam = path;
    std::error_code ec;
    const fs::path archive = steam.make_preferred() / L"bin" / L"drivers.exe";
    return !steam.empty() && fs::is_regular_file(archive, ec) ? archive : fs::path();
}

bool SignatureValid(const fs::path& file)
{
    WINTRUST_FILE_INFO fi{ sizeof(fi) };
    fi.pcwszFilePath = file.c_str();
    WINTRUST_DATA wd{ sizeof(wd) };
    wd.dwUIChoice = WTD_UI_NONE;
    wd.fdwRevocationChecks = WTD_REVOKE_NONE;
    wd.dwUnionChoice = WTD_CHOICE_FILE;
    wd.pFile = &fi;
    wd.dwStateAction = WTD_STATEACTION_VERIFY;
    GUID action = kVerifyV2;
    const LONG r = WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &wd);
    wd.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &wd);
    return r == ERROR_SUCCESS;
}

// Unpacks the two drivers from Steam's archive into a fresh temp folder; returns it ("" on failure).
fs::path UnpackSteamDrivers(const fs::path& archive)
{
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    const fs::path dir = fs::path(tmp) / L"FragmentsVR-steam-audio";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    wchar_t sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring cmd = L"\"" + (fs::path(sys) / L"tar.exe").wstring() + L"\" -xf \"" + archive.wstring() + L"\" -C \"" + dir.wstring() + L"\"";
    for (const auto& d : kSteamAudio) {
        std::wstring lower = d.file;
        std::transform(lower.begin(), lower.end(), lower.begin(), ::towlower);
        for (const std::wstring& f : { std::wstring(d.file) + L".inf", std::wstring(d.file) + L".sys", lower + L".cat" })
            cmd += L" drivers/Windows10/x64/" + f;
    }
    if (RunProcess(cmd, nullptr, 30000) != 0) {
        fs::remove_all(dir, ec);
        return {};
    }
    return dir;
}

fs::path SteamDriverInf(const fs::path& dir, const SteamAudioDevice& d)
{
    return dir / L"drivers" / L"Windows10" / L"x64" / (std::wstring(d.file) + L".inf");
}

// A root device with this hardware ID (instance ROOT\<enumName>\000N), then its driver: what
// "devcon install" does. Needs administrator rights.
bool AddSteamAudioDevice(const SteamAudioDevice& d, const wchar_t* enumName, const fs::path& inf)
{
    HDEVINFO set = SetupDiCreateDeviceInfoList(&kMediaClass, nullptr);
    if (set == INVALID_HANDLE_VALUE)
        return false;
    SP_DEVINFO_DATA info{ sizeof(info) };
    std::wstring ids = std::wstring(d.hardwareId) + L'\0' + L'\0';
    BOOL reboot = FALSE;
    const bool ok = SetupDiCreateDeviceInfoW(set, enumName, &kMediaClass, nullptr, nullptr, DICD_GENERATE_ID, &info) &&
                    SetupDiSetDeviceRegistryPropertyW(set, &info, SPDRP_HARDWAREID, reinterpret_cast<const BYTE*>(ids.c_str()),
                        static_cast<DWORD>(ids.size() * sizeof(wchar_t))) &&
                    SetupDiCallClassInstaller(DIF_REGISTERDEVICE, set, &info) &&
                    UpdateDriverForPlugAndPlayDevicesW(nullptr, d.hardwareId, inf.c_str(), INSTALLFLAG_FORCE, &reboot);
    if (!ok) { // don't leave a device without a driver behind
        const DWORD err = GetLastError();
        SetupDiCallClassInstaller(DIF_REMOVE, set, &info);
        SetLastError(err);
    }
    SetupDiDestroyDeviceInfoList(set);
    return ok;
}
// Adds whichever of the two devices is missing. Returns what to tell the user ("" = nothing to say).
std::string AddSteamAudioDevices()
{
    if (SteamAudioDuplicated()) {
        const int removed = RemoveDuplicateSteamAudio();
        if (removed < 0)
            return "Couldn't remove a second copy of Steam's audio devices: the headset mic may sound broken up.";
        if (SteamAudioPresent())
            return removed > 0 ? "Removed a second copy of Steam's audio devices (it made the headset mic sound broken up)." : std::string();
    }
    if (SteamAudioPresent())
        return {};
    const fs::path archive = SteamDriversArchive();
    if (archive.empty())
        return "Steam's audio devices are missing and Steam's driver files weren't found: no headset mic.";
    if (!SignatureValid(archive))
        return "Steam's audio devices are missing and Steam's driver files aren't signed as expected: no headset mic.";
    std::error_code ec;
    const fs::path dir = UnpackSteamDrivers(archive);
    if (dir.empty())
        return "Couldn't unpack Steam's audio drivers: no headset mic.";
    std::string result;
    for (const auto& d : kSteamAudio) {
        if (DevicePresent(d.hardwareId))
            continue;
        // Named like Steam names its own (ROOT\STEAMSTREAMINGMICROPHONE\000N), so Steam doesn't add a second pair.
        if (!AddSteamAudioDevice(d, d.file, SteamDriverInf(dir, d))) {
            char b[160];
            snprintf(b, sizeof b, "Couldn't add %ls (error %lu).", d.file, GetLastError());
            result += result.empty() ? b : std::string(" ") + b;
        }
    }
    fs::remove_all(dir, ec);
    return result.empty() ? "Added Steam's audio devices for headset sound and mic." : result;
}

// What "Turned them back on" adds to a message.
std::string EnabledNote(int enabled)
{
    return enabled > 0 ? "Turned Steam's audio devices back on (they were off in Sound settings)."
           : enabled < 0 ? "Steam's audio devices are off in Sound settings and couldn't be turned on: no headset sound or mic."
                         : std::string();
}

std::string JoinNotes(std::string a, const std::string& b)
{
    return a.empty() ? b : b.empty() ? a : a + " " + b;
}

// Adds or cleans up the devices (as administrator), then makes sure the pair that's left is on:
// after a duplicate is removed, the copy that stays may be the one someone turned off.
std::string InstallSteamAudio()
{
    std::string r = AddSteamAudioDevices();
    return JoinNotes(std::move(r), EnabledNote(EnableSteamAudioEndpoints()));
}

// --test-steam-audio-dupes (as administrator; a test, writes the result file): adds an old-style
// ROOT\MEDIA copy of the microphone, lets InstallSteamAudio clean it up, then adds a Steam-named one
// to show its instance ID and removes that again.
std::string TestSteamAudioDuplicates()
{
    auto list = [] {
        std::string r;
        for (const std::wstring& id : DeviceInstances(kSteamAudio[1].hardwareId))
            r += "  " + Narrow(id) + "\n";
        return r;
    };
    std::string r = "before:\n" + list();
    const fs::path archive = SteamDriversArchive();
    const fs::path dir = archive.empty() ? fs::path() : UnpackSteamDrivers(archive);
    if (dir.empty())
        return r + "unpack failed\n";
    const fs::path inf = SteamDriverInf(dir, kSteamAudio[1]);
    r += std::string("add old-style copy: ") + (AddSteamAudioDevice(kSteamAudio[1], L"MEDIA", inf) ? "ok" : "FAILED") + "\n" + list();
    r += std::string("duplicated: ") + (SteamAudioDuplicated() ? "yes" : "no") + "\n";
    r += "InstallSteamAudio: " + InstallSteamAudio() + "\n" + list();
    const std::vector<std::wstring> had = DeviceInstances(kSteamAudio[1].hardwareId);
    r += std::string("add Steam-named copy: ") + (AddSteamAudioDevice(kSteamAudio[1], kSteamAudio[1].file, inf) ? "ok" : "FAILED") + "\n" + list();
    for (const std::wstring& id : DeviceInstances(kSteamAudio[1].hardwareId)) {
        if (std::find(had.begin(), had.end(), id) != had.end())
            continue;
        HDEVINFO set = SetupDiCreateDeviceInfoList(&kMediaClass, nullptr);
        SP_DEVINFO_DATA info{ sizeof(info) };
        const bool ok = SetupDiOpenDeviceInfoW(set, id.c_str(), nullptr, 0, &info) && SetupDiCallClassInstaller(DIF_REMOVE, set, &info);
        SetupDiDestroyDeviceInfoList(set);
        r += "remove " + Narrow(id) + ": " + (ok ? "ok" : "FAILED") + "\n";
    }
    r += "after:\n" + list();
    std::error_code ec;
    fs::remove_all(dir, ec);
    return r;
}
bool Elevated()
{
    HANDLE token = nullptr;
    TOKEN_ELEVATION e{};
    DWORD size = 0;
    const bool ok = OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) &&
                    GetTokenInformation(token, TokenElevation, &e, sizeof(e), &size) && e.TokenIsElevated;
    if (token)
        CloseHandle(token);
    return ok;
}

fs::path SteamAudioResultFile()
{
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    return fs::path(tmp) / L"FragmentsVR-steam-audio.txt";
}

fs::path SelfPath();

// Adding drivers needs administrator rights; the installer runs as the user. So this runs itself
// with /steam-audio as administrator (one UAC prompt) and reads what it says.
std::string InstallSteamAudioElevated(bool wait = true)
{
    if (SteamAudioPresent() && !SteamAudioDuplicated())
        return EnabledNote(EnableSteamAudioEndpoints()); // turning endpoints on needs no prompt
    if (Elevated())
        return InstallSteamAudio();
    std::error_code ec;
    fs::remove(SteamAudioResultFile(), ec);
    const std::wstring exe = SelfPath().wstring();
    SHELLEXECUTEINFOW sei{ sizeof(sei) };
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = exe.c_str();
    sei.lpParameters = L"/steam-audio";
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei) || !sei.hProcess)
        return "Steam's audio devices weren't added (administrator permission was declined): no headset mic.";
    if (!wait) { // the one-click update: the prompt waits on the PC's screen, SteamVR starts meanwhile
        CloseHandle(sei.hProcess);
        return {};
    }
    WaitForSingleObject(sei.hProcess, 120000);
    CloseHandle(sei.hProcess);
    std::ifstream in(SteamAudioResultFile());
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    fs::remove(SteamAudioResultFile(), ec);
    if (text.empty()) // an administrator account of someone else has its own temp folder
        text = SteamAudioPresent() ? "Added Steam's audio devices for headset sound and mic." : "Steam's audio devices weren't added: no headset mic.";
    return text;
}

// /steam-audio-check: what InstallSteamAudio would do, without installing (a test, writes the
// result file).
std::string CheckSteamAudio()
{
    std::string r;
    for (const auto& d : kSteamAudio)
        for (const std::wstring& id : DeviceInstances(d.hardwareId))
            r += Narrow(d.hardwareId) + ": " + Narrow(id) + (IsOurOldInstance(id) ? " (old FragmentsVR copy)" : "") + "\n";
    for (const std::wstring& id : DisabledSteamEndpoints())
        r += "turned off in Sound settings: " + Narrow(id) + "\n";
    const fs::path archive = SteamDriversArchive();
    r += "archive: " + (archive.empty() ? std::string("not found") : Narrow(archive.wstring())) + "\n";
    if (archive.empty())
        return r;
    r += std::string("signature: ") + (SignatureValid(archive) ? "valid" : "INVALID") + "\n";
    wchar_t tmp[MAX_PATH], sys[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    GetSystemDirectoryW(sys, MAX_PATH);
    const fs::path dir = fs::path(tmp) / L"FragmentsVR-steam-audio-check";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    std::wstring cmd = L"\"" + (fs::path(sys) / L"tar.exe").wstring() + L"\" -xf \"" + archive.wstring() + L"\" -C \"" + dir.wstring() +
                       L"\" drivers/Windows10/x64/SteamStreamingMicrophone.inf drivers/Windows10/x64/SteamStreamingMicrophone.sys "
                       L"drivers/Windows10/x64/steamstreamingmicrophone.cat drivers/Windows10/x64/SteamStreamingSpeakers.inf "
                       L"drivers/Windows10/x64/SteamStreamingSpeakers.sys drivers/Windows10/x64/steamstreamingspeakers.cat";
    r += "tar exit: " + std::to_string(RunProcess(cmd, nullptr, 30000)) + "\n";
    for (const auto& e : fs::recursive_directory_iterator(dir, ec))
        if (e.is_regular_file())
            r += "  " + Narrow(e.path().filename().wstring()) + " " + std::to_string(e.file_size()) + "\n";
    fs::remove_all(dir, ec);
    r += std::string("elevated: ") + (Elevated() ? "yes" : "no") + "\n";
    return r;
}

void RunChecks()
{
    g.checks.clear();
    g.runtime = FindSteamVrRuntime();
    if (!g.runtime.empty())
        g.checks.push_back({ "SteamVR", "Installed", 0 });
    else
        g.checks.push_back({ "SteamVR not found", "Install it from Steam (it is free)", 2 });

    std::error_code ec;
    wchar_t sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    // The encoder runtimes ship with the display drivers (the driver picks by GPU vendor).
    if (fs::exists(fs::path(sys) / L"nvEncodeAPI64.dll", ec))
        g.checks.push_back({ "NVIDIA graphics card", "Video encoder (NVENC) found", 0 });
    else if (fs::exists(fs::path(sys) / L"amfrt64.dll", ec))
        g.checks.push_back({ "AMD graphics card", "Video encoder (AMF) found. AMD support is new", 1 });
    else
        g.checks.push_back({ "An NVIDIA or AMD graphics card is needed", "Intel cards are not supported yet", 2 });

    // How this PC reaches the router. Nothing is shown when it cannot be told.
    if (HasWiredConnection()) {
        g.checks.push_back({ "PC network", "Wired: best for streaming", 0 });
    } else if (int channel = WifiChannel()) {
        if (channel > 14)
            g.checks.push_back({ "PC network", "Wi-Fi on 5 or 6 GHz", 0 });
        else
            g.checks.push_back({ "PC network is on 2.4 GHz Wi-Fi", "A cable or 5 GHz Wi-Fi gives a better picture", 1 });
    }
    // Headset sound and mic go through Steam's virtual audio devices; most PCs lack them.
    if (!SteamAudioPresent()) {
        if (!SteamDriversArchive().empty())
            g.checks.push_back({ "Headset sound and mic", "Steam's audio devices will be added", 0 });
        else
            g.checks.push_back({ "Steam's audio devices not found", "No headset mic. Make sure Steam is installed", 1 });
    } else if (SteamAudioDuplicated()) {
        g.checks.push_back({ "Headset sound and mic", "A second copy of Steam's audio devices will be removed", 0 });
    } else if (!DisabledSteamEndpoints().empty()) {
        g.checks.push_back({ "Headset sound and mic", "Steam's audio devices are off in Sound settings and will be turned on", 0 });
    }
    // Only worth a row when there is something to say.
    if (!OtherDrivers(g.dir / L"fragments").empty())
        g.checks.push_back({ "Another FragmentsVR is registered", "It will be replaced", 1 });
    g.canContinue = std::none_of(g.checks.begin(), g.checks.end(), [](const Check& c) { return c.level == 2; });
}

// ---------------------------------------------------------------- install (worker)

void FailFiles(const std::string& why)
{
    {
        std::lock_guard lock(g.mutex);
        g.filesError = why;
    }
    g.files = Phase::Failed;
}

fs::path VoiceLabShortcut()
{
    wchar_t* programs = nullptr;
    fs::path p;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Programs, 0, nullptr, &programs)))
        p = fs::path(programs) / L"FragmentsVR Voice Lab.lnk";
    CoTaskMemFree(programs);
    return p;
}

// The Start menu entry for Voice Lab (made or removed to match the choice).
void UpdateVoiceLabShortcut(bool want)
{
    const fs::path lnk = VoiceLabShortcut();
    std::error_code ec;
    if (lnk.empty())
        return;
    if (!want) {
        fs::remove(lnk, ec);
        return;
    }
    const fs::path exe = g.dir / Widen(kVoiceLabFile);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> file;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) {
        link->SetPath(exe.c_str());
        link->SetWorkingDirectory(exe.parent_path().c_str());
        link->SetDescription(L"Try FragmentsVR's voice changer on any mic");
        link->SetIconLocation(exe.c_str(), 0);
        if (SUCCEEDED(link.As(&file)))
            file->Save(lnk.c_str(), TRUE);
    }
    CoUninitialize();
}

const wchar_t* kFreshExt = L".fvrnew"; // a live update's new file, before it takes its place
const wchar_t* kStaleExt = L".fvrold"; // the file it replaced (stays while a program still runs from it)

// What live updates left behind, once nothing uses it any more.
void RemoveLeftovers()
{
    std::error_code ec;
    std::vector<fs::path> gone;
    for (const wchar_t* sub : { L"fragments", L"tools" })
        for (fs::recursive_directory_iterator it(g.dir / sub, ec), end; !ec && it != end; it.increment(ec))
            if (it->path().extension() == kFreshExt || it->path().extension() == kStaleExt)
                gone.push_back(it->path());
    for (const auto& p : gone)
        fs::remove(p, ec);
}

bool CopyEntry(std::ifstream& in, const PayloadEntry& e, std::ostream& out, std::vector<char>& buf)
{
    in.clear();
    in.seekg((std::streamoff)e.offset);
    for (uint64_t left = e.size; left && in && out;) {
        const size_t n = (size_t)std::min<uint64_t>(left, buf.size());
        in.read(buf.data(), (std::streamsize)n);
        out.write(buf.data(), (std::streamsize)n);
        left -= n;
    }
    out.flush();
    return in && out;
}

// Is the installed file already exactly this one?
bool SameAsInstalled(std::ifstream& in, const PayloadEntry& e, std::vector<char>& buf)
{
    const fs::path dest = g.dir / Widen(e.path);
    std::error_code ec;
    if (fs::file_size(dest, ec) != e.size || ec)
        return false;
    std::ifstream have(dest, std::ios::binary);
    std::vector<char> other(buf.size());
    in.clear();
    in.seekg((std::streamoff)e.offset);
    for (uint64_t left = e.size; left;) {
        const size_t n = (size_t)std::min<uint64_t>(left, buf.size());
        if (!in.read(buf.data(), (std::streamsize)n) || !have.read(other.data(), (std::streamsize)n) || memcmp(buf.data(), other.data(), n) != 0)
            return false;
        left -= n;
    }
    return true;
}

// The files of a live update. Everything is written beside its place first; only then are the files swapped, by
// renaming (Windows allows that for a running program's file), and put back if one swap fails. Empty = done.
std::string SwapFiles(std::ifstream& in, std::vector<char>& buf)
{
    std::vector<const PayloadEntry*> changed;
    for (const auto& e : g.payload.entries) {
        if ((!g.voiceLab && e.path == kVoiceLabFile) || SameAsInstalled(in, e, buf))
            continue;
        if (!IsLiveFile(e.path))
            return "This update needs SteamVR to restart, so nothing was changed. Check for updates again.";
        changed.push_back(&e);
    }
    struct Swap { fs::path dest, fresh, stale; bool had = false; };
    std::vector<Swap> swaps;
    std::error_code ec;
    auto dropFresh = [&] {
        for (const auto& s : swaps)
            fs::remove(s.fresh, ec);
    };
    for (const auto* e : changed) {
        Swap s;
        s.dest = g.dir / Widen(e->path);
        s.fresh = s.dest.wstring() + kFreshExt;
        fs::create_directories(s.dest.parent_path(), ec);
        swaps.push_back(s);
        std::ofstream out(s.fresh, std::ios::binary | std::ios::trunc);
        if (!out || !CopyEntry(in, *e, out, buf)) {
            out.close();
            dropFresh();
            return "Could not write " + e->path + ", so nothing was changed.";
        }
    }
    for (size_t i = 0; i < swaps.size(); ++i) {
        Swap& s = swaps[i];
        for (int n = 0; n < 100; ++n) { // (an older one may still be running)
            s.stale = s.dest.wstring() + L"." + std::to_wstring(n) + kStaleExt;
            if (!fs::exists(s.stale, ec))
                break;
        }
        s.had = fs::exists(s.dest, ec);
        bool ok = !s.had || MoveFileExW(s.dest.c_str(), s.stale.c_str(), 0);
        if (ok && !MoveFileExW(s.fresh.c_str(), s.dest.c_str(), 0)) {
            if (s.had)
                MoveFileExW(s.stale.c_str(), s.dest.c_str(), 0);
            ok = false;
        }
        if (!ok) {
            for (size_t k = i; k-- > 0;) { // back to how it was, newest first
                fs::remove(swaps[k].dest, ec);
                if (swaps[k].had)
                    MoveFileExW(swaps[k].stale.c_str(), swaps[k].dest.c_str(), 0);
            }
            dropFresh();
            return "Could not replace " + Narrow(s.dest.filename().wstring()) + ", so nothing was changed.";
        }
    }
    return {};
}

void InstallFiles()
{
    if (g.dryRun) {
        for (int i = 1; i <= 40; ++i) {
            Sleep(60);
            g.filesPct = i / 40.0f;
        }
        g.files = Phase::Ok;
        return;
    }
    try {
        if (!g.live && SteamVrRunning()) {
            FailFiles("SteamVR is running. Close SteamVR (its window, not Task Manager), then try again.");
            return;
        }
        if (!g.payload.valid()) {
            FailFiles("This installer has no files inside it. Build it with scripts\\make_installer.ps1.");
            return;
        }
        std::error_code ec;
        // An adb server from an earlier run (or earlier install) keeps adb.exe locked.
        if (!g.live && fs::exists(AdbExe(), ec))
            RunProcess(L"\"" + AdbExe().wstring() + L"\" kill-server", nullptr, 10000);
        RemoveLeftovers();
        fs::create_directories(g.dir, ec);
        std::ifstream in(g.payload.exe, std::ios::binary);
        std::vector<char> buf(1 << 20);
        uint64_t done = 0;
        if (g.live) {
            if (std::string why = SwapFiles(in, buf); !why.empty()) {
                FailFiles(why);
                return;
            }
        }
        for (const auto& e : g.payload.entries) {
            if (g.live || (!g.voiceLab && e.path == kVoiceLabFile))
                continue;
            fs::path dest = g.dir / Widen(e.path);
            fs::create_directories(dest.parent_path(), ec);
            std::ofstream out(dest, std::ios::binary | std::ios::trunc);
            if (!out) {
                FailFiles("Could not write " + e.path);
                return;
            }
            in.seekg((std::streamoff)e.offset);
            uint64_t left = e.size;
            while (left) {
                size_t n = (size_t)std::min<uint64_t>(left, buf.size());
                in.read(buf.data(), (std::streamsize)n);
                out.write(buf.data(), (std::streamsize)n);
                left -= n;
                done += n;
                g.filesPct = 0.92f * (float)done / (float)std::max<uint64_t>(g.payload.total, 1);
            }
        }
        // Files an earlier version installed that this one no longer has: delete only those. The list of what
        // was installed (installed_files.txt, one relative path per line) is written below, so nothing
        // else in the folder, and nothing outside it, is ever touched. Settings and add-ons live elsewhere.
        {
            std::set<std::string> now;
            for (const auto& e : g.payload.entries)
                if (g.voiceLab || e.path != kVoiceLabFile) // (turned off now: an earlier copy is removed below)
                    now.insert(e.path);
            now.insert("uninstall.exe");
            const fs::path list = g.dir / L"installed_files.txt";
            std::ifstream old(list);
            const fs::path root = fs::weakly_canonical(g.dir, ec);
            std::vector<fs::path> dirs;
            for (std::string line; std::getline(old, line);) {
                while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
                    line.pop_back();
                if (line.empty() || now.count(line) || line.find("..") != std::string::npos || line.find(':') != std::string::npos ||
                    line[0] == '/' || line[0] == '\\')
                    continue;
                const fs::path file = g.dir / Widen(line);
                const fs::path canon = fs::weakly_canonical(file, ec);
                // Must really be inside the install folder (no tricks with links or odd names).
                if (ec || canon.native().size() <= root.native().size() || _wcsnicmp(canon.c_str(), root.c_str(), root.native().size()) != 0)
                    continue;
                if (g.live && !IsLiveFile(line)) { // SteamVR may be using it: the next full update removes it
                    if (fs::is_regular_file(file, ec))
                        now.insert(line);
                    continue;
                }
                if (fs::is_regular_file(file, ec) && fs::remove(file, ec))
                    dirs.push_back(file.parent_path());
            }
            old.close();
            for (auto d : dirs) // folders left empty by that
                while (d != g.dir && d.native().size() > g.dir.native().size() && fs::is_directory(d, ec) && fs::is_empty(d, ec) && fs::remove(d, ec))
                    d = d.parent_path();
            std::ofstream out(list, std::ios::trunc);
            for (const auto& n : now)
                if (n != "uninstall.exe")
                    out << n << "\n";
        }
        // The uninstaller is this program without the payload.
        {
            std::ofstream out(g.dir / L"uninstall.exe", std::ios::binary | std::ios::trunc);
            in.clear();
            in.seekg(0);
            uint64_t left = g.payload.start;
            while (left) {
                size_t n = (size_t)std::min<uint64_t>(left, buf.size());
                in.read(buf.data(), (std::streamsize)n);
                out.write(buf.data(), (std::streamsize)n);
                left -= n;
            }
        }
        std::wstring uninstall = L"\"" + (g.dir / L"uninstall.exe").wstring() + L"\" /uninstall";
        RegSet(kUninstallKey, L"DisplayName", L"FragmentsVR");
        RegSet(kUninstallKey, L"DisplayVersion", Widen(kVersion));
        RegSet(kUninstallKey, L"Publisher", L"FragmentsVR");
        RegSet(kUninstallKey, L"InstallLocation", g.dir.wstring());
        RegSet(kUninstallKey, L"UninstallString", uninstall);
        RegSetDword(kUninstallKey, L"NoModify", 1);
        RegSetDword(kUninstallKey, L"NoRepair", 1);
        RegSet(kAppKey, L"InstallDir", g.dir.wstring());
        RegSet(kAppKey, L"Driver", (g.dir / L"fragments").wstring());
        RegSet(kAppKey, L"VoiceLab", g.voiceLab ? L"1" : L"0");
        UpdateVoiceLabShortcut(g.voiceLab);
        g.filesPct = 0.95f;
        if (!g.skipReg && !g.live) { // (live: the driver is registered and running)
            if (g.runtime.empty()) {
                FailFiles("SteamVR was not found, so the driver could not be registered.");
                return;
            }
            RegSet(kAppKey, L"Runtime", g.runtime.wstring());
            for (const auto& other : OtherDrivers(g.dir / L"fragments"))
                VrPathReg(g.runtime, L"removedriver", other);
            VrPathReg(g.runtime, L"adddriver", g.dir / L"fragments");
        }
        g.filesPct = 0.97f;
        // During a one-click update nobody may be at the PC to answer the administrator prompt: it's
        // left on the screen and the update goes on (the driver picks the devices up when they appear).
        if (std::string audio = g.live ? std::string() : InstallSteamAudioElevated(!g.updateMode); !audio.empty()) {
            std::lock_guard lock(g.mutex);
            g.audioResult = std::move(audio);
        }
        g.filesPct = 1.0f;
        g.files = Phase::Ok;
    } catch (const std::exception& e) {
        FailFiles(std::string("Install failed: ") + e.what());
    }
}

// ---------------------------------------------------------------- Quest (workers)

const char* QuestName(const std::string& device)
{
    if (device == "hollywood") return "Quest 2";
    if (device == "seacliff") return "Quest Pro";
    if (device == "eureka") return "Quest 3";
    if (device == "stinson") return "Quest 3S";
    return nullptr;
}

std::string Trim(std::string s)
{
    size_t a = s.find_first_not_of(" \t\r\n");
    size_t b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

void QuestScan()
{
    if (g.dryRun) {
        Sleep(1200);
        std::lock_guard lock(g.quest.mutex);
        g.quest.devices = { { "demo", "Quest Pro (practice)" } };
        g.quest.scanned = true;
        g.quest.scanning = false;
        return;
    }
    g.adbUsed = true;
    std::string out;
    std::vector<Quest::Device> found;
    int unauthorized = 0, offline = 0;
    RunProcess(L"\"" + AdbExe().wstring() + L"\" devices", &out, 30000);
    size_t pos = 0;
    while (pos < out.size()) {
        size_t nl = out.find('\n', pos);
        std::string line = Trim(out.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos));
        pos = nl == std::string::npos ? out.size() : nl + 1;
        size_t tab = line.find('\t');
        if (tab == std::string::npos)
            continue;
        std::string serial = line.substr(0, tab), state = Trim(line.substr(tab + 1));
        if (state == "unauthorized") {
            ++unauthorized;
        } else if (state == "offline") {
            ++offline; // the headset is asleep or still waking up
        } else if (state == "device") {
            // Only Quest headsets: a phone on the cable must not get our app.
            std::string prop;
            RunProcess(L"\"" + AdbExe().wstring() + L"\" -s " + Widen(serial) + L" shell getprop ro.product.device", &prop, 15000);
            if (const char* name = QuestName(Trim(prop)))
                found.push_back({ serial, name });
        }
    }
    std::lock_guard lock(g.quest.mutex);
    g.quest.devices = found;
    g.quest.unauthorized = unauthorized;
    g.quest.offline = offline;
    g.quest.scanned = true;
    g.quest.scanning = false;
}

void QuestInstall()
{
    if (g.dryRun) {
        for (int i = 1; i <= 30; ++i) {
            Sleep(70);
            g.quest.pct = 0.1f + 0.9f * i / 30.0f;
        }
        std::lock_guard lock(g.quest.mutex);
        g.quest.installedOn = "Quest Pro (practice)";
        g.quest.install = Phase::Ok;
        return;
    }
    std::vector<Quest::Device> devices;
    {
        std::lock_guard lock(g.quest.mutex);
        devices = g.quest.devices;
    }
    g.adbUsed = true;
    std::string names;
    for (size_t i = 0; i < devices.size(); ++i) {
        g.quest.pct = 0.1f + 0.85f * (float)i / (float)devices.size();
        std::string out;
        // -g grants the app's permissions now (microphone; eye + face tracking on the Pro), so its
        // first launch asks nothing. The Quest step says so on screen; they can be turned off in
        // the headset's settings.
        int rc = RunProcess(L"\"" + AdbExe().wstring() + L"\" -s " + Widen(devices[i].serial) + L" install -r -g \"" +
                                (g.dir / L"quest" / L"FragmentsVR.apk").wstring() + L"\"", &out, 180000);
        if (rc != 0 || out.find("Success") == std::string::npos) {
            std::string last;
            size_t e = out.find_last_not_of(" \t\r\n");
            if (e != std::string::npos) {
                size_t s = out.find_last_of('\n', e);
                last = out.substr(s == std::string::npos ? 0 : s + 1, e - (s == std::string::npos ? 0 : s));
            }
            std::lock_guard lock(g.quest.mutex);
            g.quest.message = "Install on " + devices[i].name + " failed: " + Trim(last);
            g.quest.install = Phase::Failed;
            return;
        }
        // Let the app install its own updates (sent over the stream by the PC) without ever asking:
        // this is the "install unknown apps" switch for FragmentsVR alone, which the first update
        // would otherwise send the user into Settings for. Best effort: without it that first
        // update just asks in the headset.
        std::string op;
        RunProcess(L"\"" + AdbExe().wstring() + L"\" -s " + Widen(devices[i].serial) +
                       L" shell appops set com.fragmentsvr.client REQUEST_INSTALL_PACKAGES allow",
            &op, 15000);
        names += (names.empty() ? "" : ", ") + devices[i].name;
    }
    std::lock_guard lock(g.quest.mutex);
    g.quest.installedOn = names;
    g.quest.pct = 1.0f;
    g.quest.install = Phase::Ok;
}

void StopAdb()
{
    if (g.adbUsed && !g.dir.empty() && fs::exists(AdbExe()))
        RunProcess(L"\"" + AdbExe().wstring() + L"\" kill-server", nullptr, 10000);
}

// ---------------------------------------------------------------- uninstall (worker)

// Removes the "driver_fragments" object from one steamvr.vrsettings (plain text edit, a backup is kept beside it).
bool StripDriverSettings(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    if (!in)
        return false;
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    size_t key = text.find("\"driver_fragments\"");
    if (key == std::string::npos)
        return false;
    size_t open = text.find('{', key);
    if (open == std::string::npos)
        return false;
    int depth = 0;
    size_t close = std::string::npos;
    bool inString = false;
    for (size_t i = open; i < text.size(); ++i) {
        char c = text[i];
        if (inString) {
            if (c == '\\')
                ++i;
            else if (c == '"')
                inString = false;
        } else if (c == '"') {
            inString = true;
        } else if (c == '{') {
            ++depth;
        } else if (c == '}' && --depth == 0) {
            close = i;
            break;
        }
    }
    if (close == std::string::npos)
        return false;
    size_t from = key, to = close + 1;
    size_t after = text.find_first_not_of(" \t\r\n", to);
    if (after != std::string::npos && text[after] == ',') {
        to = after + 1; // it had a following entry: take its comma
    } else {
        size_t before = text.find_last_not_of(" \t\r\n", from - 1);
        if (before != std::string::npos && text[before] == ',')
            from = before; // it was the last entry: take the comma before it
    }
    std::error_code ec;
    fs::copy_file(file, fs::path(file).concat(L".fragmentsvr-backup"), fs::copy_options::overwrite_existing, ec);
    text.erase(from, to - from);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << text;
    return true;
}

fs::path DocumentsFragmentsDir()
{
    PWSTR docs = nullptr;
    fs::path result;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docs)))
        result = fs::path(docs) / L"FragmentsVR";
    CoTaskMemFree(docs);
    return result;
}

// The optional clean-up of what the user made: settings, and add-ons.
void RemoveUserData()
{
    std::error_code ec;
    fs::path mine = DocumentsFragmentsDir();
    if (g.removeSettings) {
        for (const auto& config : ReadVrPathList("config"))
            StripDriverSettings(config / L"steamvr.vrsettings");
        if (!mine.empty()) {
            fs::remove(mine / L"Add-ons" / L"wrist.ini", ec);
            fs::remove(mine / L"Add-ons" / L"disabled.txt", ec);
        }
    }
    if (g.removeAddons && !mine.empty() && _wcsicmp(mine.filename().c_str(), L"FragmentsVR") == 0)
        fs::remove_all(mine, ec);
    else if (!mine.empty()) {
        fs::remove(mine / L"Add-ons", ec); // only succeeds when empty
        fs::remove(mine, ec);
    }
}

void Uninstall()
{
    if (g.dryRun) {
        for (int i = 1; i <= 30; ++i) {
            Sleep(60);
            g.filesPct = i / 30.0f;
        }
        g.files = Phase::Ok;
        return;
    }
    try {
        if (SteamVrRunning()) {
            FailFiles("SteamVR is running. Close SteamVR (its window, not Task Manager), then try again.");
            return;
        }
        fs::path runtime = RegGet(kAppKey, L"Runtime");
        fs::path driver = RegGet(kAppKey, L"Driver");
        std::error_code ec;
        if (!runtime.empty() && fs::exists(runtime / L"bin" / L"win64" / L"vrpathreg.exe", ec))
            VrPathReg(runtime, L"removedriver", driver);
        g.filesPct = 0.3f;
        StopAdb();
        for (const wchar_t* sub : { L"fragments", L"quest", L"tools" })
            fs::remove_all(g.dir / sub, ec);
        g.filesPct = 0.7f;
        RemoveUserData();
        UpdateVoiceLabShortcut(false);
        g.filesPct = 0.85f;
        SHDeleteKeyW(HKEY_CURRENT_USER, kUninstallKey);
        SHDeleteKeyW(HKEY_CURRENT_USER, kAppKey);
        g.closeAfterUninstall = true;
        g.filesPct = 1.0f;
        g.files = Phase::Ok;
    } catch (const std::exception& e) {
        FailFiles(std::string("Uninstall failed: ") + e.what());
    }
}

// This program is running from the folder being removed: delete it (and the folder) once it exits.
void SpawnSelfDelete()
{
    std::wstring cmd = L"cmd.exe /C ping -n 3 127.0.0.1 >nul & del /f /q \"" + SelfPath().wstring() + L"\" & rmdir \"" + g.dir.wstring() + L"\"";
    STARTUPINFOW si{ sizeof si };
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
}

bool PickFolder(HWND owner, fs::path* result)
{
    ComPtr<IFileDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))))
        return false;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    dlg->SetTitle(L"Install FragmentsVR in");
    if (FAILED(dlg->Show(owner)))
        return false;
    ComPtr<IShellItem> item;
    PWSTR path = nullptr;
    if (FAILED(dlg->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
        return false;
    fs::path p = path;
    CoTaskMemFree(path);
    if (_wcsicmp(p.filename().c_str(), L"FragmentsVR") != 0)
        p /= L"FragmentsVR"; // never scatter our files across a shared folder
    *result = p;
    return true;
}

// ---------------------------------------------------------------- drawing

struct Fonts
{
    ImFont* regular = nullptr;
    ImFont* semibold = nullptr;
    ImFont* bold = nullptr;
} g_fonts;
ImTextureID g_logo = 0;
float g_k = 1.0f; // DPI scale

ImU32 C(int r, int g_, int b, float a = 1.0f) { return IM_COL32(r, g_, b, (int)(a * 255.0f + 0.5f)); }

// The settings panel's glitch-pop colors (tools/fvr_settings/panel.h, namespace col).
const ImU32 kAccent = IM_COL32(255, 61, 127, 255);  // hot pink
const ImU32 kAccent2 = IM_COL32(143, 155, 255, 255); // periwinkle: offset "sticker" shadows
const ImU32 kInk = IM_COL32(18, 6, 11, 255);         // text on pink / green / pale
const ImU32 kTrack = IM_COL32(44, 39, 64, 255);      // empty tracks, off switches
const ImU32 kTile = IM_COL32(18, 17, 31, 255);       // filled tiles
const ImU32 kText = IM_COL32(246, 243, 255, 255), kMuted = IM_COL32(138, 134, 164, 255), kBody = IM_COL32(170, 166, 196, 255);
const ImU32 kGood = IM_COL32(166, 230, 0, 255), kWarn = IM_COL32(255, 106, 77, 255), kBad = IM_COL32(255, 76, 91, 255);

float K(float v) { return v * g_k; }
float FS(float size) { return size * 1.2f * g_k; } // text is drawn a fifth larger than the mockup's CSS sizes
ImVec2 P(float x, float y) { return ImVec2(K(x), K(y)); }

ImVec2 TextSize(ImFont* f, float size, const char* s, float wrap = 0)
{
    return f->CalcTextSizeA(FS(size), FLT_MAX, wrap > 0 ? K(wrap) : 0.0f, s);
}

void Text(ImFont* f, float size, float x, float y, ImU32 col, const char* s, float wrap = 0)
{
    ImGui::GetWindowDrawList()->AddText(f, FS(size), P(x, y), col, s, nullptr, wrap > 0 ? K(wrap) : 0.0f);
}

void TextRight(ImFont* f, float size, float right, float y, ImU32 col, const char* s)
{
    ImVec2 sz = TextSize(f, size, s);
    ImGui::GetWindowDrawList()->AddText(f, FS(size), ImVec2(K(right) - sz.x, K(y)), col, s);
}

void TextCenter(ImFont* f, float size, float cx, float y, ImU32 col, const char* s)
{
    ImVec2 sz = TextSize(f, size, s);
    ImGui::GetWindowDrawList()->AddText(f, FS(size), ImVec2(K(cx) - sz.x * 0.5f, K(y)), col, s);
}

// Centered on a point both ways (numbers inside circles).
void TextCenterAt(ImFont* f, float size, float cx, float cy, ImU32 col, const char* s)
{
    ImVec2 sz = TextSize(f, size, s);
    ImGui::GetWindowDrawList()->AddText(f, FS(size), ImVec2(K(cx) - sz.x * 0.5f, K(cy) - sz.y * 0.5f), col, s);
}

// Text with the mockup's cyan/pink fringe.
float LineH(ImFont* f, float size) { return TextSize(f, size, "Ag").y / g_k; }

void TextMid(ImFont* f, float size, float x, float cy, ImU32 col, const char* s)
{
    Text(f, size, x, cy - LineH(f, size) * 0.5f, col, s);
}

void TextRightMid(ImFont* f, float size, float right, float cy, ImU32 col, const char* s)
{
    TextRight(f, size, right, cy - LineH(f, size) * 0.5f, col, s);
}

// A title with a smaller line under it, the pair centered on cy.
void TwoLine(float x, float cy, const char* title, const char* sub)
{
    float th = LineH(g_fonts.semibold, 14), sh = LineH(g_fonts.regular, 12);
    float top = cy - (th + sh + 3) * 0.5f;
    Text(g_fonts.semibold, 14, x, top, kText, title);
    Text(g_fonts.regular, 12, x, top + th + 3, kMuted, sub);
}

void FringeText(ImFont* f, float size, float x, float y, const char* s, float fringeAlpha = 0.6f)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // The glitch split: pink to the left, periwinkle to the right, white on top.
    dl->AddText(f, FS(size), P(x - 1.5f, y), C(255, 61, 127, fringeAlpha), s);
    dl->AddText(f, FS(size), P(x + 1.5f, y), C(143, 155, 255, fringeAlpha), s);
    dl->AddText(f, FS(size), P(x, y), kText, s);
}

void GradientRect(ImVec2 a, ImVec2 b, float rounding, ImU32 c0, ImU32 c1, bool horizontal)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (rounding <= 0.0f) { // square corners: per-corner colours keep the alpha
        if (horizontal)
            dl->AddRectFilledMultiColor(a, b, c0, c1, c1, c0);
        else
            dl->AddRectFilledMultiColor(a, b, c0, c0, c1, c1);
        return;
    }
    int start = dl->VtxBuffer.Size;
    dl->AddRectFilled(a, b, IM_COL32_WHITE, rounding);
    ImVec2 p0 = a, p1 = horizontal ? ImVec2(b.x, a.y) : ImVec2(a.x, b.y);
    ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, start, dl->VtxBuffer.Size, p0, p1, c0, c1);
}

void Card(float x, float y, float w, float h)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(P(x, y), P(x + w, y + h), kTile, K(16)); // a filled tile, like the panel's
}

void Separator(float x0, float x1, float y)
{
    ImGui::GetWindowDrawList()->AddLine(P(x0, y), P(x1, y), C(255, 255, 255, 0.07f));
}

void Poly3(ImDrawList* dl, ImVec2 a, ImVec2 b, ImVec2 c, ImU32 col, float th)
{
    ImVec2 pts[3] = { a, b, c };
    dl->AddPolyline(pts, 3, col, 0, th);
}

void Icon(float cx, float cy, int level) // 0 ok, 1 tip, 2 blocker
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 c = P(cx, cy);
    float r = K(9);
    if (level == 0) {
        dl->AddCircleFilled(c, r + K(1), kGood, 32);
        Poly3(dl, ImVec2(c.x - r * 0.45f, c.y + r * 0.05f), ImVec2(c.x - r * 0.1f, c.y + r * 0.4f), ImVec2(c.x + r * 0.5f, c.y - r * 0.35f), kInk, K(2.2f));
    } else if (level == 1) {
        ImVec2 t[3] = { ImVec2(c.x, c.y - r), ImVec2(c.x + r * 1.05f, c.y + r * 0.85f), ImVec2(c.x - r * 1.05f, c.y + r * 0.85f) };
        dl->AddPolyline(t, 3, kWarn, ImDrawFlags_Closed, K(2.0f));
        dl->AddLine(ImVec2(c.x, c.y - r * 0.35f), ImVec2(c.x, c.y + r * 0.2f), kWarn, K(2.0f));
        dl->AddCircleFilled(ImVec2(c.x, c.y + r * 0.55f), K(1.1f), kWarn);
    } else {
        dl->AddCircle(c, r, kBad, 32, K(2.0f));
        dl->AddLine(ImVec2(c.x - r * 0.4f, c.y - r * 0.4f), ImVec2(c.x + r * 0.4f, c.y + r * 0.4f), kBad, K(2.0f));
        dl->AddLine(ImVec2(c.x + r * 0.4f, c.y - r * 0.4f), ImVec2(c.x - r * 0.4f, c.y + r * 0.4f), kBad, K(2.0f));
    }
}

bool Button(const char* id, float x, float y, float w, float h, const char* label, bool primary, bool enabled = true)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGui::SetCursorScreenPos(P(x, y));
    ImGui::PushID(id);
    bool clicked = ImGui::InvisibleButton("b", ImVec2(K(w), K(h)));
    bool hov = enabled && ImGui::IsItemHovered();
    bool down = enabled && ImGui::IsItemActive();
    ImGui::PopID();
    float dim = enabled ? 1.0f : 0.4f;
    ImVec2 a = P(x, y), b = P(x + w, y + h);
    const float round = (b.y - a.y) * 0.5f; // pills, like the panel's buttons
    if (primary && !enabled) { // not yet: a flat dark pill, no shadow
        dl->AddRectFilled(a, b, kTrack, round);
    } else if (primary) {
        // Pink pill with an ink edge on a periwinkle "sticker" shadow; it presses into the shadow.
        const float sink = K(down ? 2.0f : 0.0f);
        dl->AddRectFilled(ImVec2(a.x + K(3), a.y + K(3)), ImVec2(b.x + K(3), b.y + K(3)), C(143, 155, 255, dim), round);
        a.x += sink, a.y += sink, b.x += sink, b.y += sink;
        dl->AddRectFilled(a, b, hov ? C(255, 92, 148, dim) : C(255, 61, 127, dim), round);
        dl->AddRect(a, b, C(18, 6, 11, dim), round, 0, K(1.5f));
    } else {
        if (hov && enabled)
            dl->AddRectFilled(a, b, C(255, 255, 255, 0.07f), round);
        dl->AddRect(a, b, C(216, 219, 240, enabled ? 1.0f : 0.4f), round, 0, K(1.5f));
    }
    ImVec2 ts = TextSize(g_fonts.semibold, 14, label);
    dl->AddText(g_fonts.semibold, FS(14), ImVec2((a.x + b.x - ts.x) * 0.5f, (a.y + b.y - ts.y) * 0.5f),
        primary ? (enabled ? kInk : kMuted) : C(246, 243, 255, enabled ? 1.0f : 0.4f), label);
    return clicked && enabled;
}

bool Toggle(const char* id, float x, float y, bool on, bool locked)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGui::SetCursorScreenPos(P(x, y));
    ImGui::PushID(id);
    bool clicked = ImGui::InvisibleButton("t", P(44, 44));
    ImGui::PopID();
    float a = locked ? 0.55f : 1.0f;
    ImVec2 t0 = P(x, y + 11), t1 = P(x + 44, y + 33);
    if (on && locked) { // on and can't be turned off ("Required"): a quiet outline, knob at the on side
        dl->AddRect(t0, t1, C(166, 230, 0, 0.6f), K(11), 0, K(1.5f));
        dl->AddCircleFilled(P(x + 33, y + 22), K(7.5f), C(166, 230, 0, 0.6f));
    } else if (on) { // acid green on a pink sticker shadow, dark knob (the panel's switch)
        dl->AddRectFilled(ImVec2(t0.x + K(2.5f), t0.y + K(2.5f)), ImVec2(t1.x + K(2.5f), t1.y + K(2.5f)), kAccent, K(11));
        dl->AddRectFilled(t0, t1, kGood, K(11));
        dl->AddRect(t0, t1, kInk, K(11), 0, K(1.5f));
        dl->AddCircleFilled(P(x + 33, y + 22), K(7.5f), kInk);
    } else {
        dl->AddRectFilled(t0, t1, C(44, 39, 64, a), K(11));
        dl->AddRect(t0, t1, C(216, 219, 240, 0.35f * a), K(11), 0, K(1.2f));
        dl->AddCircleFilled(P(x + 11, y + 22), K(7.5f), C(216, 219, 240, a));
    }
    return clicked && !locked;
}

void Progress(float x, float y, float w, float frac)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(P(x, y), P(x + w, y + 8), kTrack, K(4));
    float fw = w * std::clamp(frac, 0.0f, 1.0f);
    if (fw > 1) // pink while it runs, acid green once it is full
        dl->AddRectFilled(P(x, y), P(x + fw, y + 8), frac >= 0.999f ? kGood : kAccent, K(4));
}

std::string Clip(ImFont* f, float size, const std::string& s, float maxW)
{
    if (TextSize(f, size, s.c_str()).x <= K(maxW))
        return s;
    std::string t = s;
    while (t.size() > 8 && TextSize(f, size, ("..." + t).c_str()).x > K(maxW))
        t.erase(0, 1);
    return "..." + t;
}

// ---- screens

float kSide = 230, kLeft = 266, kContentW = 678;

void DrawBackground()
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(0, 0), P(kWidth, kHeight), C(12, 10, 18)); // the panel's flat #0c0a12
}

void DrawSidebar(bool uninstall)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(0, 0), P(kSide, kHeight), C(9, 8, 14));
    dl->AddLine(P(kSide, 0), P(kSide, kHeight), C(255, 255, 255, 0.07f));
    // Logo tile, on a periwinkle sticker shadow
    dl->AddRectFilled(P(23, 25), P(61, 63), kAccent2, K(8));
    if (g_logo) {
        dl->AddImageRounded(g_logo, P(20, 22), P(58, 60), ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, K(7));
    } else {
        GradientRect(P(20, 22), P(58, 60), K(7), C(34, 42, 64), C(14, 18, 32), false);
        FringeText(g_fonts.semibold, 22, 34, 24, "f");
    }
    dl->AddRect(P(20, 22), P(58, 60), C(255, 255, 255, 0.12f), K(7));
    FringeText(g_fonts.semibold, 16, 68, 22, "FragmentsVR", 0.55f);
    Text(g_fonts.regular, 11, 68, 42, kMuted, "Setup");

    Text(g_fonts.regular, 11, 22, 92, kMuted, uninstall ? "UNINSTALL" : "STEPS");
    if (!uninstall) {
        const char* names[4] = { "Your PC", "Install", "Your Quest", "Done" };
        for (int i = 0; i < 4; ++i) {
            float y = 114 + i * 50;
            bool active = g.step == i, done = g.step > i;
            if (active) { // the current step is a pink pill on a periwinkle shadow, like the panel's open tab
                dl->AddRectFilled(P(17, y + 5), P(kSide - 13, y + 47), kAccent2, K(21));
                dl->AddRectFilled(P(14, y + 2), P(kSide - 16, y + 44), kAccent, K(21));
                dl->AddRect(P(14, y + 2), P(kSide - 16, y + 44), kInk, K(21), 0, K(1.5f));
            }
            ImVec2 c = P(40, y + 23);
            if (done) {
                dl->AddCircleFilled(c, K(11), kGood, 32);
                Poly3(dl, ImVec2(c.x - K(5), c.y + K(0.5f)), ImVec2(c.x - K(1.5f), c.y + K(4)), ImVec2(c.x + K(5), c.y - K(3.5f)), kInk, K(2.2f));
            } else if (active) {
                dl->AddCircleFilled(c, K(11), kInk, 32);
                char n[2] = { (char)('1' + i), 0 };
                TextCenterAt(g_fonts.semibold, 12, 40, y + 23, kAccent, n);
            } else {
                dl->AddCircle(c, K(11), C(216, 219, 240, 0.35f), 32, K(1.5f));
                char n[2] = { (char)('1' + i), 0 };
                TextCenterAt(g_fonts.regular, 12, 40, y + 23, kMuted, n);
            }
            Text(active ? g_fonts.semibold : g_fonts.regular, 14, 62, y + 13, active ? kInk : (done ? kText : kMuted), names[i]);
        }
    }
    Text(g_fonts.regular, 11, 22, kHeight - 30, C(125, 134, 154), (std::string("v") + kVersion).c_str());
    if (g.dryRun)
        Text(g_fonts.regular, 11, 22, kHeight - 54, kWarn, "Practice run: nothing is installed", kSide - 30);
}

void Header(const char* title, const char* subtitle)
{
    FringeText(g_fonts.bold, 30, kLeft, 28, title);
    Text(g_fonts.regular, 14, kLeft, 74, kBody, subtitle);
}

void DrawChecks()
{
    float y0 = 112, rowH = 50;
    Card(kLeft, y0, kContentW, rowH * (float)g.checks.size());
    for (size_t i = 0; i < g.checks.size(); ++i) {
        float y = y0 + rowH * (float)i;
        if (i)
            Separator(kLeft + 18, kLeft + kContentW - 18, y);
        const Check& c = g.checks[i];
        if (g.scanning) {
            TextMid(g_fonts.regular, 14, kLeft + 52, y + 25, kMuted, "Checking...");
            continue;
        }
        Icon(kLeft + 28, y + 25, c.level);
        TextMid(g_fonts.semibold, 14, kLeft + 52, y + 25, kText, c.name.c_str());
        TextRightMid(g_fonts.regular, 13, kLeft + kContentW - 18, y + 25, kMuted, c.val.c_str());
    }
    if (Button("rescan", kLeft, y0 + rowH * (float)g.checks.size() + 16, 130, 40, g.scanning ? "Checking..." : "Check again", false, !g.scanning)) {
        g.scanning = true;
        g.scanStart = ImGui::GetTime();
    }
}

void DrawInstallStep(HWND hwnd)
{
    Phase files = g.files;
    if (files == Phase::Running || files == Phase::Ok) {
        Card(kLeft, 112, kContentW, 84);
        Text(g_fonts.semibold, 14, kLeft + 18, 130, kText, files == Phase::Ok ? "Installed" : "Installing FragmentsVR...");
        char pct[16];
        snprintf(pct, sizeof pct, "%d%%", (int)(g.filesPct * 100));
        TextRight(g_fonts.regular, 13, kLeft + kContentW - 18, 131, kMuted, pct);
        Progress(kLeft + 18, 164, kContentW - 36, g.filesPct);
        std::lock_guard lock(g.mutex);
        if (!g.audioResult.empty())
            Text(g_fonts.regular, 13, kLeft + 4, 210, g.audioResult.rfind("Added", 0) == 0 ? kMuted : kWarn, g.audioResult.c_str(), kContentW - 8);
        return;
    }
    bool hasPayload = g.payload.valid();
    char sub[96];
    snprintf(sub, sizeof sub, "Required. About %d MB.", (int)((g.payload.driverBytes + 512 * 1024) / (1024 * 1024)));
    Card(kLeft, 112, kContentW, 186);
    TwoLine(kLeft + 18, 143, "SteamVR driver and settings panel", hasPayload ? sub : "Required.");
    Toggle("t0", kLeft + kContentW - 18 - 44, 121, true, true);
    Separator(kLeft + 18, kLeft + kContentW - 18, 174);
    TwoLine(kLeft + 18, 205, "Quest app", "Required. Installed on your headset in the next step.");
    Toggle("t1", kLeft + kContentW - 18 - 44, 183, true, true);
    Separator(kLeft + 18, kLeft + kContentW - 18, 236);
    char lab[128];
    snprintf(lab, sizeof lab, "Optional. Try the voice changer on the desktop, with any mic. In the Start menu. About %d MB.",
        std::max(1, (int)((g.payload.voiceLabBytes + 512 * 1024) / (1024 * 1024))));
    TwoLine(kLeft + 18, 267, "Voice Lab", lab);
    if (Toggle("t2", kLeft + kContentW - 18 - 44, 245, g.voiceLab, false))
        g.voiceLab = !g.voiceLab;

    Card(kLeft, 310, kContentW, 70);
    TwoLine(kLeft + 18, 345, "Install folder", Clip(g_fonts.regular, 12, Narrow(g.dir.wstring()), kContentW - 170).c_str());
    if (Button("folder", kLeft + kContentW - 18 - 96, 326, 96, 38, "Change", false)) {
        fs::path p;
        if (PickFolder(hwnd, &p)) {
            g.dir = p;
            RunChecks();
        }
    }
    Text(g_fonts.regular, 12, kLeft + 4, 394, kMuted, "Add-ons for games and apps are in the panel's Add-ons page after install.");
    if (files == Phase::Failed) {
        std::lock_guard lock(g.mutex);
        Text(g_fonts.regular, 13, kLeft + 4, 422, kWarn, g.filesError.c_str(), kContentW - 8);
    }
}

void DrawQuestStep()
{
    Quest& q = g.quest;
    std::vector<Quest::Device> devs;
    int unauth, offline;
    std::string message, installedOn;
    bool scanned;
    {
        std::lock_guard lock(q.mutex);
        devs = q.devices;
        unauth = q.unauthorized;
        offline = q.offline;
        message = q.message;
        installedOn = q.installedOn;
        scanned = q.scanned;
    }
    Phase inst = q.install;
    Card(kLeft, 112, kContentW, 140);
    int level;
    bool hint = false; // nothing found yet: say plainly that the headset itself has to approve this PC
    std::string title, sub;
    if (inst == Phase::Ok) {
        level = 0;
        title = "Installed on " + installedOn;
        sub = "You will open it from the headset's Library. The last page shows how.";
    } else if (!devs.empty()) {
        level = 0;
        title = (devs.size() == 1 ? devs[0].name : devs[0].name + " and " + std::to_string(devs.size() - 1) + " more") + " found";
        sub = "Keep the headset on and awake. If it asks about USB debugging, choose Allow.";
    } else if (q.scanning && ImGui::GetTime() - q.scanBegan > 3.0 && !scanned) {
        // adb starts a small server the first time; Windows asks (admin permission) whether adb.exe may use the network.
        level = 1;
        int dots = (int)(ImGui::GetTime() * 2.0) % 4;
        title = std::string("Waiting for Windows to allow adb.exe") + std::string(dots, '.');
        sub = "If a Windows Security window asks about adb.exe, choose Allow access (it can be behind this window).";
    } else if (unauth > 0) {
        level = 1;
        int dots = (int)(ImGui::GetTime() * 2.0) % 4;
        title = std::string("Waiting for you to approve it in the headset") + std::string(dots, '.');
        sub = "Choose Allow on the \"Allow USB debugging?\" prompt. It is for adb, our install tool.";
    } else if (offline > 0) {
        level = 1;
        title = "Headset found, but it is asleep";
        sub = "Put it on and wake it up. The prompt to approve this PC appears once it is awake.";
    } else {
        level = 1;
        title = scanned ? "No Quest found yet" : "Looking for your Quest...";
        sub = "Plug it in with a USB cable. If Windows asks about adb.exe, choose Allow access.";
        hint = true;
    }
    Icon(kLeft + 28, 112 + 32, level);
    TwoLine(kLeft + 52, 112 + 33, title.c_str(), sub.c_str());
    Separator(kLeft + 18, kLeft + kContentW - 18, 112 + 66);
    const char* label = inst == Phase::Running ? "Installing FragmentsVR.apk" : (inst == Phase::Ok ? "FragmentsVR.apk installed" : "Ready to install FragmentsVR.apk");
    Text(g_fonts.semibold, 14, kLeft + 18, 112 + 82, kText, label);
    if (inst != Phase::Idle) {
        char pct[16];
        snprintf(pct, sizeof pct, "%d%%", (int)(q.pct * 100));
        TextRight(g_fonts.regular, 13, kLeft + kContentW - 18, 112 + 83, kMuted, pct);
    }
    Progress(kLeft + 18, 112 + 112, kContentW - 36, inst == Phase::Idle ? 0.0f : q.pct.load());
    if (inst == Phase::Failed)
        Text(g_fonts.regular, 13, kLeft + 4, 266, kWarn, message.c_str(), kContentW - 8);

    float y = inst == Phase::Failed ? 304.0f : 270.0f;
    if (!g.helpOpen) { // (the open help steps need the room)
        // The install grants the app's permissions (adb install -g, QuestInstall): say so.
        const char* note = "FragmentsVR also gets microphone access (and eye and face tracking on Quest Pro), so it opens "
                           "without asking. You can turn these off in the headset's settings.";
        Text(g_fonts.regular, 13, kLeft + 4, y, kMuted, note, kContentW - 8);
        y += TextSize(g_fonts.regular, 13, note, kContentW - 8).y / g_k + 14;
    }
    if (hint && inst != Phase::Failed) {
        Text(g_fonts.semibold, 14, kLeft + 4, y, kWarn,
             "Put the headset on and choose Allow on the \"Allow USB debugging?\" prompt.", kContentW - 8);
        if (!g.helpOpen)
            Text(g_fonts.regular, 13, kLeft + 4, y + 20, kBody,
                 "It only appears while the headset is awake and the cable is plugged in.", kContentW - 8);
        y += g.helpOpen ? 26 : 44;
    }
    Text(g_fonts.regular, 13, kLeft + 4, y, kBody, "Headset not showing up?");
    {
        // A small outlined pill with a chevron that opens the steps right here: an in-window
        // control, not something that looks like a web link.
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const char* label = g.helpOpen ? "Hide the steps" : "How to turn on developer mode";
        const float tw = TextSize(g_fonts.semibold, 13, "Headset not showing up?").x / g_k;
        const ImVec2 ls = TextSize(g_fonts.semibold, 13, label);
        const float bx = kLeft + 4 + tw + 12, by = y - 6, bw = ls.x / g_k + 44, bh = 28;
        ImGui::SetCursorScreenPos(P(bx, by));
        if (ImGui::InvisibleButton("help", ImVec2(K(bw), K(bh))))
            g.helpOpen = !g.helpOpen;
        const bool hov = ImGui::IsItemHovered();
        const ImVec2 a = P(bx, by), b = P(bx + bw, by + bh);
        dl->AddRectFilled(a, b, hov ? C(143, 155, 255, 0.22f) : C(143, 155, 255, 0.1f), K(bh * 0.5f));
        dl->AddRect(a, b, kAccent2, K(bh * 0.5f), 0, K(1.5f));
        dl->AddText(g_fonts.semibold, FS(13), ImVec2(a.x + K(14), (a.y + b.y - ls.y) * 0.5f), C(246, 243, 255), label);
        const float cx = bx + bw - 17, cy = by + bh * 0.5f, s = 4; // chevron: down to open, up to close
        const float d = g.helpOpen ? -1.0f : 1.0f;
        dl->AddLine(P(cx - s, cy - d * s * 0.5f), P(cx, cy + d * s * 0.5f), C(246, 243, 255), K(1.6f));
        dl->AddLine(P(cx, cy + d * s * 0.5f), P(cx + s, cy - d * s * 0.5f), C(246, 243, 255), K(1.6f));
    }
    if (g.helpOpen) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        static const char* steps[] = {
            "1. Install the Meta Horizon app on your phone and sign in with the same Meta account as the headset.",
            "2. Pair the headset (skip this if it already says Connected): tap Menu, then Devices, then Pair new headset, and pick your model. The app asks for a 5-digit pairing code.",
            "3. No code on the headset? Put it on, open Settings, then About: the pairing code is listed there.",
            "4. Tap your headset in the Devices list and wait until it says Connected.",
            "5. Developer mode needs a free Meta developer account. On your phone or PC, go to developer.oculus.com/manage, create an organization (any name works, it is only a label for you), agree to the developer terms, and verify your account if it asks.",
            "6. In the Horizon app tap your headset, Headset settings, Developer mode, and turn it on (restart if asked).",
            "7. Plug the headset into this PC with a USB cable, put it on and keep it awake (not in standby), then choose Allow on the USB debugging prompt and tick \"Always allow from this computer\".",
        };
        const float wrap = kContentW - 36, gap = 5;
        float total = 0;
        for (const char* line : steps)
            total += TextSize(g_fonts.regular, 13, line, wrap).y / g_k + gap;
        float boxTop = y + 34, boxH = total + 22 - gap;
        dl->AddRectFilled(P(kLeft, boxTop), P(kLeft + kContentW, boxTop + boxH), kTile, K(16));
        dl->AddRectFilled(P(kLeft, boxTop + 14), P(kLeft + 3, boxTop + boxH - 14), kAccent2, K(2)); // a periwinkle edge: help, not a problem
        float ty = boxTop + 12;
        for (const char* line : steps) {
            Text(g_fonts.regular, 13, kLeft + 18, ty, C(196, 203, 220), line, wrap);
            ty += TextSize(g_fonts.regular, 13, line, wrap).y / g_k + gap;
        }
    }
}

void DrawDoneStep()
{
    Card(kLeft, 112, kContentW, 64);
    TwoLine(kLeft + 18, 144, "Start SteamVR now", "Opens SteamVR so the new driver loads.");
    if (Toggle("steam", kLeft + kContentW - 18 - 44, 122, g.startSteam, false))
        g.startSteam = !g.startSteam;
}

void DrawAllSet(bool uninstall, bool questInstalled)
{
    float cx = kLeft + kContentW * 0.5f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // The icon, title and text are one block, centered in the space above the buttons.
    const bool steps4 = !uninstall && questInstalled;
    const float blockBottom = 96 + 20 + (steps4 ? 3 * 26 : 0); // below the icon's centre
    const float cy = (kHeight - 40) * 0.5f - (blockBottom - 46) * 0.5f;
    ImVec2 c = P(cx, cy);
    // A big acid-green badge on a pink sticker shadow, ink check.
    dl->AddCircleFilled(ImVec2(c.x + K(4), c.y + K(4)), K(36), kAccent, 48);
    dl->AddCircleFilled(c, K(36), kGood, 48);
    dl->AddCircle(c, K(36), kInk, 48, K(2));
    Poly3(dl, ImVec2(c.x - K(14), c.y + K(1)), ImVec2(c.x - K(4), c.y + K(11)), ImVec2(c.x + K(15), c.y - K(10)), kInk, K(4.5f));
    TextCenter(g_fonts.semibold, 22, cx, cy + 60, kText, uninstall ? "FragmentsVR was removed" : "All set");
    if (steps4) {
        const char* steps[] = { "1. Make sure SteamVR is running on this PC.", "2. In the headset, open your Library.",
            "3. Tap the filter at the top right (it says Applications) and choose Unknown Sources.", "4. Open FragmentsVR." };
        for (int i = 0; i < 4; ++i)
            TextCenter(g_fonts.regular, 14, cx, cy + 96 + i * 26, kBody, steps[i]);
        return;
    }
    const char* sub = uninstall ? ((g.removeSettings || g.removeAddons) ? "Everything you chose was cleaned up." : "Your settings and add-ons in Documents were kept.")
                                : "Run this installer again whenever you want to put the Quest app on a headset.";
    ImVec2 ss = TextSize(g_fonts.regular, 14, sub, 420);
    ImGui::GetWindowDrawList()->AddText(g_fonts.regular, FS(14), ImVec2(K(cx) - ss.x * 0.5f, K(cy + 96)), kBody, sub, nullptr, K(420));
}

struct Nav
{
    bool back = false, next = false, skip = false;
};

Nav DrawWizard(HWND hwnd, bool* quit)
{
    Nav nav;
    DrawBackground();
    if (g.uninstallMode && g.dryRun)
        Text(g_fonts.regular, 11, kLeft, kHeight - 30, kWarn, "Practice run: nothing is removed");
    if (!g.uninstallMode)
        DrawSidebar(false); // the uninstaller is just its one page, no steps
    const float by = kHeight - 22 - 40;
    float right = kLeft + kContentW;
    if (g.uninstallMode) {
        Phase files = g.files;
        if (files == Phase::Ok) {
            DrawAllSet(true, false);
            if (Button("close", right - 110, by, 110, 40, "Close", true))
                *quit = true;
            return nav;
        }
        if (files == Phase::Idle && !g.shotMode && g.confirmed) {
            g.files = Phase::Running;
            g.filesPct = 0.05f;
            std::thread(Uninstall).detach();
            files = Phase::Running;
        }
        if (files == Phase::Idle) {
            Header("Remove FragmentsVR", "This takes the driver out of SteamVR and deletes the program files.");
            Card(kLeft, 112, kContentW, 124);
            TwoLine(kLeft + 18, 143, "Also remove my settings", "Streaming settings and the watch position. A reinstall starts fresh.");
            if (Toggle("rs", kLeft + kContentW - 18 - 44, 121, g.removeSettings, false))
                g.removeSettings = !g.removeSettings;
            Separator(kLeft + 18, kLeft + kContentW - 18, 174);
            TwoLine(kLeft + 18, 205, "Also remove my add-ons", "Everything in Documents\\FragmentsVR: add-ons (yours too), Voice Lab's voices and recordings.");
            if (Toggle("ra", kLeft + kContentW - 18 - 44, 183, g.removeAddons, false))
                g.removeAddons = !g.removeAddons;
            Text(g_fonts.regular, 12, kLeft + 4, 252, kMuted, ("Install folder: " + Clip(g_fonts.regular, 12, Narrow(g.dir.wstring()), kContentW - 120)).c_str());
            if (Button("cancel", right - 110 - 120 - 10, by, 120, 40, "Cancel", false))
                *quit = true;
            if (Button("remove", right - 110, by, 110, 40, "Remove", true))
                g.confirmed = true;
            return nav;
        }
        Header("Removing FragmentsVR", "Taking the driver out of SteamVR and deleting the program files.");
        Card(kLeft, 112, kContentW, 84);
        Text(g_fonts.semibold, 14, kLeft + 18, 130, kText, files == Phase::Failed ? "Could not finish" : "Removing...");
        char pct[16];
        snprintf(pct, sizeof pct, "%d%%", (int)(g.filesPct * 100));
        TextRight(g_fonts.regular, 13, kLeft + kContentW - 18, 131, kMuted, pct);
        Progress(kLeft + 18, 164, kContentW - 36, g.filesPct);
        if (!g.removeSettings && !g.removeAddons)
            Text(g_fonts.regular, 12, kLeft + 4, 212, kMuted, "Your settings and the add-ons in Documents stay where they are.");
        if (files == Phase::Failed) {
            {
                std::lock_guard lock(g.mutex);
                Text(g_fonts.regular, 13, kLeft + 4, 240, kWarn, g.filesError.c_str(), kContentW - 8);
            }
            if (Button("close", right - 110, by, 110, 40, "Close", false))
                *quit = true;
            if (Button("retry", right - 110 - 110 - 10, by, 110, 40, "Try again", true)) {
                g.files = Phase::Running;
                g.filesPct = 0.05f;
                std::thread(Uninstall).detach();
            }
        }
        return nav;
    }

    static const char* titles[4][2] = {
        { "Your PC", "We checked everything FragmentsVR needs." },
        { "Install", "Pick what to install. You can change this later in the panel." },
        { "Your Quest", "Plug it in with a USB cable and put the headset on." },
        { "Done", "FragmentsVR is installed." },
    };
    if (g.questOnly)
        Header("Your Quest", "Plug it in with a USB cable and put the headset on. This puts the newest FragmentsVR app on it.");
    else if (g.step < 4)
        Header(titles[g.step][0], titles[g.step][1]);

    bool questDone = g.quest.install == Phase::Ok;
    switch (g.step) {
    case 0:
        DrawChecks();
        if (Button("next0", right - 110, by, 110, 40, "Next", true, g.canContinue && !g.scanning))
            nav.next = true;
        break;
    case 1: {
        DrawInstallStep(hwnd);
        bool busy = g.files == Phase::Running;
        if (!busy && Button("back1", right - 110 - 100 - 10, by, 100, 40, "Back", false))
            nav.back = true;
        if (Button("install", right - 110, by, 110, 40, busy ? "Installing..." : "Install", true, !busy && g.files != Phase::Ok))
            nav.next = true;
        break;
    }
    case 2: {
        DrawQuestStep();
        Phase qi = g.quest.install;
        bool found;
        {
            std::lock_guard lock(g.quest.mutex);
            found = !g.quest.devices.empty();
        }
        if (qi == Phase::Running) {
            Button("qbusy", right - 150, by, 150, 40, "Installing...", true, false);
        } else if (qi == Phase::Ok) {
            if (Button("qnext", right - 110, by, 110, 40, g.questOnly ? "Close" : "Next", true)) {
                if (g.questOnly)
                    *quit = true;
                else
                    nav.next = true;
            }
        } else if (found) {
            if (Button("qinstall", right - 170, by, 170, 40, "Install on Quest", true)) {
                g.quest.install = Phase::Running;
                g.quest.pct = 0.1f;
                std::thread(QuestInstall).detach();
            }
            if (Button("qskip", right - 170 - 90 - 10, by, 90, 40, g.questOnly ? "Cancel" : "Skip", false)) {
                if (g.questOnly)
                    *quit = true;
                else
                    nav.skip = true;
            }
        } else {
            if (Button("qskip2", right - 110, by, 110, 40, g.questOnly ? "Cancel" : "Skip", true)) {
                if (g.questOnly)
                    *quit = true;
                else
                    nav.skip = true;
            }
        }
        break;
    }
    case 3:
        DrawDoneStep();
        if (Button("finish", right - 110, by, 110, 40, "Finish", true))
            nav.next = true;
        break;
    default:
        DrawAllSet(false, questDone);
        if (Button("close2", right - 110, by, 110, 40, "Close", true))
            *quit = true;
        break;
    }
    return nav;
}

// ---------------------------------------------------------------- D3D / window

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp))
        return true;
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    if (msg == WM_NCHITTEST && !g.shotMode) {
        // No system title bar: the sidebar and the strip along the top drag the window,
        // except where our own minimize / close buttons are.
        POINT pt{ (short)LOWORD(lp), (short)HIWORD(lp) };
        ScreenToClient(hwnd, &pt);
        float x = pt.x / g_k, y = pt.y / g_k;
        bool onButtons = y < 32 && x > kWidth - 92;
        if (!onButtons && (x < kSide || y < 48))
            return HTCAPTION;
        return HTCLIENT;
    }
    if (msg == WM_NCCALCSIZE && wp)
        return 0; // the whole window is client area
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool SavePng(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* source, const fs::path& file)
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
    ComPtr<IWICImagingFactory> wic;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    if (wic && SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(file.c_str(), GENERIC_WRITE)) &&
        SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
        SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) && SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) &&
        SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(td.Width, td.Height))) {
        std::vector<uint8_t> bgra((size_t)td.Width * td.Height * 4);
        for (UINT y = 0; y < td.Height; ++y) {
            const uint8_t* src = (const uint8_t*)map.pData + (size_t)y * map.RowPitch;
            uint8_t* dst = bgra.data() + (size_t)y * td.Width * 4;
            for (UINT x = 0; x < td.Width; ++x) {
                dst[x * 4 + 0] = src[x * 4 + 2];
                dst[x * 4 + 1] = src[x * 4 + 1];
                dst[x * 4 + 2] = src[x * 4 + 0];
                dst[x * 4 + 3] = 255;
            }
        }
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
        frame->SetPixelFormat(&fmt);
        ok = SUCCEEDED(frame->WritePixels(td.Height, td.Width * 4, (UINT)bgra.size(), bgra.data())) && SUCCEEDED(frame->Commit()) &&
             SUCCEEDED(encoder->Commit());
    }
    context->Unmap(staging.Get(), 0);
    return ok;
}

// The logo, embedded as a PNG resource.
ImTextureID LoadLogo(ID3D11Device* device)
{
    HRSRC res = FindResourceW(nullptr, L"LOGO", RT_RCDATA);
    HGLOBAL mem = res ? LoadResource(nullptr, res) : nullptr;
    if (!mem)
        return 0;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) || FAILED(wic->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory((BYTE*)LockResource(mem), SizeofResource(nullptr, res))) ||
        FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder)) || FAILED(decoder->GetFrame(0, &frame)) ||
        FAILED(wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return 0;
    UINT w = 0, h = 0;
    conv->GetSize(&w, &h);
    std::vector<uint8_t> px((size_t)w * h * 4);
    if (FAILED(conv->CopyPixels(nullptr, w * 4, (UINT)px.size(), px.data())))
        return 0;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{ px.data(), w * 4, 0 };
    ComPtr<ID3D11Texture2D> tex;
    ID3D11ShaderResourceView* srv = nullptr; // lives as long as the program
    if (FAILED(device->CreateTexture2D(&td, &init, &tex)) || FAILED(device->CreateShaderResourceView(tex.Get(), nullptr, &srv)))
        return 0;
    return (ImTextureID)srv;
}

void LoadFonts()
{
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    const float size = 14.0f * g_k;
    g_fonts.regular = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", size);
    g_fonts.semibold = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\seguisb.ttf", size);
    g_fonts.bold = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeuib.ttf", size);
    if (!g_fonts.regular)
        g_fonts.regular = io.Fonts->AddFontDefault();
    if (!g_fonts.semibold)
        g_fonts.semibold = g_fonts.regular;
    if (!g_fonts.bold)
        g_fonts.bold = g_fonts.semibold;
}

// Minimize and close, drawn in the top-right corner in place of the system title bar.
void DrawWindowButtons(HWND hwnd, bool* quit)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (int i = 0; i < 2; ++i) {
        float x = kWidth - 92 + 46.0f * i;
        ImGui::SetCursorScreenPos(P(x, 0));
        ImGui::PushID(i);
        bool clicked = ImGui::InvisibleButton("wb", P(46, 32));
        bool hov = ImGui::IsItemHovered();
        ImGui::PopID();
        if (hov)
            dl->AddRectFilled(P(x, 0), P(x + 46, 32), i ? C(196, 43, 28, 0.9f) : C(255, 255, 255, 0.08f));
        ImU32 col = C(232, 235, 243, hov ? 1.0f : 0.7f);
        ImVec2 c = P(x + 23, 16);
        if (i == 0) {
            dl->AddLine(ImVec2(c.x - K(5), c.y), ImVec2(c.x + K(5), c.y), col, K(1.2f));
        } else {
            dl->AddLine(ImVec2(c.x - K(5), c.y - K(5)), ImVec2(c.x + K(5), c.y + K(5)), col, K(1.2f));
            dl->AddLine(ImVec2(c.x + K(5), c.y - K(5)), ImVec2(c.x - K(5), c.y + K(5)), col, K(1.2f));
        }
        if (clicked) {
            if (i == 0)
                ShowWindow(hwnd, SW_MINIMIZE);
            else
                *quit = true;
        }
    }
}

// One frame of the wizard. Returns the navigation the user asked for.
Nav Frame(HWND hwnd, bool* quit)
{
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::Begin("##setup", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                         ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollWithMouse);
    Nav nav = DrawWizard(hwnd, quit);
    if (!g.shotMode)
        DrawWindowButtons(hwnd, quit);
    ImGui::GetWindowDrawList()->AddRect(ImVec2(0, 0), ImGui::GetIO().DisplaySize, C(255, 255, 255, 0.10f), K(8));
    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::Render();
    return nav;
}

void Advance(const Nav& nav)
{
    if (nav.back && g.step > 0)
        --g.step;
    if (nav.skip)
        g.step = 3;
    if (!nav.next)
        return;
    if (g.step == 1) {
        // Next on the Install page starts the copy; the wizard moves on by itself when it is done.
        if (g.files != Phase::Running) {
            g.files = Phase::Running;
            g.filesPct = 0.0f;
            std::thread(InstallFiles).detach();
        }
        return;
    }
    if (g.step == 3) {
        if (g.startSteam && !g.dryRun)
            ShellExecuteW(nullptr, L"open", L"steam://run/250820", nullptr, nullptr, SW_SHOWNORMAL);
        g.step = 4;
        return;
    }
    ++g.step;
}

// Things that happen on their own while a page is showing.
void Tick()
{
    double now = ImGui::GetTime();
    if (g.scanning && now - g.scanStart > 0.7) {
        g.scanning = false;
        RunChecks();
    }
    if (g.step == 1 && g.files == Phase::Ok) {
        g.step = 2;
        g.quest.lastScan = -100;
    }
    if (g.step == 2 && g.quest.install != Phase::Running && g.quest.install != Phase::Ok && !g.quest.scanning && now - g.quest.lastScan > 2.5) {
        g.quest.lastScan = now;
        g.quest.scanning = true;
        g.quest.scanBegan = now;
        std::thread(QuestScan).detach();
    }
}

// Fills the state with example data so every screen can be drawn without installing anything.
void Demo(int variant)
{
    g.checks = { { "SteamVR", "Installed", 0 }, { "NVIDIA graphics card", "Video encoder (NVENC) found", 0 },
        { "Another FragmentsVR is registered", "It will be replaced", 1 }, { "PC network", "Wired: best for streaming", 0 } };
    g.scanning = false;
    g.canContinue = true;
    g.dir = L"C:\\Users\\you\\AppData\\Local\\FragmentsVR";
    g.payload.driverBytes = 24ull << 20;
    g.payload.voiceLabBytes = 1ull << 20;
    g.files = Phase::Idle;
    g.quest.devices.clear();
    g.quest.unauthorized = g.quest.offline = 0;
    g.quest.scanned = true;
    g.quest.install = Phase::Idle;
    g.quest.pct = 0;
    g.helpOpen = false;
    g.step = 0;
    switch (variant) {
    case 1: g.step = 1; break;
    case 2: g.step = 1; g.files = Phase::Running; g.filesPct = 0.6f; break;
    case 3: g.step = 2; break;
    case 4: g.step = 2; g.quest.devices = { { "x", "Quest Pro" } }; break;
    case 5: g.step = 2; g.quest.devices = { { "x", "Quest Pro" } }; g.quest.install = Phase::Running; g.quest.pct = 0.55f; break;
    case 6: g.step = 2; g.quest.install = Phase::Ok; g.quest.pct = 1; g.quest.installedOn = "Quest Pro"; break;
    case 7: g.step = 2; g.helpOpen = true; break;
    case 8: g.step = 3; break;
    case 9: g.step = 4; g.quest.install = Phase::Ok; g.quest.installedOn = "Quest Pro"; break;
    case 10: g.step = 0; g.checks[0] = { "SteamVR not found", "Install it from Steam (it is free)", 2 }; g.canContinue = false; break;
    case 11: g.removeSettings = true; break;
    case 12: g.files = Phase::Ok; break;
    case 14: g.step = 2; g.quest.unauthorized = 1; break;
    case 15: g.step = 2; g.quest.offline = 1; break;
    case 16: g.step = 2; g.quest.scanned = false; g.quest.scanning = true; g.quest.scanBegan = -100; break;
    case 13: g.files = Phase::Running; g.filesPct = 0.6f; g.confirmed = true; break;
    case 17: g.step = 2; g.questOnly = true; g.quest.devices = { { "x", "Quest 2" } }; break; // /quest (stays set: last)
    default: break;
    }
}

// ---------------------------------------------------------------- one-click update (/update)

std::vector<DWORD> FindPids(const wchar_t* exe)
{
    std::vector<DWORD> pids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return pids;
    PROCESSENTRY32W e{ sizeof e };
    for (BOOL more = Process32FirstW(snap, &e); more; more = Process32NextW(snap, &e))
        if (_wcsicmp(e.szExeFile, exe) == 0)
            pids.push_back(e.th32ProcessID);
    CloseHandle(snap);
    return pids;
}

// Like clicking the X on every visible window of these processes (a normal close: they save first).
void CloseWindowsOf(const std::vector<DWORD>& pids)
{
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            const auto* list = reinterpret_cast<const std::vector<DWORD>*>(lp);
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (IsWindowVisible(hwnd) && std::find(list->begin(), list->end(), pid) != list->end())
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&pids));
}

void WriteUpdateResult(bool ok, const std::string& text) // ("ok live": only the panel restarted)
{
    wchar_t* local = nullptr;
    SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local);
    const fs::path dir = fs::path(local ? local : L".") / L"FragmentsVR";
    CoTaskMemFree(local);
    std::error_code ec;
    fs::create_directories(dir, ec);
    std::ofstream f(dir / L"update_result.txt", std::ios::trunc);
    f << (ok ? "ok" : "fail") << (g.live ? " live" : "") << "\n" << text << "\n";
}

// Only the panel changes: SteamVR and the game aren't touched. The panel that started us is quitting by itself.
int RunLiveUpdate(DWORD panelPid)
{
    if (HANDLE h = panelPid ? OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, panelPid) : nullptr) {
        wchar_t image[MAX_PATH * 2]{};
        DWORD len = (DWORD)std::size(image);
        const bool ours = QueryFullProcessImageNameW(h, 0, image, &len) && _wcsicmp(fs::path(image).filename().c_str(), L"fvr_settings.exe") == 0;
        // Stuck while quitting: end it, as the driver does when SteamVR closes. Its settings are saved as they change.
        if (ours && WaitForSingleObject(h, 15000) == WAIT_TIMEOUT) {
            TerminateProcess(h, 0);
            WaitForSingleObject(h, 5000);
        }
        CloseHandle(h);
    }
    if (!g.payload.valid())
        FailFiles("The downloaded installer is damaged. Check for updates again.");
    else
        InstallFiles();
    const bool ok = g.files == Phase::Ok;
    WriteUpdateResult(ok, ok ? std::string(kVersion) : g.filesError);
    // The panel again, new or (nothing changed) the old one, the way the driver starts it. SteamVR closed meanwhile:
    // its next start brings the panel.
    if (!FindPids(L"vrserver.exe").empty()) {
        const fs::path exe = g.dir / L"fragments" / L"bin" / L"win64" / L"fvr_settings.exe";
        std::wstring cmd = L"\"" + exe.wstring() + L"\"";
        STARTUPINFOW si{ sizeof si };
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, nullptr,
                exe.parent_path().c_str(), &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }
    RemoveLeftovers();
    return ok ? 0 : 1;
}

// Never force-closes anything: if SteamVR won't close, the update stops and says so.
int RunUpdate(DWORD gamePid)
{
    if (!g.payload.valid()) {
        WriteUpdateResult(false, "The downloaded installer is damaged. Check for updates again.");
        return 1;
    }
    // A running game makes SteamVR ask on the desktop before quitting; the user already
    // agreed in the panel, so close the game first, normally.
    if (gamePid) {
        if (HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, gamePid)) {
            CloseWindowsOf({ gamePid });
            WaitForSingleObject(h, 15000);
            CloseHandle(h);
        }
    }
    const bool steamVrWasRunning = !FindPids(L"vrserver.exe").empty() || !FindPids(L"vrmonitor.exe").empty();
    CloseWindowsOf(FindPids(L"vrmonitor.exe"));
    for (int i = 0; i < 400 && SteamVrRunning(); ++i) // 40 s: SteamVR, then the panel (which quits with it)
        Sleep(100);
    if (SteamVrRunning()) {
        WriteUpdateResult(false, "SteamVR didn't close, so nothing was changed. Close SteamVR and try again.");
        return 1;
    }
    Sleep(1500); // SteamVR's helpers let go of their files
    InstallFiles();
    StopAdb();
    const bool ok = g.files == Phase::Ok;
    WriteUpdateResult(ok, ok ? std::string(kVersion) : g.filesError);
    if (steamVrWasRunning) {
        const fs::path start = g.runtime / L"bin" / L"win64" / L"vrstartup.exe";
        std::error_code ec;
        if (!g.runtime.empty() && fs::exists(start, ec)) {
            std::wstring cmd = L"\"" + start.wstring() + L"\"";
            STARTUPINFOW si{ sizeof si };
            PROCESS_INFORMATION pi{};
            if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
            }
        } else {
            ShellExecuteW(nullptr, L"open", L"steam://rungameid/250820", nullptr, nullptr, SW_SHOWNORMAL);
        }
    }
    return ok ? 0 : 1;
}

} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    fs::path shotDir;
    bool silent = false, update = false;
    DWORD closePid = 0, panelPid = 0;
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    wchar_t* local = nullptr;
    SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local);
    std::wstring previous = RegGet(kAppKey, L"InstallDir");
    g.voiceLab = RegGet(kAppKey, L"VoiceLab") != L"0"; // an update keeps the earlier choice
    g.dir = previous.empty() ? fs::path(local) / L"FragmentsVR" : fs::path(previous);
    CoTaskMemFree(local);
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (_wcsicmp(a.c_str(), L"/uninstall") == 0) {
            g.uninstallMode = true;
        } else if (_wcsicmp(a.c_str(), L"/skipreg") == 0) {
            g.skipReg = true;
        } else if (_wcsnicmp(a.c_str(), L"/dir=", 5) == 0) {
            g.dir = a.substr(5);
        } else if (a == L"--strip-settings" && i + 1 < argc) {
            return StripDriverSettings(argv[++i]) ? 0 : 1; // test helper
        } else if (_wcsicmp(a.c_str(), L"/dryrun") == 0) {
            g.dryRun = true;
        } else if (_wcsicmp(a.c_str(), L"/silent") == 0) {
            silent = true;
        } else if (_wcsicmp(a.c_str(), L"/quest") == 0) {
            g.questOnly = true;
        } else if (_wcsicmp(a.c_str(), L"/update") == 0) {
            update = true;
            g.updateMode = true;
        } else if (_wcsicmp(a.c_str(), L"/steam-audio") == 0 || _wcsicmp(a.c_str(), L"/steam-audio-check") == 0) {
            // Add Steam's virtual audio devices (as administrator), or only report what it would do.
            const bool check = _wcsicmp(a.c_str(), L"/steam-audio-check") == 0;
            const std::string r = check ? CheckSteamAudio() : InstallSteamAudioElevated();
            std::ofstream(SteamAudioResultFile(), std::ios::trunc) << r;
            LocalFree(argv);
            return check || SteamAudioPresent() ? 0 : 1;
        } else if (a == L"--test-steam-audio-dupes") {
            std::ofstream(SteamAudioResultFile(), std::ios::trunc) << TestSteamAudioDuplicates(); // test helper, as administrator
            LocalFree(argv);
            return 0;
        } else if (_wcsnicmp(a.c_str(), L"/closepid=", 10) == 0) {
            closePid = static_cast<DWORD>(_wtoi(a.c_str() + 10));
        } else if (_wcsicmp(a.c_str(), L"/live") == 0) {
            g.live = true;
        } else if (_wcsnicmp(a.c_str(), L"/panelpid=", 10) == 0) {
            panelPid = static_cast<DWORD>(_wtoi(a.c_str() + 10));
        } else if (a == L"--shot" && i + 1 < argc) {
            g.shotMode = true;
            shotDir = argv[++i];
        }
    }
    LocalFree(argv);
    if (g.uninstallMode && !g.shotMode) {
        // Run from the installed copy: the folder to remove is where this exe lives.
        g.dir = g.dryRun ? g.dir : SelfPath().parent_path();
    }
    if (g.uninstallMode) { // a small plain window: one page, no sidebar
        kWidth = 640;
        kHeight = 440;
        kSide = 0;
        kLeft = 40;
        kContentW = 560;
    }
    g.live = g.live && update && !g.uninstallMode; // (only the panel asks for it)
    g.payload = LoadPayload();
    if (!g.uninstallMode && !g.live)
        RunChecks();
    if (update && !g.uninstallMode && !g.shotMode) {
        const int r = g.dryRun ? (WriteUpdateResult(true, kVersion), 0) : g.live ? RunLiveUpdate(panelPid) : RunUpdate(closePid);
        return r;
    }
    if (silent) { // no window: do it and report through the exit code
        if (g.uninstallMode)
            Uninstall();
        else
            InstallFiles();
        StopAdb();
        if (g.uninstallMode && g.closeAfterUninstall)
            SpawnSelfDelete();
        return g.files == Phase::Ok ? 0 : 1;
    }
    if (g.questOnly && !g.shotMode && !g.uninstallMode) {
        // Run from the installed copy (uninstall.exe): its folder holds quest\FragmentsVR.apk and adb.
        if (!g.dryRun)
            g.dir = SelfPath().parent_path();
        g.step = 2;
        g.quest.lastScan = -100;
    }
    g.scanning = !g.shotMode && !g.uninstallMode && !g.questOnly;
    g.scanStart = 0;

    WNDCLASSEXW wc{ sizeof wc, CS_CLASSDC, WndProc, 0, 0, inst, nullptr, LoadCursor(nullptr, IDC_ARROW), nullptr, nullptr, L"FragmentsVRSetup", nullptr };
    RegisterClassExW(&wc);
    UINT dpiX = GetDpiForSystem();
    // Windows' own scaling, times a fit to the screen: the window should take about 60% of the height, never less
    // than 1.2x the design size, so it is not tiny on a big monitor running at 100%.
    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    float fit = std::clamp((workArea.bottom - workArea.top) * 0.6f / (dpiX / 96.0f) / 620.0f, 1.2f, 2.0f);
    g_k = g.shotMode ? 1.0f : dpiX / 96.0f * fit;
    RECT rc{ 0, 0, (LONG)(kWidth * g_k), (LONG)(kHeight * g_k) };
    DWORD style = g.shotMode ? (DWORD)WS_CAPTION : (DWORD)(WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX);
    AdjustWindowRectExForDpi(&rc, style, FALSE, 0, dpiX);
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int winW = rc.right - rc.left, winH = rc.bottom - rc.top;
    int winX = work.left + (work.right - work.left - winW) / 2, winY = work.top + (work.bottom - work.top - winH) / 2;
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, g.uninstallMode ? L"FragmentsVR uninstall" : L"FragmentsVR setup", style, winX,
        winY, winW, winH, nullptr, nullptr, inst, nullptr);
    if (HICON icon = LoadIconW(inst, MAKEINTRESOURCEW(1))) {
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)icon);
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)icon);
    }
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, 20, &dark, sizeof dark);
    int corner = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, 33, &corner, sizeof corner);
    MARGINS shadow{ 0, 0, 0, 1 }; // a thin frame extension is what gives a borderless window its shadow
    DwmExtendFrameIntoClientArea(hwnd, &shadow);

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain> swap;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11Texture2D> offscreen;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0 };
    if (g.shotMode) {
        D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 1, D3D11_SDK_VERSION, &device, nullptr, &context);
        D3D11_TEXTURE2D_DESC td{};
        td.Width = kWidth;
        td.Height = kHeight;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.BindFlags = D3D11_BIND_RENDER_TARGET;
        device->CreateTexture2D(&td, nullptr, &offscreen);
        device->CreateRenderTargetView(offscreen.Get(), nullptr, &rtv);
    } else {
        DXGI_SWAP_CHAIN_DESC sd{};
        sd.BufferCount = 2;
        sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.OutputWindow = hwnd;
        sd.SampleDesc.Count = 1;
        sd.Windowed = TRUE;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        if (FAILED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 1, D3D11_SDK_VERSION, &sd, &swap, &device, nullptr, &context))) {
            MessageBoxW(nullptr, L"Could not start Direct3D 11.", L"FragmentsVR setup", MB_ICONERROR);
            return 1;
        }
        ComPtr<ID3D11Texture2D> back;
        swap->GetBuffer(0, IID_PPV_ARGS(&back));
        device->CreateRenderTargetView(back.Get(), nullptr, &rtv);
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    LoadFonts();
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(device.Get(), context.Get());
    g_logo = LoadLogo(device.Get());

    auto draw = [&](bool present) {
        const float clear[4] = { 11 / 255.f, 14 / 255.f, 26 / 255.f, 1 };
        context->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
        context->ClearRenderTargetView(rtv.Get(), clear);
        D3D11_VIEWPORT vp{ 0, 0, kWidth * g_k, kHeight * g_k, 0, 1 };
        context->RSSetViewports(1, &vp);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        if (present && swap)
            swap->Present(1, 0);
    };

    int exitCode = 0;
    if (g.shotMode) {
        std::error_code ec;
        fs::create_directories(shotDir, ec);
        for (int v = g.uninstallMode ? 11 : 0; v <= (g.uninstallMode ? 13 : 17); ++v) {
            if (!g.uninstallMode && v >= 11 && v <= 13)
                continue;
            Demo(v);
            bool quit = false;
            for (int pass = 0; pass < 3; ++pass) { // a few frames so layout and hover settle
                Frame(hwnd, &quit);
                draw(false);
            }
            wchar_t name[32];
            swprintf_s(name, L"%s_%02d.png", g.uninstallMode ? L"uninstall" : L"setup", v);
            if (!SavePng(device.Get(), context.Get(), offscreen.Get(), shotDir / name))
                exitCode = 1;
        }
    } else {
        ShowWindow(hwnd, SW_SHOWDEFAULT);
        UpdateWindow(hwnd);
        bool quit = false;
        while (!quit) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
                if (msg.message == WM_QUIT)
                    quit = true;
            }
            if (quit)
                break;
            if (IsIconic(hwnd)) {
                Sleep(50);
                continue;
            }
            Nav nav = Frame(hwnd, &quit);
            Advance(nav);
            Tick();
            draw(true);
        }
    }

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    if (!g.shotMode) {
        StopAdb();
        if (g.uninstallMode && g.closeAfterUninstall)
            SpawnSelfDelete();
    }
    CoUninitialize();
    return exitCode;
}
