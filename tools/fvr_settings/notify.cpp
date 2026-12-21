// Desktop notices: things the panel has to say when nobody can see it, because the only headset
// can't connect (its FragmentsVR app is too old, or newer than this PC's). A tray icon and a
// Windows notification; clicking either does the fix (opens the installer's Your Quest page, or
// the release page). Runs its own thread with a message-only window, so the overlay loop only
// posts what it sees.

#include "notify.h"

#include "panel.h"

#include <shellapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <thread>

using Microsoft::WRL::ComPtr;
using panel::ExeDir;
using panel::LaunchQuestInstall;
using panel::Log;

namespace notify {

// The logo PNG as a window / tray icon (needs COM on this thread).
HICON IconFromPng(const std::filesystem::path& file, bool smallSize)
{
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))))
        return nullptr;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> converter;
    const UINT size = static_cast<UINT>(GetSystemMetrics(smallSize ? SM_CXSMICON : SM_CXICON));
    if (FAILED(wic->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(wic->CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(frame.Get(), size, size, WICBitmapInterpolationModeFant)) ||
        FAILED(wic->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(scaler.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
            WICBitmapPaletteTypeCustom)))
        return nullptr;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = static_cast<LONG>(size);
    bi.bmiHeader.biHeight = -static_cast<LONG>(size);
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP color = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!color)
        return nullptr;
    converter->CopyPixels(nullptr, size * 4, size * size * 4, static_cast<BYTE*>(bits));
    HBITMAP mask = CreateBitmap(static_cast<int>(size), static_cast<int>(size), 1, 1, nullptr);
    ICONINFO ii{ TRUE, 0, 0, mask, color };
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(mask);
    DeleteObject(color);
    return icon;
}
namespace {

constexpr UINT kTrayMessage = WM_APP + 1; // from the tray icon / its notification
constexpr UINT kStateMessage = WM_APP + 2; // wParam = Kind, posted by Update
constexpr UINT kIconId = 1;
// The same problem again (the headset was taken off and put back on): no new notification for
// this long, the tray icon stays meanwhile.
constexpr auto kQuietAfterShown = std::chrono::minutes(10);
constexpr auto kKeepIcon = std::chrono::seconds(60); // after the problem stops being seen


struct State
{
    HWND hwnd = nullptr;
    HICON icon = nullptr;
    Kind shown = Kind::None;          // what the tray icon is about now
    std::chrono::steady_clock::time_point lastSeen{}, notifiedAt[3]{};
    bool notified[3] = {};
};

std::thread g_thread;
std::atomic<HWND> g_hwnd{ nullptr };
std::atomic<bool> g_quit{ false }; // Stop was called (maybe before the window existed to be told)
State g_state;

void DoFix(Kind kind)
{
    if (kind == Kind::OldQuestApp)
        LaunchQuestInstall();
    else if (kind == Kind::NewerQuestApp)
        ShellExecuteW(nullptr, L"open", L"https://github.com/Whims-Dev/fr4gm3nts-vr/releases/latest", nullptr, nullptr, SW_SHOWNORMAL);
}

void Show(State& s, Kind kind)
{
    NOTIFYICONDATAW nid{ sizeof(nid) };
    nid.hWnd = s.hwnd;
    nid.uID = kIconId;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    nid.uCallbackMessage = kTrayMessage;
    nid.hIcon = s.icon ? s.icon : LoadIconW(nullptr, IDI_WARNING);
    const bool old = kind == Kind::OldQuestApp;
    wcscpy_s(nid.szTip, old ? L"FragmentsVR: your Quest's app needs a one-time update. Click to install it."
                            : L"FragmentsVR: your Quest's app is newer than this PC's. Click to get the update.");
    if (s.shown == Kind::None) {
        Shell_NotifyIconW(NIM_ADD, &nid);
        nid.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &nid);
    } else {
        Shell_NotifyIconW(NIM_MODIFY, &nid);
    }
    s.shown = kind;

    const int i = static_cast<int>(kind);
    const auto now = std::chrono::steady_clock::now();
    if (s.notified[i] && now - s.notifiedAt[i] < kQuietAfterShown)
        return;
    s.notified[i] = true;
    s.notifiedAt[i] = now;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_WARNING | NIIF_RESPECT_QUIET_TIME;
    wcscpy_s(nid.szInfoTitle, old ? L"Your Quest has an older FragmentsVR app" : L"Your Quest's FragmentsVR app is newer than this PC's");
    wcscpy_s(nid.szInfo, old ? L"It can't connect until it's updated once. Plug the Quest into this PC with USB, then click here to install the new app."
                             : L"Update FragmentsVR on this PC and it connects. Click here for the newest release.");
    Shell_NotifyIconW(NIM_MODIFY, &nid);
    Log("desktop notice: %s", old ? "old Quest app" : "newer Quest app");
}

void Hide(State& s)
{
    if (s.shown == Kind::None)
        return;
    NOTIFYICONDATAW nid{ sizeof(nid) };
    nid.hWnd = s.hwnd;
    nid.uID = kIconId;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    s.shown = Kind::None;
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    State& s = g_state;
    switch (msg) {
    case kStateMessage: {
        const Kind kind = static_cast<Kind>(wParam);
        if (kind != Kind::None) {
            s.lastSeen = std::chrono::steady_clock::now();
            if (kind != s.shown) // newly seen: icon, and a notification unless one went out recently
                Show(s, kind);
        } else if (s.shown != Kind::None && std::chrono::steady_clock::now() - s.lastSeen > kKeepIcon) {
            Hide(s);
        }
        return 0;
    }
    case kTrayMessage:
        switch (LOWORD(lParam)) {
        case NIN_BALLOONUSERCLICK:
        case NIN_SELECT:
        case NIN_KEYSELECT:
            DoFix(s.shown);
            break;
        default:
            break;
        }
        return 0;
    case WM_CLOSE:
        Hide(s);
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

void Thread()
{
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"FragmentsVRNotify";
    RegisterClassExW(&wc);
    g_state.hwnd = CreateWindowExW(0, wc.lpszClassName, L"FragmentsVR", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    g_state.icon = IconFromPng(ExeDir() / "fvr_settings_icon.png");
    g_hwnd = g_state.hwnd;
    if (g_quit) // Stop came before the window did: it couldn't post the close
        PostMessageW(g_state.hwnd, WM_CLOSE, 0, 0);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
        DispatchMessageW(&msg);
    if (g_state.icon)
        DestroyIcon(g_state.icon);
    CoUninitialize();
}

} // namespace

void Start()
{
    if (!g_thread.joinable()) {
        g_quit = false;
        g_thread = std::thread(Thread);
    }
}

void Update(Kind kind)
{
    if (HWND hwnd = g_hwnd.load())
        PostMessageW(hwnd, kStateMessage, static_cast<WPARAM>(kind), 0);
}

void Stop()
{
    g_quit = true;
    if (HWND hwnd = g_hwnd.exchange(nullptr))
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
    if (g_thread.joinable())
        g_thread.join();
}

} // namespace notify
