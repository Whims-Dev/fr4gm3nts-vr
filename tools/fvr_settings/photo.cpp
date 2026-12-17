#include "photo.h"

#include <windows.h>
#include <mmsystem.h>
#include <objbase.h>
#include <shlobj.h>
#include <wincodec.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <iterator>
#include <thread>

#include "gifrec.h"
#include "panel.h" // Log, Mul, Inverse

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

namespace photo {

using namespace panel;

namespace {

constexpr int kFinderSize = 1024;     // the viewfinder's texture: the frame is drawn into its top-left corner, square pixels
constexpr int kRingSize = 256;        // the hold-still ring's own texture (sharp however big the frame is)
constexpr float kShowAfter = 0.2f;    // seconds in the pose before the outline shows (no flicker while grabbing)
constexpr float kCountAfter = 1.0f;   // held still this long before the countdown circle starts (user: not straight away)
constexpr float kMoveReset = 0.1f;    // moving for this long = adjusting the frame: countdown gone, the wait starts over
constexpr float kStillSpeed = 0.12f;  // m/s: slower than this counts as still
constexpr float kPhotoTime = 4.2f;    // the photo card's time in front of you (developed for the last ~1.5 s of it)
constexpr double kMirrorLag = 0.04;   // SteamVR's mirror image shows our outline where it was about this long ago
constexpr float kMostRoom = 0.12f;    // the furthest the outline moves out when the frame moves fast (tangents); past it, it fades
constexpr double kRecordBytes = 160e6; // a GIF's pictures held in memory at most (big, smooth ones stop sooner)
constexpr float kDevelopTime = 2.4f;  // the picture coming up out of the dark, after the flash
constexpr float kThrowSpeed = 1.4f;   // m/s: let go faster than this = thrown
constexpr float kFlyTime = 3.0f;      // longest it flies before bursting in the air (it bursts where it lands)
constexpr float kBurstTime = 0.8f;    // the burst's length
constexpr int kBurstSize = 832;       // the burst's texture (2026-12-08: 640 at up to 4 m wide was blurry)
constexpr float kBurstScale = 0.55f;  // the burst's size and the pieces' speeds, vs the first version (user: too big)
constexpr float kBurstPx = kBurstSize / 640.0f; // pixel-sized details (lines, sparks) keep their look
constexpr int kStarBins = 2048;       // a starburst's radius, looked up by angle
constexpr unsigned kTriggerTouch = 1u << 6;
constexpr unsigned kThumbTouches = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 5) | (1u << 8); // A/B (X/Y), stick, thumbrest

float Clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

uint32_t Pack(float r, float g, float b, float a)
{
    auto c = [](float v) { return static_cast<uint32_t>(Clamp01(v / 255.0f) * 255.0f + 0.5f); };
    return c(r) | c(g) << 8 | c(b) << 16 | static_cast<uint32_t>(Clamp01(a) * 255.0f + 0.5f) << 24;
}

// 16-bit mono 48 kHz samples -> WAV bytes (for PlaySound).
std::vector<uint8_t> MakeWav(const std::vector<int16_t>& s)
{
    std::vector<uint8_t> wav;
    const int rate = 48000, n = static_cast<int>(s.size());
    auto put32 = [&](uint32_t v) { for (int k = 0; k < 4; ++k) wav.push_back(static_cast<uint8_t>(v >> (8 * k))); };
    auto put16 = [&](uint16_t v) { wav.push_back(static_cast<uint8_t>(v)); wav.push_back(static_cast<uint8_t>(v >> 8)); };
    const uint32_t bytes = static_cast<uint32_t>(n * 2);
    wav.insert(wav.end(), { 'R', 'I', 'F', 'F' });
    put32(36 + bytes);
    wav.insert(wav.end(), { 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ' });
    put32(16);
    put16(1);
    put16(1);
    put32(rate);
    put32(rate * 2);
    put16(2);
    put16(16);
    wav.insert(wav.end(), { 'd', 'a', 't', 'a' });
    put32(bytes);
    const uint8_t* p = reinterpret_cast<const uint8_t*>(s.data());
    wav.insert(wav.end(), p, p + bytes);
    return wav;
}

float Noise(uint32_t& seed)
{
    seed = seed * 1664525u + 1013904223u;
    return static_cast<float>(static_cast<int32_t>(seed) >> 8) / 8388608.0f; // -1..1
}

// A camera shutter: two short clicks of noise, the second softer.
const std::vector<uint8_t>& ShutterSound()
{
    static std::vector<uint8_t> wav;
    if (!wav.empty())
        return wav;
    const int rate = 48000, n = rate * 90 / 1000;
    std::vector<int16_t> s(n);
    uint32_t seed = 12345;
    for (int i = 0; i < n; ++i) {
        const float noise = Noise(seed);
        const float t = static_cast<float>(i) / rate;
        float env = std::exp(-t / 0.006f);
        if (t > 0.045f)
            env += 0.6f * std::exp(-(t - 0.045f) / 0.008f);
        s[i] = static_cast<int16_t>(std::clamp(noise * env * 0.55f, -1.0f, 1.0f) * 32767.0f);
    }
    return wav = MakeWav(s);
}

// Recording starts: two quick rising notes.
const std::vector<uint8_t>& RecordSound()
{
    static std::vector<uint8_t> wav;
    if (!wav.empty())
        return wav;
    const int rate = 48000, n = rate * 160 / 1000;
    std::vector<int16_t> s(n);
    for (int i = 0; i < n; ++i) {
        const float t = static_cast<float>(i) / rate, u = t < 0.07f ? t : t - 0.07f;
        const float env = std::min(1.0f, u / 0.004f) * std::exp(-u / 0.03f);
        s[i] = static_cast<int16_t>(std::sin(6.2831853f * (t < 0.07f ? 880.0f : 1318.5f) * u) * env * 0.25f * 32767.0f);
    }
    return wav = MakeWav(s);
}

// The burst: the explosion sound shipped next to the exe (fvr_settings_burst.wav, from
// assets/explosion.mp3, trimmed), or if that's missing a low thump under a crackle of noise.
const std::vector<uint8_t>& BurstSound()
{
    static std::vector<uint8_t> wav;
    if (!wav.empty())
        return wav;
    {
        std::ifstream f(ExeDir() / L"fvr_settings_burst.wav", std::ios::binary);
        std::vector<uint8_t> file((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (file.size() > 44 && std::memcmp(file.data(), "RIFF", 4) == 0)
            return wav = std::move(file);
    }
    const int rate = 48000, n = rate * 450 / 1000;
    std::vector<int16_t> s(n);
    uint32_t seed = 777;
    float lp = 0, phase = 0;
    for (int i = 0; i < n; ++i) {
        const float t = static_cast<float>(i) / rate;
        lp += (Noise(seed) - lp) * 0.35f; // a softer noise
        const float crackle = lp * std::exp(-t / 0.09f) * 1.4f;
        phase += 6.2831853f * (95.0f - 50.0f * std::min(1.0f, t / 0.2f)) / rate; // falling pitch
        const float thump = std::sin(phase) * std::exp(-t / 0.07f) * std::min(1.0f, t / 0.003f);
        s[i] = static_cast<int16_t>(std::clamp((crackle + thump) * 0.6f, -1.0f, 1.0f) * 32767.0f);
    }
    return wav = MakeWav(s);
}

// Plays the burst sound at a volume (0..1): a copy with its samples scaled (PlaySound has no
// volume of its own). The copy must outlive the sound, so the last one is stopped before it's
// rewritten.
void PlayBurst(float gain)
{
    static std::vector<uint8_t> play;
    const std::vector<uint8_t>& wav = BurstSound();
    PlaySoundW(nullptr, nullptr, 0);
    play = wav;
    // Find the 16-bit samples: the "data" chunk, after "RIFF....WAVE".
    size_t at = 12;
    while (at + 8 <= play.size()) {
        uint32_t len;
        std::memcpy(&len, &play[at + 4], 4);
        if (std::memcmp(&play[at], "data", 4) == 0) {
            const size_t end = std::min(play.size(), at + 8 + static_cast<size_t>(len));
            for (size_t i = at + 8; i + 1 < end; i += 2) {
                int16_t v;
                std::memcpy(&v, &play[i], 2);
                v = static_cast<int16_t>(std::lround(v * gain));
                std::memcpy(&play[i], &v, 2);
            }
            break;
        }
        at += 8 + len + (len & 1);
    }
    PlaySoundW(reinterpret_cast<LPCWSTR>(play.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

// The photo as an instant print: rounded paper with a faint grain and a cool gradient, the picture
// set into it (rounded, a soft inner shadow along its top and left, a slanted sheen across it), and
// the time it was taken written in the chin.
std::vector<uint32_t> PolaroidCard(const std::vector<uint32_t>& rgba, int w, int h, int b, int bottom)
{
    const int tw = w + 2 * b, th = h + b + bottom;
    std::vector<uint32_t> card(static_cast<size_t>(tw) * th);
    const float rc = b * 0.9f, rp = std::max(2.0f, b * 0.35f); // the paper's and the picture's corner radii
    auto rounded = [](float x, float y, float x0, float y0, float x1, float y1, float r) { // coverage of a rounded box
        const float cx = std::clamp(x, x0 + r, x1 - r), cy = std::clamp(y, y0 + r, y1 - r);
        return Clamp01(r - std::hypot(x - cx, y - cy) + 0.5f);
    };
    uint32_t seed = 12345;
    const float inner = b * 0.7f; // the inner shadow's reach
    for (int y = 0; y < th; ++y)
        for (int x = 0; x < tw; ++x) {
            const float px = x + 0.5f, py = y + 0.5f;
            const float paperA = rounded(px, py, 0, 0, static_cast<float>(tw), static_cast<float>(th), rc);
            const float fy = py / th, grain = Noise(seed) * 2.5f;
            float r = 251 - 13 * fy + grain, g = 249 - 15 * fy + grain, bl = 255 - 6 * fy + grain; // cool white, a touch darker toward the chin
            const float photoA = rounded(px, py, static_cast<float>(b), static_cast<float>(b), static_cast<float>(b + w), static_cast<float>(b + h), rp);
            // A hairline lip around the picture (the paper's edge over it).
            const float lip = rounded(px, py, b - 1.2f, b - 1.2f, b + w + 1.2f, b + h + 1.2f, rp + 1.2f) - photoA;
            if (lip > 0) {
                const float k = lip * 0.18f;
                r += (40 - r) * k, g += (34 - g) * k, bl += (60 - bl) * k;
            }
            if (photoA > 0) {
                const int ix = std::clamp(x - b, 0, w - 1), iy = std::clamp(y - b, 0, h - 1);
                const uint32_t c = rgba[static_cast<size_t>(iy) * w + ix];
                float pr = static_cast<float>(c & 0xff), pg = static_cast<float>(c >> 8 & 0xff), pb = static_cast<float>(c >> 16 & 0xff);
                // Inner shadow: the paper overhangs the picture a little at the top and left.
                const float dTop = py - b, dLeft = px - b;
                const float shade = 0.28f * (1 - Clamp01(dTop / inner)) * (1 - Clamp01(dTop / inner)) +
                                    0.16f * (1 - Clamp01(dLeft / inner)) * (1 - Clamp01(dLeft / inner));
                pr *= 1 - shade, pg *= 1 - shade, pb *= 1 - shade;
                // A soft sheen slanting across the upper left of the picture.
                const float diag = (dLeft / w) + (dTop / h) * 0.8f;
                const float sheen = 0.10f * std::exp(-((diag - 0.42f) * (diag - 0.42f)) / 0.012f) + 0.05f * Clamp01(1 - diag * 1.6f);
                pr += (255 - pr) * sheen, pg += (255 - pg) * sheen, pb += (255 - pb) * sheen;
                r += (pr - r) * photoA, g += (pg - g) * photoA, bl += (pb - bl) * photoA;
            }
            card[static_cast<size_t>(y) * tw + x] = Pack(r, g, bl, paperA);
        }
    // The time, handwritten in the chin (GDI draws it white on black; that's the coverage).
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_s(&tm, &now);
    wchar_t day[32], clock[16];
    wcsftime(day, 32, L"%d %b %Y", &tm);
    wcsftime(clock, 16, L"%H:%M", &tm);
    const std::wstring text = std::wstring(day) + L"  \x00B7  " + clock; // (the dot added here: wcsftime mangles it)
    const int textH = std::max(10, static_cast<int>(bottom * 0.34f));
    const int areaW = tw - 2 * b, areaH = bottom - b / 2;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = areaW;
    bi.bmiHeader.biHeight = -areaH;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bmp = dc ? CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    if (bmp && bits) {
        HGDIOBJ oldBmp = SelectObject(dc, bmp);
        std::memset(bits, 0, static_cast<size_t>(areaW) * areaH * 4);
        HFONT font = CreateFontW(-textH, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
            DEFAULT_PITCH, L"Segoe Print");
        HGDIOBJ oldFont = SelectObject(dc, font);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        RECT rr{ 0, 0, areaW, areaH };
        DrawTextW(dc, text.c_str(), -1, &rr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        GdiFlush();
        const uint32_t* cov = static_cast<const uint32_t*>(bits);
        const int ox = b + static_cast<int>(b * 0.3f), oy = b + h + b / 4;
        for (int y = 0; y < areaH; ++y)
            for (int x = 0; x < areaW; ++x) {
                const float a = (cov[static_cast<size_t>(y) * areaW + x] & 0xff) / 255.0f * 0.85f;
                const int cx = ox + x, cy = oy + y;
                if (a <= 0 || cx >= tw || cy >= th)
                    continue;
                uint32_t& c = card[static_cast<size_t>(cy) * tw + cx];
                const float pa = (c >> 24) / 255.0f;
                c = Pack((c & 0xff) * (1 - a) + 86 * a, (c >> 8 & 0xff) * (1 - a) + 96 * a, (c >> 16 & 0xff) * (1 - a) + 214 * a, pa); // periwinkle ink
            }
        // And a small acid-green dot at the chin's right, like a sticker.
        const float dx = static_cast<float>(tw - b - b * 0.6f), dy = static_cast<float>(b + h + bottom * 0.5f), dr = std::max(3.0f, b * 0.32f);
        for (int y = static_cast<int>(dy - dr - 2); y <= static_cast<int>(dy + dr + 2); ++y)
            for (int x = static_cast<int>(dx - dr - 2); x <= static_cast<int>(dx + dr + 2); ++x) {
                if (x < 0 || y < 0 || x >= tw || y >= th)
                    continue;
                const float a = Clamp01(dr - std::hypot(x + 0.5f - dx, y + 0.5f - dy) + 0.5f);
                uint32_t& c = card[static_cast<size_t>(y) * tw + x];
                c = Pack((c & 0xff) * (1 - a) + 166 * a, (c >> 8 & 0xff) * (1 - a) + 230 * a, (c >> 16 & 0xff) * (1 - a) + 0 * a, (c >> 24) / 255.0f);
            }
        SelectObject(dc, oldFont);
        DeleteObject(font);
        SelectObject(dc, oldBmp);
    }
    if (bmp)
        DeleteObject(bmp);
    if (dc)
        DeleteDC(dc);
    return card;
}

void Hold(int hand, unsigned mask) // hide parts of a controller from games for a moment (see the driver's "hold")
{
    char cmd[32], reply[16];
    snprintf(cmd, sizeof(cmd), "hold %d %u", hand, mask);
    if (vr::IVRDebug* debug = vr::VRDebug())
        debug->DriverDebugRequest(vr::k_unTrackedDeviceIndex_Hmd, cmd, reply, sizeof(reply));
}

// Turns about an axis (unit) by `a` radians, as a 3x4 matrix with no move.
vr::HmdMatrix34_t Turn(const float ax[3], float a)
{
    const float c = std::cos(a), s = std::sin(a), k = 1 - c, x = ax[0], y = ax[1], z = ax[2];
    return { { { c + x * x * k, x * y * k - z * s, x * z * k + y * s, 0 },
               { y * x * k + z * s, c + y * y * k, y * z * k - x * s, 0 },
               { z * x * k - y * s, z * y * k + x * s, c + z * z * k, 0 } } };
}

void Buzz(int hand)
{
    char reply[16];
    if (vr::IVRDebug* debug = vr::VRDebug())
        debug->DriverDebugRequest(vr::k_unTrackedDeviceIndex_Hmd, hand ? "buzz 1" : "buzz 0", reply, sizeof(reply));
}


// PNG bytes of an RGBA picture (WIC), "" on failure.
std::string EncodePng(const std::vector<uint32_t>& rgba, int w, int h)
{
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))))
        return {};
    std::vector<uint32_t> bgra(rgba.size());
    for (size_t i = 0; i < rgba.size(); ++i) {
        const uint32_t c = rgba[i];
        bgra[i] = (c & 0xff00ff00u) | (c & 0xffu) << 16 | (c >> 16 & 0xffu);
    }
    ComPtr<IStream> stream;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> props;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) || FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) ||
        FAILED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) || FAILED(enc->CreateNewFrame(&frame, &props)) ||
        FAILED(frame->Initialize(props.Get())) || FAILED(frame->SetSize(w, h)) || FAILED(frame->SetPixelFormat(&fmt)) ||
        FAILED(frame->WritePixels(h, w * 4, static_cast<UINT>(bgra.size() * 4), reinterpret_cast<BYTE*>(bgra.data()))) ||
        FAILED(frame->Commit()) || FAILED(enc->Commit()))
        return {};
    STATSTG st{};
    stream->Stat(&st, STATFLAG_NONAME);
    std::string out(static_cast<size_t>(st.cbSize.QuadPart), '\0');
    const LARGE_INTEGER zero{};
    stream->Seek(zero, STREAM_SEEK_SET, nullptr);
    ULONG got = 0;
    stream->Read(out.data(), static_cast<ULONG>(out.size()), &got);
    out.resize(got);
    return out;
}

// On the clipboard as a picture (a DIB, for most apps) and as PNG (for those that take it).
bool CopyToClipboard(const std::vector<uint32_t>& rgba, int w, int h, const std::string& png)
{
    bool open = false;
    for (int i = 0; i < 10 && !(open = OpenClipboard(nullptr)); ++i)
        Sleep(20); // (someone else may have it for a moment)
    if (!open)
        return false;
    EmptyClipboard();
    bool ok = false;
    const size_t bytes = static_cast<size_t>(w) * h * 4;
    if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + bytes)) {
        auto* bi = static_cast<BITMAPINFOHEADER*>(GlobalLock(mem));
        *bi = {};
        bi->biSize = sizeof(BITMAPINFOHEADER);
        bi->biWidth = w;
        bi->biHeight = h; // bottom-up
        bi->biPlanes = 1;
        bi->biBitCount = 32;
        bi->biCompression = BI_RGB;
        bi->biSizeImage = static_cast<DWORD>(bytes);
        auto* px = reinterpret_cast<uint32_t*>(bi + 1);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const uint32_t c = rgba[static_cast<size_t>(h - 1 - y) * w + x];
                px[static_cast<size_t>(y) * w + x] = (c & 0xff00ff00u) | (c & 0xffu) << 16 | (c >> 16 & 0xffu);
            }
        GlobalUnlock(mem);
        ok = SetClipboardData(CF_DIB, mem) != nullptr;
        if (!ok)
            GlobalFree(mem);
    }
    if (!png.empty())
        if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, png.size())) {
            memcpy(GlobalLock(mem), png.data(), png.size());
            GlobalUnlock(mem);
            if (!SetClipboardData(RegisterClipboardFormatW(L"PNG"), mem))
                GlobalFree(mem);
        }
    CloseClipboard();
    return ok;
}

// On the clipboard as a file, like copying it in Explorer (a GIF pasted as a picture would stand still).
bool CopyAsFile(const fs::path& file)
{
    const std::wstring name = file.wstring();
    const size_t bytes = sizeof(DROPFILES) + (name.size() + 2) * sizeof(wchar_t); // (the list ends with an extra 0)
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (!mem)
        return false;
    auto* d = static_cast<DROPFILES*>(GlobalLock(mem));
    d->pFiles = sizeof(DROPFILES);
    d->fWide = TRUE;
    memcpy(d + 1, name.data(), name.size() * sizeof(wchar_t));
    GlobalUnlock(mem);
    bool open = false;
    for (int i = 0; i < 10 && !(open = OpenClipboard(nullptr)); ++i)
        Sleep(20);
    bool ok = false;
    if (open) {
        EmptyClipboard();
        ok = SetClipboardData(CF_HDROP, mem) != nullptr;
        CloseClipboard();
    }
    if (!ok)
        GlobalFree(mem);
    return ok;
}

// A name for a new picture: "FragmentsVR <date> <time>.png" (a number after it if that's taken).
fs::path NewFile(const fs::path& folder, const wchar_t* ext)
{
    std::error_code ec;
    fs::create_directories(folder, ec);
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_s(&tm, &now);
    wchar_t stamp[64];
    wcsftime(stamp, 64, L"FragmentsVR %Y-%m-%d %H-%M-%S", &tm);
    fs::path file = folder / (std::wstring(stamp) + ext);
    for (int k = 2; fs::exists(file, ec); ++k)
        file = folder / (std::wstring(stamp) + L" (" + std::to_wstring(k) + L")" + ext);
    return file;
}

} // namespace

std::string Png(const std::vector<uint32_t>& rgba, int w, int h) { return EncodePng(rgba, w, h); }
fs::path NewFile(const wchar_t* ext) { return NewFile(Folder(), ext); }

fs::path Folder()
{
    PWSTR p = nullptr;
    fs::path out;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Pictures, 0, nullptr, &p)))
        out = fs::path(p) / L"FragmentsVR";
    CoTaskMemFree(p);
    return out;
}

bool RecycleFile(const fs::path& file)
{
    std::wstring from = file.wstring();
    from.push_back(L'\0'); // the list ends with an extra 0
    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
    return SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted;
}

bool CopyFileToClipboard(const fs::path& file)
{
    if (_wcsicmp(file.extension().c_str(), L".gif") == 0)
        return CopyAsFile(file);
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
        FAILED(wic->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) ||
        FAILED(dec->GetFrame(0, &frame)) || FAILED(wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return false;
    UINT w = 0, h = 0;
    conv->GetSize(&w, &h);
    if (!w || !h || w > 16384 || h > 16384)
        return false;
    std::vector<uint32_t> rgba(static_cast<size_t>(w) * h);
    if (FAILED(conv->CopyPixels(nullptr, w * 4, static_cast<UINT>(rgba.size() * 4), reinterpret_cast<BYTE*>(rgba.data()))))
        return false;
    std::string png;
    if (_wcsicmp(file.extension().c_str(), L".png") == 0) { // the file itself, for apps that take PNG
        std::ifstream f(file, std::ios::binary);
        png.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    return CopyToClipboard(rgba, static_cast<int>(w), static_cast<int>(h), png);
}

bool Camera::Init(ID3D11Device* device, ID3D11DeviceContext* context)
{
    m_device = device;
    m_context = context;
    if (!BuildCompose())
        Log("photo: couldn't build the card shader (the photo shows without developing)");
    if (!m_grabber.Init(device))
        Log("photo: couldn't set up recording (photos only)");
    D3D11_TEXTURE2D_DESC td{};
    td.Width = td.Height = kFinderSize;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device->CreateTexture2D(&td, nullptr, &m_finderTex)))
        return false;
    td.Width = td.Height = kRingSize;
    if (FAILED(device->CreateTexture2D(&td, nullptr, &m_ringTex)))
        return false;
    m_pixels.assign(static_cast<size_t>(kFinderSize) * kFinderSize, 0);
    m_ringPixels.assign(static_cast<size_t>(kRingSize) * kRingSize, 0);
    vr::VROverlay()->CreateOverlay("fragmentsvr.viewfinder", "FragmentsVR viewfinder", &m_finder);
    vr::VROverlay()->CreateOverlay("fragmentsvr.viewring", "FragmentsVR viewfinder ring", &m_ring);
    vr::VROverlay()->CreateOverlay("fragmentsvr.photo", "FragmentsVR photo", &m_photo);
    vr::VROverlay()->CreateOverlay("fragmentsvr.photoburst", "FragmentsVR photo burst", &m_burst);
    vr::VROverlay()->CreateOverlay("fragmentsvr.photodot0", "FragmentsVR photo pointer (left)", &m_dot[0]);
    vr::VROverlay()->CreateOverlay("fragmentsvr.photodot1", "FragmentsVR photo pointer (right)", &m_dot[1]);
    MakeDots();
    for (int h = 0; h < 2; ++h)
        if (m_dot[h] != vr::k_ulOverlayHandleInvalid) {
            vr::VROverlay()->SetOverlaySortOrder(m_dot[h], 3); // over the photo
            vr::VROverlay()->SetOverlayWidthInMeters(m_dot[h], 0.022f);
        }
    {
        D3D11_TEXTURE2D_DESC bd{};
        bd.Width = bd.Height = kBurstSize;
        bd.MipLevels = bd.ArraySize = 1;
        bd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        bd.SampleDesc.Count = 1;
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        device->CreateTexture2D(&bd, nullptr, &m_burstTex);
        m_burstPixels.assign(static_cast<size_t>(kBurstSize) * kBurstSize, 0);
        m_burstAcc.assign(static_cast<size_t>(kBurstSize) * kBurstSize * 4, 0.0f);
    }
    if (m_ring != vr::k_ulOverlayHandleInvalid) {
        vr::VROverlay()->SetOverlaySortOrder(m_ring, 1); // over the outline
        vr::Texture_t tex{ m_ringTex.Get(), vr::TextureType_DirectX, vr::ColorSpace_Auto };
        vr::VROverlay()->SetOverlayTexture(m_ring, &tex);
    }
    return m_finder != vr::k_ulOverlayHandleInvalid && m_photo != vr::k_ulOverlayHandleInvalid && m_ring != vr::k_ulOverlayHandleInvalid;
}

void Camera::HoldMirror(bool on, double now)
{
    if (!vr::VRCompositor())
        return;
    for (int e = 0; e < 2; ++e) {
        if (on && !m_mirror[e] && m_device) {
            vr::VRCompositor()->GetMirrorTextureD3D11(e ? vr::Eye_Right : vr::Eye_Left, m_device, reinterpret_cast<void**>(&m_mirror[e]));
            m_mirrorSince = now;
        } else if (!on && m_mirror[e]) {
            vr::VRCompositor()->ReleaseMirrorTextureD3D11(m_mirror[e]);
            m_mirror[e] = nullptr;
        }
    }
}

void Camera::Shutdown()
{
    if (m_clip)
        m_clip->Cancel();
    m_clip.reset();
    m_grabber.Stop();
    HoldMirror(false, 0);
    if (m_finder != vr::k_ulOverlayHandleInvalid)
        vr::VROverlay()->DestroyOverlay(m_finder);
    if (m_photo != vr::k_ulOverlayHandleInvalid)
        vr::VROverlay()->DestroyOverlay(m_photo);
    if (m_ring != vr::k_ulOverlayHandleInvalid)
        vr::VROverlay()->DestroyOverlay(m_ring);
    if (m_burst != vr::k_ulOverlayHandleInvalid)
        vr::VROverlay()->DestroyOverlay(m_burst);
    for (vr::VROverlayHandle_t& d : m_dot)
        if (d != vr::k_ulOverlayHandleInvalid) {
            vr::VROverlay()->DestroyOverlay(d);
            d = vr::k_ulOverlayHandleInvalid;
        }
    m_finder = m_photo = m_ring = m_burst = vr::k_ulOverlayHandleInvalid;
}

std::string Camera::TakeMessage()
{
    std::string m;
    m.swap(m_message);
    return m;
}

bool Camera::TakeEdit(fs::path* file)
{
    if (!m_toEdit)
        return false;
    fs::path f;
    {
        std::lock_guard<std::mutex> g(m_toEdit->lock);
        if (!m_toEdit->done)
            return false;
        f = m_toEdit->file;
    }
    m_toEdit.reset();
    if (f.empty())
        return false;
    *file = f;
    return true;
}

// The frame between two hands as seen from `view` (room -> eye or head): tangents of the
// rectangle with the hands at opposite corners, a little inside them (so the controllers stay
// out of the picture), and how far ahead it is, turned by `roll`.
Camera::Rect Camera::Frame(const vr::HmdMatrix34_t& view, const vr::HmdMatrix34_t& a, const vr::HmdMatrix34_t& b, float roll)
{
    Rect r;
    float tx[2], ty[2], depth = 0;
    const vr::HmdMatrix34_t* hands[2] = { &a, &b };
    for (int h = 0; h < 2; ++h) {
        const vr::HmdMatrix34_t& m = *hands[h];
        float q[3];
        for (int i = 0; i < 3; ++i)
            q[i] = view.m[i][0] * m.m[0][3] + view.m[i][1] * m.m[1][3] + view.m[i][2] * m.m[2][3] + view.m[i][3];
        if (q[2] > -0.08f)
            return r; // not out in front
        tx[h] = q[0] / -q[2];
        ty[h] = q[1] / -q[2];
        depth += -q[2] * 0.5f;
    }
    r.roll = roll;
    const float c = std::cos(r.roll), s = std::sin(r.roll);
    for (int h = 0; h < 2; ++h) { // into the turned frame
        const float x = tx[h], y = ty[h];
        tx[h] = c * x + s * y;
        ty[h] = -s * x + c * y;
    }
    const float inset = 0.035f / depth;
    r.x0 = std::min(tx[0], tx[1]) + inset;
    r.x1 = std::max(tx[0], tx[1]) - inset;
    r.y0 = std::min(ty[0], ty[1]) + inset;
    r.y1 = std::max(ty[0], ty[1]) - inset;
    r.depth = depth;
    r.ok = r.x1 - r.x0 > 0.1f && r.y1 - r.y0 > 0.08f;
    return r;
}

// Places an overlay on the frame: facing the head, the frame's size at its depth (wider by
// `margin`), `toward` metres nearer you, turned `roll` radians.
vr::HmdMatrix34_t Camera::CenterPose(const vr::HmdMatrix34_t& head, const Rect& r, float toward, float roll)
{
    const float cx = (r.x0 + r.x1) * 0.5f * r.depth, cy = (r.y0 + r.y1) * 0.5f * r.depth;
    const float cr = std::cos(r.roll), sr = std::sin(r.roll);
    const float c = std::cos(r.roll + roll), s = std::sin(r.roll + roll);
    const vr::HmdMatrix34_t local = { { { c, -s, 0, cr * cx - sr * cy }, { s, c, 0, sr * cx + cr * cy }, { 0, 0, 1, -r.depth + toward } } };
    return Mul(head, local);
}

void Camera::PlaceOn(vr::VROverlayHandle_t overlay, const vr::HmdMatrix34_t& head, const Rect& r, float toward, float roll, float margin)
{
    const vr::HmdMatrix34_t world = CenterPose(head, r, toward, roll);
    vr::VROverlay()->SetOverlayWidthInMeters(overlay, (r.x1 - r.x0) * r.depth * (1.0f + margin));
    vr::VROverlay()->SetOverlayTransformAbsolute(overlay, vr::TrackingUniverseStanding, &world);
}

// The same, but riding on the headset: SteamVR moves it with your head at full frame rate, so it
// stays smooth when you look around (only the hands' movement waits for us).
void Camera::PlaceOnHead(vr::VROverlayHandle_t overlay, const Rect& r, float toward, float width)
{
    const vr::HmdMatrix34_t identity = { { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 } } };
    const vr::HmdMatrix34_t local = CenterPose(identity, r, toward, 0.0f);
    vr::VROverlay()->SetOverlayWidthInMeters(overlay, width);
    vr::VROverlay()->SetOverlayTransformTrackedDeviceRelative(overlay, vr::k_unTrackedDeviceIndex_Hmd, &local);
}

// The outline (corner brackets thicker) and the flash, at the frame's own size in square pixels
// (only the edges are worked out; the inside is clear).
void Camera::DrawViewfinder(const Rect& r, float progress, float flash, bool recording)
{
    const float W = (r.x1 - r.x0) * r.depth, H = (r.y1 - r.y0) * r.depth;
    const float ppm = std::min({ kFinderSize / W, kFinderSize / H, 5000.0f }); // pixels per metre
    const int w = std::clamp(static_cast<int>(W * ppm), 16, kFinderSize), h = std::clamp(static_cast<int>(H * ppm), 16, kFinderSize);
    const float p = 1.0f / ppm;
    const float t = std::max(0.0045f * r.depth, 1.5f * p), tb = 2.4f * t, L = std::min(W, H) * 0.2f;
    const float k = progress > 0.02f ? progress : 0.0f; // white -> acid green as the ring fills
    const float lr = recording ? 255 : 246 + (166 - 246) * k, lg = recording ? 106 : 243 + (230 - 243) * k, lb = recording ? 77 : 255 + (0 - 255) * k;
    const int band = std::min({ static_cast<int>(std::ceil((tb + 2 * p) * ppm)), w / 2, h / 2 });
    const uint32_t fill = flash > 0 ? Pack(255, 255, 255, flash * 0.75f) : 0;
    auto cover = [p](float d, float th) { return Clamp01((th - d) / p + 0.5f); };
    auto shade = [&](int i, int j) {
        const float x = (i + 0.5f) * p, y = (j + 0.5f) * p, dx = std::min(x, W - x), dy = std::min(y, H - y);
        const bool corner = (x < L || x > W - L) && (y < L || y > H - L);
        const float th = corner ? tb : t;
        float a = std::max(cover(dx, th), cover(dy, th)) * (corner ? 1.0f : 0.85f);
        float cr = lr, cg = lg, cb = lb;
        if (flash > 0) { // the flash fills it white
            const float f = flash * 0.75f, na = a + f * (1 - a);
            cr = (cr * a + 255 * f * (1 - a)) / na, cg = (cg * a + 255 * f * (1 - a)) / na, cb = (cb * a + 255 * f * (1 - a)) / na;
            a = na;
        }
        return Pack(cr, cg, cb, a);
    };
    for (int j = 0; j < h; ++j) {
        uint32_t* row = m_pixels.data() + static_cast<size_t>(j) * kFinderSize;
        std::fill_n(row, w, fill);
        if (j < band || j >= h - band) {
            for (int i = 0; i < w; ++i)
                row[i] = shade(i, j);
        } else {
            for (int i = 0; i < band; ++i) {
                row[i] = shade(i, j);
                row[w - 1 - i] = shade(w - 1 - i, j);
            }
        }
    }
    const D3D11_BOX box{ 0, 0, 0, static_cast<UINT>(w), static_cast<UINT>(h), 1 };
    m_context->UpdateSubresource(m_finderTex.Get(), 0, &box, m_pixels.data(), kFinderSize * 4, 0);
    vr::Texture_t tex{ m_finderTex.Get(), vr::TextureType_DirectX, vr::ColorSpace_Auto };
    vr::VROverlay()->SetOverlayTexture(m_finder, &tex);
    const vr::VRTextureBounds_t bounds{ 0, 0, static_cast<float>(w) / kFinderSize, static_cast<float>(h) / kFinderSize };
    vr::VROverlay()->SetOverlayTextureBounds(m_finder, &bounds);
}

// The hold-still ring: a dark track filling green clockwise from the top, with a soft dark disc
// behind it so it reads on bright scenes. Before the countdown (progress 0): a crosshair marking
// the middle of the frame (user, 2026-12-08).
void Camera::DrawRing(float progress)
{
    if (std::fabs(progress - m_ringDrawn) < 0.002f)
        return;
    m_ringDrawn = progress;
    const int n = kRingSize;
    if (progress <= 0) {
        // A small thin + (a camera's center mark), with a soft dark edge for bright scenes.
        const float c = n * 0.5f, gap = 0.0f, len = n * 0.2f, half = n * 0.008f, edge = n * 0.018f;
        for (int j = 0; j < n; ++j)
            for (int i = 0; i < n; ++i) {
                const float x = std::fabs(i + 0.5f - c), y = std::fabs(j + 0.5f - c);
                // Distance to the nearest arm: along an axis, between gap and len.
                const auto arm = [&](float along, float across) {
                    const float out = along < gap ? gap - along : along > len ? along - len : 0.0f;
                    return std::sqrt(out * out + across * across);
                };
                const float d = std::min(arm(x, y), arm(y, x));
                const float line = Clamp01(half - d + 0.5f);
                const float shadow = Clamp01(half + edge - d) * 0.45f;
                const float a = line + shadow * (1 - line);
                const float k = a > 0 ? line / a : 0;
                m_ringPixels[static_cast<size_t>(j) * n + i] = Pack(246 * k, 243 * k, 255 * k, a);
            }
        m_context->UpdateSubresource(m_ringTex.Get(), 0, nullptr, m_ringPixels.data(), n * 4, 0);
        vr::Texture_t tex{ m_ringTex.Get(), vr::TextureType_DirectX, vr::ColorSpace_Auto };
        vr::VROverlay()->SetOverlayTexture(m_ring, &tex);
        return;
    }
    const float c = n * 0.5f, R = n * 0.34f, T = n * 0.085f; // ring radius and thickness, pixels
    const float end = progress * 6.2831853f;
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            const float rx = i + 0.5f - c, ry = j + 0.5f - c, dist = std::sqrt(rx * rx + ry * ry);
            const float ring = Clamp01(T * 0.5f - std::fabs(dist - R) + 0.5f);
            const float disc = Clamp01(R + T * 0.5f + 6 - dist) * 0.35f; // the shadow behind
            float ang = std::atan2(rx, -ry);
            if (ang < 0)
                ang += 6.2831853f;
            const float lit = progress >= 1 ? 1.0f : Clamp01((end - ang) * R + 0.5f); // anti-aliased arc end
            const float tr = 44 + (166 - 44) * lit, tg = 39 + (230 - 39) * lit, tbl = 64 + (0 - 64) * lit;
            const float ra = ring * (0.8f + 0.2f * lit);
            const float a = ra + disc * (1 - ra);
            const float k = a > 0 ? ra / a : 0; // the ring over the disc (the disc is black)
            m_ringPixels[static_cast<size_t>(j) * n + i] = Pack(tr * k, tg * k, tbl * k, a);
        }
    m_context->UpdateSubresource(m_ringTex.Get(), 0, nullptr, m_ringPixels.data(), n * 4, 0);
    vr::Texture_t tex{ m_ringTex.Get(), vr::TextureType_DirectX, vr::ColorSpace_Auto };
    vr::VROverlay()->SetOverlayTexture(m_ring, &tex);
}

// The record light: a coral dot (blinking) in a ring that fills toward the longest a GIF can be.
void Camera::DrawRecord(float progress, bool lit)
{
    const int look = static_cast<int>(progress * 100) * 2 + (lit ? 1 : 0);
    if (look == m_recordLook)
        return;
    m_recordLook = look;
    const int n = kRingSize;
    const float c = n * 0.5f, R = n * 0.40f, T = n * 0.07f, dot = n * 0.22f, end = progress * 6.2831853f;
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            const float x = i + 0.5f - c, y = j + 0.5f - c, d = std::sqrt(x * x + y * y);
            float ang = std::atan2(x, -y);
            if (ang < 0)
                ang += 6.2831853f;
            const float arc = Clamp01((end - ang) * R + 0.5f);
            const float ring = Clamp01(T * 0.5f - std::fabs(d - R) + 0.5f) * (0.25f + 0.75f * arc);
            const float mid = Clamp01(dot - d + 0.5f) * (lit ? 1.0f : 0.3f);
            const float disc = Clamp01(R + T * 0.5f + 4 - d) * 0.6f; // dark behind, for bright scenes
            const float on = std::max(ring, mid), a = on + disc * (1 - on), k = a > 0 ? on / a : 0;
            m_ringPixels[static_cast<size_t>(j) * n + i] = Pack(18 + (255 - 18) * k, 6 + (106 - 6) * k, 11 + (77 - 11) * k, a);
        }
    m_context->UpdateSubresource(m_ringTex.Get(), 0, nullptr, m_ringPixels.data(), n * 4, 0);
    vr::Texture_t tex{ m_ringTex.Get(), vr::TextureType_DirectX, vr::ColorSpace_Auto };
    vr::VROverlay()->SetOverlayTexture(m_ring, &tex);
}

namespace {

// One eye's image, read back from SteamVR's mirror copy: where the frame's points land in it, and
// its pixels.
struct EyeImage
{
    bool ok = false;
    vr::HmdMatrix34_t toEye{}; // the head (when the outline showed) -> this eye (now)
    float L = -1, R = 1, T = -1, B = 1; // its image edges as OpenVR raw tangents: T is the DOWNWARD edge (tan of the down angle, < 0), B the upward one
    int w = 0, h = 0;
    bool bgra = false;
    std::vector<uint32_t> px; // as stored (RGBA or BGRA)

    // A head-space point -> (u, v) in the image and how far inside its edges it is: 0 outside,
    // fading to 1 within 3% of the edge (as FragmentsVR View's steady mode blends the eyes).
    float Where(const float p[3], float* u, float* v) const
    {
        float q[3];
        for (int i = 0; i < 3; ++i)
            q[i] = toEye.m[i][0] * p[0] + toEye.m[i][1] * p[1] + toEye.m[i][2] * p[2] + toEye.m[i][3];
        return Look(q, u, v);
    }
    // The same for a point or direction already in this eye's space; shiftU moves it sideways in the image.
    float Look(const float q[3], float* u, float* v, float shiftU = 0) const
    {
        if (q[2] > -1e-3f)
            return 0;
        *u = (q[0] / -q[2] - L) / (R - L) + shiftU;
        *v = (B + q[1] / q[2]) / (B - T); // (OpenVR's "top" is the downward edge, "bottom" the upward one)
        return Clamp01(std::min(std::min(*u, 1 - *u), std::min(*v, 1 - *v)) / 0.03f);
    }
    // Bilinear, as linear 0..255 floats (r, g, b).
    void Sample(float u, float v, float out[3]) const
    {
        const float fx = u * w - 0.5f, fy = v * h - 0.5f;
        const int x0 = static_cast<int>(std::floor(fx)), y0 = static_cast<int>(std::floor(fy));
        const float ax = fx - x0, ay = fy - y0;
        auto at = [&](int x, int y) { return px[static_cast<size_t>(std::clamp(y, 0, h - 1)) * w + std::clamp(x, 0, w - 1)]; };
        const uint32_t c[4] = { at(x0, y0), at(x0 + 1, y0), at(x0, y0 + 1), at(x0 + 1, y0 + 1) };
        const float wt[4] = { (1 - ax) * (1 - ay), ax * (1 - ay), (1 - ax) * ay, ax * ay };
        for (int ch = 0; ch < 3; ++ch) {
            const int shift = (bgra ? 2 - ch : ch) * 8;
            float sum = 0;
            for (int k = 0; k < 4; ++k)
                sum += static_cast<float>(c[k] >> shift & 0xff) * wt[k];
            out[ch] = sum;
        }
    }
};

} // namespace

// The picture: what the outline showed, from the spot in the room it marked, taken from the left
// eye's image and filled in from the right eye's where the left doesn't reach (the same blend as
// FragmentsVR View's steady mode), each as the game last drew it.
bool Camera::Capture(const Input& in)
{
    vr::TrackedDevicePose_t poses[vr::k_unMaxTrackedDeviceCount];
    const bool last = vr::VRCompositor() && vr::VRCompositor()->GetLastPoses(poses, vr::k_unMaxTrackedDeviceCount, nullptr, 0) == vr::VRCompositorError_None;
    const vr::HmdMatrix34_t head = last && poses[vr::k_unTrackedDeviceIndex_Hmd].bPoseIsValid
        ? poses[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking : in.head;
    const Rect& r = m_photoRect;

    EyeImage eyes[2];
    for (int e = 0; e < 2; ++e) {
        const vr::EVREye which = e ? vr::Eye_Right : vr::Eye_Left;
        EyeImage& ei = eyes[e];
        ei.toEye = Mul(Inverse(Mul(head, vr::VRSystem()->GetEyeToHeadTransform(which))), m_photoHead);
        vr::VRSystem()->GetProjectionRaw(which, &ei.L, &ei.R, &ei.T, &ei.B);
        ID3D11ShaderResourceView* srv = m_mirror[e]; // (held since framing began; see HoldMirror)
        const bool held = srv != nullptr;
        if (!held)
            vr::VRCompositor()->GetMirrorTextureD3D11(which, m_device, reinterpret_cast<void**>(&srv));
        if (!srv)
            continue;
        ComPtr<ID3D11Resource> res;
        srv->GetResource(&res);
        ComPtr<ID3D11Texture2D> src;
        D3D11_TEXTURE2D_DESC d{};
        if (res && SUCCEEDED(res.As(&src)))
            src->GetDesc(&d);
        ei.bgra = d.Format == DXGI_FORMAT_B8G8R8A8_UNORM || d.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB || d.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS;
        const bool rgba = d.Format == DXGI_FORMAT_R8G8B8A8_UNORM || d.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || d.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS;
        D3D11_TEXTURE2D_DESC sd = d;
        sd.MipLevels = sd.ArraySize = 1;
        sd.Usage = D3D11_USAGE_STAGING;
        sd.BindFlags = 0;
        sd.MiscFlags = 0;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> staging;
        D3D11_MAPPED_SUBRESOURCE m{};
        if (!src || d.SampleDesc.Count != 1 || !(ei.bgra || rgba)) {
            Log("photo: can't read the %s eye's mirror texture (format %d, samples %u)", e ? "right" : "left", d.Format, d.SampleDesc.Count);
        } else if (SUCCEEDED(m_device->CreateTexture2D(&sd, nullptr, &staging))) {
            m_context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, src.Get(), 0, nullptr);
            if (SUCCEEDED(m_context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) {
                ei.w = static_cast<int>(d.Width);
                ei.h = static_cast<int>(d.Height);
                ei.px.resize(static_cast<size_t>(ei.w) * ei.h);
                for (int y = 0; y < ei.h; ++y)
                    memcpy(ei.px.data() + static_cast<size_t>(y) * ei.w, static_cast<const uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch, static_cast<size_t>(ei.w) * 4);
                m_context->Unmap(staging.Get(), 0);
                ei.ok = true;
            }
        }
        if (!held)
            vr::VRCompositor()->ReleaseMirrorTextureD3D11(srv);
    }
    {   // (in the log: a stale or black picture shows as the same or a zero brightness)
        double sum = 0;
        size_t n = 0;
        for (const EyeImage& ei : eyes)
            for (size_t i = 0; i < ei.px.size(); i += 97, ++n)
                sum += (ei.px[i] & 0xFF) + ((ei.px[i] >> 8) & 0xFF) + ((ei.px[i] >> 16) & 0xFF);
        Log("photo: mirror held %.2f s, brightness %.1f", m_mirror[0] || m_mirror[1] ? m_last - m_mirrorSince : -1.0, n ? sum / (3.0 * n) : 0.0);
    }
    if (!eyes[0].ok && !eyes[1].ok) {
        Log("photo: no mirror texture");
        return false;
    }

    // The frame's points in the head's view then (turned by its roll), at its depth.
    const float c = std::cos(r.roll), s = std::sin(r.roll);
    auto point = [&](float fx, float fy, float p[3]) {
        p[0] = (c * fx - s * fy) * r.depth;
        p[1] = (s * fx + c * fy) * r.depth;
        p[2] = -r.depth;
    };
    {
        float p[3], u, v;
        point((r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f, p);
        if ((!eyes[0].ok || eyes[0].Where(p, &u, &v) <= 0) && (!eyes[1].ok || eyes[1].Where(p, &u, &v) <= 0)) {
            Log("photo: the frame is outside the view");
            return false;
        }
    }
    // The size: the eye image's own detail across the frame.
    const EyeImage& ref = eyes[0].ok ? eyes[0] : eyes[1];
    const int w = std::min(4096, static_cast<int>((r.x1 - r.x0) * ref.w / (ref.R - ref.L)));
    const int h = std::min(4096, static_cast<int>((r.y1 - r.y0) * ref.h / (ref.B - ref.T)));
    if (w < 32 || h < 32) {
        Log("photo: the frame is too small");
        return false;
    }
    // Where the left eye doesn't reach, the right eye fills in. It sees from ~6 cm to the side, so the
    // spot on the frame (arm's length away) lines up with something else from there: whatever stood
    // meters behind the frame turned up twice. So the right eye looks along the LEFT eye's line of
    // sight (as if far away, like View's steady mode), nudged sideways by however much lines the two
    // pictures up best where both see the scene (the distance of what's at the seam).
    const bool both = eyes[0].ok && eyes[1].ok;
    float rot[3][3] = {}; // left eye -> right eye, turn only
    if (both) {
        const vr::HmdMatrix34_t lr = Mul(eyes[1].toEye, Inverse(eyes[0].toEye));
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                rot[i][j] = lr.m[i][j];
    }
    auto rightEye = [&](const float p[3], float shiftU, float* u, float* v) -> float {
        if (!eyes[1].ok)
            return 0;
        if (!both)
            return eyes[1].Where(p, u, v);
        const vr::HmdMatrix34_t& t = eyes[0].toEye;
        float ql[3], qr[3];
        for (int i = 0; i < 3; ++i)
            ql[i] = t.m[i][0] * p[0] + t.m[i][1] * p[1] + t.m[i][2] * p[2] + t.m[i][3];
        for (int i = 0; i < 3; ++i)
            qr[i] = rot[i][0] * ql[0] + rot[i][1] * ql[1] + rot[i][2] * ql[2];
        return eyes[1].Look(qr, u, v, shiftU);
    };
    float shiftU = 0;
    if (both) {
        struct Pair { float ul, vl, ur, vr, gray; };
        std::vector<Pair> pairs;
        bool needed = false;
        for (int y = 0; y < h; y += 3) {
            const float fy = r.y1 - (y + 0.5f) / h * (r.y1 - r.y0);
            for (int x = 0; x < w; x += 3) {
                float p[3], ul, vl, ur, vr_;
                point(r.x0 + (x + 0.5f) / w * (r.x1 - r.x0), fy, p);
                const float wl = eyes[0].Where(p, &ul, &vl);
                if (wl < 1 && rightEye(p, 0, &ur, &vr_) > 0)
                    needed = true;
                if (wl >= 1 && ul > 0.75f && rightEye(p, 0, &ur, &vr_) > 0) { // (near the left eye's inner edge)
                    float g[3];
                    eyes[0].Sample(ul, vl, g);
                    pairs.push_back({ ul, vl, ur, vr_, g[0] + g[1] + g[2] });
                }
            }
        }
        if (needed && pairs.size() >= 200) {
            const int range = eyes[1].w / 20; // (up to ~5% of the image width: things ~0.6 m away and further)
            double best = 1e30, zero = 0;
            int bestS = 0;
            for (int sp = -range; sp <= range; ++sp) {
                const float du = static_cast<float>(sp) / eyes[1].w;
                double sum = 0;
                size_t n = 0;
                for (const Pair& q : pairs) {
                    const float u = q.ur + du;
                    if (u < 0 || u > 1)
                        continue;
                    float g[3];
                    eyes[1].Sample(u, q.vr, g);
                    sum += std::fabs(g[0] + g[1] + g[2] - q.gray);
                    ++n;
                }
                if (n < pairs.size() / 2)
                    continue;
                const double mean = sum / n;
                if (sp == 0)
                    zero = mean;
                if (mean < best) {
                    best = mean;
                    bestS = sp;
                }
            }
            shiftU = static_cast<float>(bestS) / eyes[1].w;
            Log("photo: right eye lined up %+d px (difference %.1f, unshifted %.1f, %zu points)", bestS, best / 3, zero / 3, pairs.size());
        }
    }
    std::vector<uint32_t> pixels(static_cast<size_t>(w) * h);
    int fromRight = 0;
    for (int y = 0; y < h; ++y) {
        const float fy = r.y1 - (y + 0.5f) / h * (r.y1 - r.y0);
        for (int x = 0; x < w; ++x) {
            float p[3];
            point(r.x0 + (x + 0.5f) / w * (r.x1 - r.x0), fy, p);
            float ul = 0, vl = 0, ur = 0, vr_ = 0, l[3] = {}, rc[3] = {};
            const float wl = eyes[0].ok ? eyes[0].Where(p, &ul, &vl) : 0.0f;
            const float wr = rightEye(p, shiftU, &ur, &vr_);
            if (wl > 0)
                eyes[0].Sample(ul, vl, l);
            if (wr > 0 && wl < 1) {
                eyes[1].Sample(ur, vr_, rc);
                ++fromRight;
            }
            uint32_t out = 0xff000000u;
            for (int ch = 0; ch < 3; ++ch) {
                const float v = l[ch] * wl + rc[ch] * wr * (1 - wl);
                out |= static_cast<uint32_t>(std::clamp(v + 0.5f, 0.0f, 255.0f)) << (8 * ch);
            }
            pixels[static_cast<size_t>(y) * w + x] = out;
        }
    }
    if (fromRight)
        Log("photo: %d%% filled in from the right eye", static_cast<int>(100.0 * fromRight / (static_cast<double>(w) * h) + 0.5));
    if (m_set.show) {
        m_anim.reset(); // (a still one)
        m_animFrame.reset();
        ShowPhoto(pixels, w, h);
    }
    // Saving and the clipboard on a thread of their own (encoding takes a moment).
    const fs::path folder = Folder();
    const bool clip = m_set.clipboard;
    m_saved = std::make_shared<Saved>();
    std::thread([pixels = std::move(pixels), w, h, folder, clip, saved = m_saved] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const std::string png = EncodePng(pixels, w, h);
        const fs::path file = NewFile(folder, L".png");
        bool ok = false;
        if (!png.empty() && !folder.empty()) {
            std::ofstream f(file, std::ios::binary);
            f.write(png.data(), static_cast<std::streamsize>(png.size()));
            ok = f.good();
        }
        const bool copied = clip && CopyToClipboard(pixels, w, h, png);
        Log("photo: %dx%d %s, %s", w, h, ok ? Utf8String(file.c_str()).c_str() : "NOT saved", !clip ? "not copied (off)" : copied ? "copied" : "NOT copied");
        {
            std::lock_guard<std::mutex> g(saved->lock);
            saved->file = ok ? file : fs::path();
            saved->done = true;
            if (saved->discard && ok) // (deleted while it was being saved)
                Log("photo: deleted, %s", RecycleFile(file) ? "in the Recycle Bin" : "couldn't move it to the Recycle Bin");
        }
        CoUninitialize();
    }).detach();
    return true;
}

// ---------------------------------------------------------------- recording a GIF

// The frame as it is now, fixed to the head (the outline rides on the headset the same way, so the
// GIF shows exactly what's inside it).
gifrec::View Camera::RecordView(const Rect& r) const
{
    gifrec::View v;
    v.x0 = r.x0, v.x1 = r.x1, v.y0 = r.y0, v.y1 = r.y1;
    v.depth = r.depth;
    for (int e = 0; e < 2; ++e) {
        const vr::EVREye which = e ? vr::Eye_Right : vr::Eye_Left;
        v.eye[e] = m_mirror[e];
        const vr::HmdMatrix34_t toEye = Inverse(vr::VRSystem()->GetEyeToHeadTransform(which));
        memcpy(v.toEye[e], toEye.m, sizeof(v.toEye[e]));
        vr::VRSystem()->GetProjectionRaw(which, &v.proj[e][0], &v.proj[e][1], &v.proj[e][2], &v.proj[e][3]);
    }
    return v;
}

bool Camera::StartRecording(double now)
{
    const gifrec::View v = RecordView(m_rect);
    const int e = v.eye[0] ? 0 : 1;
    if (!v.eye[e])
        return false;
    // Its size: the eye image's own detail across the frame, at most the GIF size setting on the longer side.
    ComPtr<ID3D11Resource> res;
    ComPtr<ID3D11Texture2D> src;
    D3D11_TEXTURE2D_DESC d{};
    v.eye[e]->GetResource(&res);
    if (!res || FAILED(res.As(&src)))
        return false;
    src->GetDesc(&d);
    const float nw = (v.x1 - v.x0) * d.Width / (v.proj[e][1] - v.proj[e][0]), nh = (v.y1 - v.y0) * d.Height / (v.proj[e][3] - v.proj[e][2]);
    const float s = std::min(1.0f, static_cast<float>(m_set.gifSize) / std::max(nw, nh));
    const int w = static_cast<int>(nw * s) & ~1, h = static_cast<int>(nh * s) & ~1;
    if (w < 32 || h < 32 || !m_grabber.Start(m_device, v, w, h))
        return false;
    m_recordStep = std::clamp(m_set.gifStep, 0.03, 0.2);
    m_recordMax = static_cast<float>(std::min<double>(m_set.gifSeconds, kRecordBytes * m_recordStep / (static_cast<double>(w) * h)));
    m_recordMax = std::max(m_recordMax, 2.0f);
    Log("photo: recording %dx%d, a picture every %.2f s, %.0f s at most", w, h, m_recordStep, m_recordMax);
    m_clipSaved = std::make_shared<Saved>();
    m_clip = gifrec::Clip::Start(w, h, [folder = Folder(), clip = m_set.clipboard, saved = m_clipSaved, w, h](const std::string& gif) {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        fs::path file;
        bool ok = false;
        if (!gif.empty() && !folder.empty()) {
            file = NewFile(folder, L".gif");
            std::ofstream f(file, std::ios::binary);
            f.write(gif.data(), static_cast<std::streamsize>(gif.size()));
            f.close();
            ok = f.good();
        }
        bool gone = false;
        {
            std::lock_guard<std::mutex> g(saved->lock);
            saved->file = ok ? file : fs::path();
            saved->done = true;
            gone = saved->discard && ok; // (deleted while it was being saved)
            if (gone)
                Log("photo: deleted, %s", RecycleFile(file) ? "in the Recycle Bin" : "couldn't move it to the Recycle Bin");
        }
        if (!gone) {
            const bool copied = clip && ok && CopyAsFile(file);
            Log("photo: GIF (recorded %dx%d), %.1f MB, %s, %s", w, h, gif.size() / 1048576.0, ok ? Utf8String(file.c_str()).c_str() : "NOT saved",
                !clip ? "not copied (off)" : copied ? "copied" : "NOT copied");
        }
        CoUninitialize();
    }, m_set.gifSmall ? gifrec::Clip::kDefaultMaxBytes : 0);
    m_poster.clear();
    m_recordAt = now;
    m_nextGrab = now + 0.12; // (the countdown's outline, inside the frame, is still in the mirror image for a moment)
    for (Spot& spot : m_path)
        spot = { now, (m_rect.x0 + m_rect.x1) * 0.5f, (m_rect.y0 + m_rect.y1) * 0.5f };
    m_outlineRoom = 0;
    m_recorded = 0;
    m_stopAsked = m_recordOutline = false;
    m_recordLook = -1;
    m_triggerHoldAt = 0;
    m_triggerHeld[0] = m_triggerHeld[1] = true;
    m_triggerReady[0] = m_triggerReady[1] = true; // (the pose needs both let go)
    if (m_set.sound) {
        const std::vector<uint8_t>& wav = RecordSound();
        PlaySoundW(reinterpret_cast<LPCWSTR>(wav.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
    }
    Buzz(0);
    Buzz(1);
    Log("photo: recording %dx%d", w, h);
    return true;
}

void Camera::DropRecording(const char* why)
{
    if (!m_clip)
        return;
    Log("photo: recording dropped after %.1f s (%s)", m_last - m_recordAt, why);
    m_clip->Cancel();
    m_clip.reset();
    m_grabber.Stop();
    m_poster.clear();
}

void Camera::UpdateRecording(const Input& in, double now, const Rect& hands)
{
    const double t = now - m_recordAt;
    if (in.grip[0] < 0.35f || in.grip[1] < 0.35f || in.blocked) { // let go: never mind
        DropRecording(in.blocked ? "something else opened" : "let go");
        m_phase = Phase::Done;
        return;
    }
    bool pull[2];
    for (int h = 0; h < 2; ++h) {
        pull[h] = m_triggerReady[h] && in.trigger[h] > 0.6f;
        if (pull[h])
            m_triggerReady[h] = false;
    }
    if (pull[1] && !m_stopAsked) { // a picture instead
        DropRecording("a photo instead");
        m_phase = Phase::Capturing;
        m_captureAt = now + 0.06;
        return;
    }
    m_stopAsked |= pull[0] || t >= m_recordMax;
    if (hands.ok) { // the frame follows the middle of the hands; its size stays what it was when recording started (user)
        const float cx = (hands.x0 + hands.x1) * 0.5f, cy = (hands.y0 + hands.y1) * 0.5f;
        const float hw = (m_rect.x1 - m_rect.x0) * 0.5f, hh = (m_rect.y1 - m_rect.y0) * 0.5f;
        m_rect.x0 = cx - hw, m_rect.x1 = cx + hw, m_rect.y0 = cy - hh, m_rect.y1 = cy + hh;
    }
    // The mirror image is a little behind, so the outline in it is where the frame was then: moving or
    // turning the head fast, it used to slip into the picture. So the picture is cut where the frame was
    // then too, and the outline keeps further out the more the frame has moved just now.
    Rect then = m_rect;
    {
        const float cx = (m_rect.x0 + m_rect.x1) * 0.5f, cy = (m_rect.y0 + m_rect.y1) * 0.5f;
        m_path[m_pathAt++ % std::size(m_path)] = { now, cx, cy };
        float moved = 0;
        double nearest = 1e9;
        Spot was;
        for (const Spot& s : m_path) {
            if (now - s.t < 0.09)
                moved = std::max({ moved, std::fabs(s.x - cx), std::fabs(s.y - cy) });
            if (const double off = std::fabs(now - kMirrorLag - s.t); off < nearest)
                nearest = off, was = s;
        }
        then.x0 += was.x - cx, then.x1 += was.x - cx, then.y0 += was.y - cy, then.y1 += was.y - cy;
        m_outlineRoom = std::max(moved * 0.8f, m_outlineRoom - 0.3f * static_cast<float>(now - m_path[(m_pathAt + std::size(m_path) - 2) % std::size(m_path)].t));
    }
    std::vector<uint32_t> px;
    int at = 0;
    while (m_grabber.Poll(m_context, &px, &at)) {
        if (m_poster.empty())
            m_poster = px;
        ++m_recorded;
        m_clip->Push(std::move(px), at);
        px.clear();
    }
    if (!m_recorded && t > 1.5) {
        DropRecording("no pictures came");
        m_phase = Phase::Done;
        return;
    }
    if (m_stopAsked && m_recorded >= 5) { // (a few pictures at least, however quick the trigger was)
        FinishRecording(in, now);
        return;
    }
    if (now >= m_nextGrab) {
        m_grabber.Grab(m_context, RecordView(then), static_cast<int>(t * 100.0 + 0.5));
        m_nextGrab = std::max(m_nextGrab + m_recordStep, now); // (behind: from now, no catching up)
    }
}

void Camera::FinishRecording(const Input& in, double now)
{
    const int length = std::max(1, static_cast<int>((now - m_recordAt) * 100.0 + 0.5));
    Log("photo: recorded %.1f s, %d pictures", length / 100.0, m_recorded);
    m_clip->Finish(length);
    m_saved = m_clipSaved;
    m_grabber.Stop();
    m_photoRect = m_rect;
    m_photoHead = in.head;
    m_photoAt = m_flashAt = now;
    m_message = "photo";
    m_phase = Phase::Done;
    if (m_set.show) {
        // The card bigger than the GIF, so the print's edges and writing stay sharp.
        const int sw = m_clip->Width(), sh = m_clip->Height(), w = sw * 3 / 2, h = sh * 3 / 2;
        std::vector<uint32_t> big(static_cast<size_t>(w) * h);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                big[static_cast<size_t>(y) * w + x] = m_poster[static_cast<size_t>(y * sh / h) * sw + x * sw / w];
        m_anim = m_clip;
        m_animFrame.reset();
        m_animAt = now;
        ShowPhoto(big, w, h);
        m_photoTime = std::max(kPhotoTime, length / 100.0f + 2.5f); // (once through, at least)
    }
    m_clip.reset();
    m_poster.clear();
    if (m_set.sound) {
        const std::vector<uint8_t>& wav = ShutterSound();
        PlaySoundW(reinterpret_cast<LPCWSTR>(wav.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
    }
    Buzz(0);
    Buzz(1);
}

bool Camera::ShowFrame(int cs)
{
    if (!m_anim || !m_device)
        return false;
    const std::shared_ptr<const gifrec::Frame> f = m_anim->At(cs);
    if (!f || f == m_animFrame)
        return false;
    const int w = m_anim->Width(), h = m_anim->Height();
    if (!m_animTex) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w, td.Height = h;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_animTex)) || FAILED(m_device->CreateShaderResourceView(m_animTex.Get(), nullptr, &m_animSrv))) {
            m_anim.reset(); // (the still stays)
            return false;
        }
    }
    m_animPixels.resize(f->index.size());
    for (size_t i = 0; i < f->index.size(); ++i)
        m_animPixels[i] = f->palette[f->index[i]];
    m_context->UpdateSubresource(m_animTex.Get(), 0, nullptr, m_animPixels.data(), w * 4, 0);
    m_animFrame = f;
    return true;
}

// The photo, in a white border (thicker at the bottom, like an instant photo), shown where the frame was.
void Camera::ShowPhoto(const std::vector<uint32_t>& rgba, int w, int h)
{
    const int b = std::max(6, w * 35 / 1000), bottom = b * 3;
    const int tw = w + 2 * b, th = h + b + bottom;
    std::vector<uint32_t> card = PolaroidCard(rgba, w, h, b, bottom);
    D3D11_TEXTURE2D_DESC td{};
    td.Width = tw;
    td.Height = th;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA init{ card.data(), static_cast<UINT>(tw * 4), 0 };
    m_photoTex.Reset(), m_buttonsTex.Reset(), m_cardOutTex.Reset();
    m_photoSrv.Reset(), m_buttonsSrv.Reset(), m_cardOutRtv.Reset();
    m_animTex.Reset(), m_animSrv.Reset();
    m_photoTime = kPhotoTime;
    if (FAILED(m_device->CreateTexture2D(&td, &init, &m_photoTex)))
        return;
    m_cardShown.assign(static_cast<size_t>(tw) * th, 0); // the buttons layer: clear but for the buttons
    const D3D11_SUBRESOURCE_DATA clear{ m_cardShown.data(), static_cast<UINT>(tw * 4), 0 };
    m_device->CreateTexture2D(&td, &clear, &m_buttonsTex);
    D3D11_TEXTURE2D_DESC od = td;
    od.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    m_device->CreateTexture2D(&od, nullptr, &m_cardOutTex);
    if (m_buttonsTex && m_cardOutTex && m_composePs) {
        m_device->CreateShaderResourceView(m_photoTex.Get(), nullptr, &m_photoSrv);
        m_device->CreateShaderResourceView(m_buttonsTex.Get(), nullptr, &m_buttonsSrv);
        m_device->CreateRenderTargetView(m_cardOutTex.Get(), nullptr, &m_cardOutRtv);
    }
    m_card = std::move(card);
    m_cardW = tw, m_cardH = th;
    m_buttonR = std::max(16.0f, std::min(tw, th) * 0.085f);
    m_buttonX = tw - b - m_buttonR * 1.25f, m_buttonY = b + m_buttonR * 1.25f; // inside the picture's top-right corner
    m_keepX = b + m_buttonR * 1.25f, m_keepY = m_buttonY;                       // and its top-left one
    m_editX = tw * 0.5f, m_editY = m_buttonY;                                  // between them
    m_keeping = false;
    m_buttonState = -1;
    m_deleteArmedUntil = 0;
    m_picX = b, m_picY = b, m_picW = w, m_picH = h;
    m_developAt = m_last + 0.2; // (after the flash)
    m_develop = 0;
    m_developDrawn = -1;
    DrawCard(0);
    m_holder = -1;
    m_placed = m_flying = false;
    if (vr::VROverlay()) {
        vr::VROverlay()->SetOverlayTexelAspect(m_photo, 1.0f);
    }
    m_photoShown = true;
}

bool Camera::Update(const Input& in, double now)
{
    if (m_finder == vr::k_ulOverlayHandleInvalid)
        return false;
    const float dt = static_cast<float>(std::clamp(now - m_last, 0.0, 0.1));
    m_last = now;
    if (!m_set.on && m_phase != Phase::Capturing) { // turned off: let whatever's up finish fading, start nothing
        DropRecording("turned off");
        m_phase = Phase::Idle;
    }
    auto posed = [&](int h) {
        return in.valid[h] && in.grip[h] > 0.6f && in.trigger[h] < 0.12f && !(in.buttons[h] & kTriggerTouch) && !(in.buttons[h] & kThumbTouches);
    };
    Rect r;
    // (recording: the triggers are its buttons, so only the hands' places matter)
    if (m_set.on && !in.blocked && m_holder < 0 && (m_phase == Phase::Recording ? in.valid[0] && in.valid[1] : posed(0) && posed(1))) {
        // Starts where the hands are, then follows a little behind them (in the room, so turning your
        // head doesn't make it swim): over 80 ms. Always level with your view (no tilt: the hands'
        // own roll is too unsteady, and holding them the other way round flipped it).
        const bool fresh = m_phase == Phase::Idle;
        const float kp = fresh ? 1.0f : 1.0f - std::exp(-dt / 0.08f);
        vr::HmdMatrix34_t hand[2] = { in.hand[0], in.hand[1] };
        for (int h = 0; h < 2; ++h)
            for (int i = 0; i < 3; ++i) {
                m_steady[h][i] += (in.hand[h].m[i][3] - m_steady[h][i]) * kp;
                hand[h].m[i][3] = m_steady[h][i];
            }
        r = Frame(Inverse(in.head), hand[0], hand[1], 0.0f);
    }
    float speed = 0; // the faster hand, m/s
    for (int h = 0; h < 2; ++h) {
        const float* p = &in.hand[h].m[0][3];
        const float dx = in.hand[h].m[0][3] - m_was[h][0], dy = in.hand[h].m[1][3] - m_was[h][1], dz = in.hand[h].m[2][3] - m_was[h][2];
        if (dt > 0)
            speed = std::max(speed, std::sqrt(dx * dx + dy * dy + dz * dz) / dt);
        m_was[h][0] = p[0], m_was[h][1] = in.hand[h].m[1][3], m_was[h][2] = in.hand[h].m[2][3];
    }

    float progress = 0;
    switch (m_phase) {
    case Phase::Idle:
        if (r.ok) {
            m_phase = Phase::Framing;
            m_since = now;
            m_still = 0;
            m_moving = 0;
            m_countFrom = now + kCountAfter;
        }
        break;
    case Phase::Framing:
        if (!r.ok) {
            m_phase = Phase::Idle;
            break;
        }
        m_rect = r;
        // Adjusting the frame (moving for a moment) empties the countdown and restarts the wait, so
        // the circle only comes back after the hands are still again for kCountAfter. A brief wobble
        // only pauses it. (2026-12-08: the wait used to count from the pose's start only, and the
        // circle drained and refilled while adjusting, so it kept flashing.)
        m_moving = speed < kStillSpeed ? 0.0f : m_moving + dt;
        if (m_moving > kMoveReset) {
            m_still = 0;
            m_countFrom = now + kCountAfter;
        } else if (speed < kStillSpeed && now >= m_countFrom) {
            m_still += dt;
        }
        progress = Clamp01(m_still / std::max(0.1f, m_set.hold));
        if (progress >= 1) {
            if (!m_set.gifs) { // GIFs off: a photo (a moment after the outline is gone, so it isn't in it)
                m_phase = Phase::Capturing;
                m_captureAt = now + 0.06;
            } else if (StartRecording(now)) {
                m_phase = Phase::Recording;
            } else { // can't record: the picture, a moment after the outline is gone (so it isn't in it)
                Log("photo: couldn't start recording, taking a photo");
                m_phase = Phase::Capturing;
                m_captureAt = now + 0.06;
            }
        }
        break;
    case Phase::Recording:
        UpdateRecording(in, now, r);
        break;
    case Phase::Capturing:
        if (now >= m_captureAt) {
            m_photoRect = m_rect;
            m_photoHead = in.head;
            if (Capture(in)) {
                m_photoAt = now;
                m_flashAt = now;
                m_message = "photo";
                if (m_set.sound) {
                    const std::vector<uint8_t>& wav = ShutterSound();
                    PlaySoundW(reinterpret_cast<LPCWSTR>(wav.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
                }
                Buzz(0);
                Buzz(1);
            }
            m_phase = Phase::Done;
        }
        break;
    case Phase::Done: // one picture per frame: let go of a grip for the next (a pulled trigger ends the pose too, so that alone isn't it)
        if (in.grip[0] < 0.35f || in.grip[1] < 0.35f || !in.valid[0] || !in.valid[1])
            m_phase = Phase::Idle;
        break;
    }
    // The triggers are ours while recording, and until they're let go after it: games don't get them.
    if (m_triggerHeld[0] || m_triggerHeld[1]) {
        for (int h = 0; h < 2; ++h)
            if (m_phase != Phase::Recording && in.trigger[h] < 0.3f)
                m_triggerHeld[h] = false;
        if (now - m_triggerHoldAt > 0.1) { // (each lasts 0.3 s)
            m_triggerHoldAt = now;
            for (int h = 0; h < 2; ++h)
                if (m_triggerHeld[h])
                    Hold(h, 2);
        }
    }

    // Everything else of ours steps aside for the shot (user), gone before the first picture: the countdown is longer.
    const bool shot = m_phase == Phase::Recording || m_phase == Phase::Capturing || (m_phase == Phase::Framing && progress > 0);
    m_others = shot ? std::max(0.0f, m_others - dt / 0.2f) : std::min(1.0f, m_others + dt / 0.25f);

    HoldMirror(m_phase == Phase::Framing || m_phase == Phase::Recording || m_phase == Phase::Capturing, now);

    // The viewfinder: the outline while framing, then the flash where the picture was taken.
    const bool recording = m_phase == Phase::Recording;
    const bool framing = m_phase == Phase::Framing && now - m_since > kShowAfter;
    const float flash = static_cast<float>(1.0 - (now - m_flashAt) / 0.2);
    // Fades in over 0.12 s, and out the same when you let go (gone at once for the picture).
    m_fade = framing || recording ? std::min(1.0f, m_fade + dt / 0.12f) : m_phase == Phase::Capturing ? 0.0f : std::max(0.0f, m_fade - dt / 0.12f);
    if (recording) {
        // Just outside the frame, so it isn't in the GIF. Drawn once (it keeps its size).
        Rect out = m_rect;
        const float m = 0.018f;
        out.x0 -= m, out.x1 += m, out.y0 -= m, out.y1 += m;
        if (!m_recordOutline)
            DrawViewfinder(out, 0.0f, 0.0f, true);
        m_recordOutline = true;
        const float room = 2 * std::min(m_outlineRoom, kMostRoom), ow = out.x1 - out.x0, oh = out.y1 - out.y0; // (see UpdateRecording)
        PlaceOnHead(m_finder, out, 0.0f, ow * out.depth * std::max((ow + room) / ow, (oh + room) / oh));
        vr::VROverlay()->SetOverlayAlpha(m_finder, Clamp01(1 - (m_outlineRoom - kMostRoom) / 0.04f));
        if (!m_finderShown)
            vr::VROverlay()->ShowOverlay(m_finder);
        m_finderShown = true;
    } else if (framing || flash > 0 || m_fade > 0) {
        if (flash > 0 && !framing) { // the flash stays where the picture was
            DrawViewfinder(m_photoRect, 0.0f, flash);
            PlaceOn(m_finder, m_photoHead, m_photoRect, 0.0f, 0.0f, 0.0f);
            vr::VROverlay()->SetOverlayAlpha(m_finder, 1.0f);
        } else {
            if (framing)
                DrawViewfinder(m_rect, progress, 0.0f);
            PlaceOnHead(m_finder, m_rect, 0.0f, (m_rect.x1 - m_rect.x0) * m_rect.depth);
            vr::VROverlay()->SetOverlayAlpha(m_finder, m_fade * m_fade * (3 - 2 * m_fade));
        }
        if (!m_finderShown) {
            vr::VROverlay()->ShowOverlay(m_finder);
            m_finderShown = true;
        }
    } else if (m_finderShown) {
        vr::VROverlay()->HideOverlay(m_finder);
        m_finderShown = false;
    }
    // In the middle of the frame, its own size (sharp): the crosshair while framing, the countdown
    // ring once it runs. The ring fades out when the countdown is reset or the pose ends (user,
    // 2026-12-08), then the crosshair fades back in. Gone at once for the picture itself.
    const int want = !framing ? 0 : progress > 0 ? 2 : 1;
    if (m_phase == Phase::Capturing || recording) {
        m_ringMode = 0;
        m_ringAlpha = 0;
    } else if (want == m_ringMode || (want == 2 && m_ringMode == 1) || m_ringMode == 0) {
        if (want != m_ringMode) {
            m_ringAlpha = want == 2 ? 1.0f : 0.0f; // the ring takes over from the crosshair at once
            m_ringDrawn = -1;                      // (redraw: a nearly empty ring is close to "0")
        }
        m_ringMode = want;
        m_ringAlpha = std::min(1.0f, m_ringAlpha + dt / 0.15f);
        if (want == 2)
            m_ringHeld = progress;
    } else { // leaving: fade what's shown, then switch
        m_ringAlpha -= dt / (m_ringMode == 2 ? 0.25f : 0.12f);
        if (m_ringAlpha <= 0) {
            m_ringAlpha = 0;
            m_ringMode = want;
            m_ringDrawn = -1;
        }
    }
    if (recording) { // the record light, over the frame's top edge (outside the GIF)
        const float t = static_cast<float>(now - m_recordAt);
        DrawRecord(Clamp01(t / m_recordMax), std::fmod(t, 1.0f) < 0.6f);
        Rect at = m_rect;
        at.y0 = at.y1 = m_rect.y1 + 0.085f + std::min(m_outlineRoom, kMostRoom) * 1.5f;
        PlaceOnHead(m_ring, at, 0.002f, 0.085f * m_rect.depth);
        vr::VROverlay()->SetOverlayAlpha(m_ring, Clamp01(1 - (m_outlineRoom - kMostRoom) / 0.04f));
        if (!m_ringShown)
            vr::VROverlay()->ShowOverlay(m_ring);
        m_ringShown = true;
        m_ringDrawn = -1;
    } else if (m_ringMode != 0 && m_ringAlpha > 0) {
        DrawRing(m_ringMode == 2 ? m_ringHeld : 0.0f);
        PlaceOnHead(m_ring, m_rect, 0.002f, 0.032f * m_rect.depth / 0.34f);
        vr::VROverlay()->SetOverlayAlpha(m_ring, m_ringAlpha * m_ringAlpha * (3 - 2 * m_ringAlpha));
        if (!m_ringShown) {
            vr::VROverlay()->ShowOverlay(m_ring);
            m_ringShown = true;
        }
    } else if (m_ringShown) {
        vr::VROverlay()->HideOverlay(m_ring);
        m_ringShown = false;
        m_ringDrawn = -1;
    }

    m_dotWanted[0] = m_dotWanted[1] = false;
    UpdatePhoto(in, now, dt);
    ShowDots();
    return framing || recording;
}

// The card as shown, on the GPU: the plain card with its picture developed (comes up out of a dark
// blue-grey murk, brighter parts first, colour last, like an instant photo), the buttons over it.
static const char kComposeShader[] = R"(
Texture2D card : register(t0);
Texture2D buttons : register(t1);
Texture2D anim : register(t2);
SamplerState smp : register(s0);
// The picture's x0 y0 x1 y1 (pixels); dev: 0..1 developed, 1 = a GIF (anim) in place of the picture,
// its corners' radius, the inner shadow's reach (both as PolaroidCard draws them).
cbuffer P : register(b0) { float4 pic; float4 dev; };
float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
float4 ps(float4 pos : SV_Position) : SV_Target {
    int3 at = int3(pos.xy, 0);
    float4 c = card.Load(at);
    float k = dev.x;
    if (dev.y > 0 && pos.x >= pic.x && pos.y >= pic.y && pos.x < pic.z && pos.y < pic.w) {
        float2 wh = pic.zw - pic.xy, d = pos.xy - pic.xy;
        float3 p = anim.SampleLevel(smp, d / wh, 0).rgb;
        float2 sh = 1 - saturate(d / dev.w); // the same shadow and sheen as PolaroidCard
        p *= 1 - (0.28 * sh.y * sh.y + 0.16 * sh.x * sh.x);
        float diag = d.x / wh.x + d.y / wh.y * 0.8;
        p += (1 - p) * (0.10 * exp(-(diag - 0.42) * (diag - 0.42) / 0.012) + 0.05 * saturate(1 - diag * 1.6));
        float2 q = abs(d - wh * 0.5) - wh * 0.5 + dev.z; // rounded corners
        c.rgb = lerp(c.rgb, p, saturate(0.5 - (length(max(q, 0)) - dev.z)));
    }
    if (k < 1 && pos.x >= pic.x && pos.y >= pic.y && pos.x < pic.z && pos.y < pic.w) {
        float lum = dot(c.rgb, float3(0.299, 0.587, 0.114));
        float a = saturate(k * 1.35 - (1 - lum) * 0.35);
        a = a * a * (3 - 2 * a);
        float3 col = lerp(lum.xxx, c.rgb, k * k);
        c.rgb = lerp(float3(38, 41, 44) / 255.0, col, a);
    }
    float4 b = buttons.Load(at); // premultiplied
    return float4(c.rgb * (1 - b.a) + b.rgb, c.a);
}
)";

bool Camera::BuildCompose()
{
    ComPtr<ID3DBlob> vsb, psb, errors;
    if (FAILED(D3DCompile(kComposeShader, sizeof(kComposeShader) - 1, nullptr, nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vsb, &errors)) ||
        FAILED(D3DCompile(kComposeShader, sizeof(kComposeShader) - 1, nullptr, nullptr, nullptr, "ps", "ps_5_0", 0, 0, &psb, &errors))) {
        Log("photo: card shader: %s", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
        return false;
    }
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    m_device->CreateSamplerState(&sd, &m_animSampler);
    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = 32;
    cb.Usage = D3D11_USAGE_DEFAULT;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    return SUCCEEDED(m_device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &m_composeVs)) &&
           SUCCEEDED(m_device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &m_composePs)) &&
           SUCCEEDED(m_device->CreateBuffer(&cb, nullptr, &m_composeCb));
}

void Camera::ComposeCard()
{
    m_developDrawn = m_develop;
    ID3D11Texture2D* shown = m_photoTex.Get(); // (no shader: the plain card, no buttons)
    if (m_cardOutRtv && m_photoSrv && m_buttonsSrv) {
        const float p[8] = { static_cast<float>(m_picX), static_cast<float>(m_picY), static_cast<float>(m_picX + m_picW), static_cast<float>(m_picY + m_picH),
                             m_develop, m_anim && m_animFrame && m_animSrv ? 1.0f : 0.0f, std::max(2.0f, m_picX * 0.35f), m_picX * 0.7f };
        m_context->UpdateSubresource(m_composeCb.Get(), 0, nullptr, p, 0, 0);
        ID3D11RenderTargetView* rtv = m_cardOutRtv.Get();
        m_context->OMSetRenderTargets(1, &rtv, nullptr);
        m_context->OMSetBlendState(nullptr, nullptr, 0xffffffff);
        m_context->OMSetDepthStencilState(nullptr, 0);
        m_context->RSSetState(nullptr);
        const D3D11_VIEWPORT vp{ 0, 0, static_cast<float>(m_cardW), static_cast<float>(m_cardH), 0, 1 };
        m_context->RSSetViewports(1, &vp);
        m_context->IASetInputLayout(nullptr);
        m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        m_context->VSSetShader(m_composeVs.Get(), nullptr, 0);
        m_context->PSSetShader(m_composePs.Get(), nullptr, 0);
        ID3D11ShaderResourceView* srv[3] = { m_photoSrv.Get(), m_buttonsSrv.Get(), m_animSrv.Get() };
        m_context->PSSetShaderResources(0, 3, srv);
        ID3D11SamplerState* smp = m_animSampler.Get();
        m_context->PSSetSamplers(0, 1, &smp);
        ID3D11Buffer* cbuf = m_composeCb.Get();
        m_context->PSSetConstantBuffers(0, 1, &cbuf);
        m_context->Draw(3, 0);
        ID3D11ShaderResourceView* none[3] = {};
        m_context->PSSetShaderResources(0, 3, none);
        m_context->OMSetRenderTargets(0, nullptr, nullptr);
        shown = m_cardOutTex.Get();
    }
    if (vr::VROverlay() && m_photo != vr::k_ulOverlayHandleInvalid) { // (handed over again: see DrawBurst)
        vr::Texture_t tex{ shown, vr::TextureType_DirectX, vr::ColorSpace_Auto };
        vr::VROverlay()->SetOverlayTexture(m_photo, &tex);
    }
}

std::vector<uint32_t> Camera::ReadCard()
{
    std::vector<uint32_t> out;
    if (!m_cardOutTex)
        return out;
    D3D11_TEXTURE2D_DESC td{};
    m_cardOutTex->GetDesc(&td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &staging)))
        return out;
    m_context->CopyResource(staging.Get(), m_cardOutTex.Get());
    D3D11_MAPPED_SUBRESOURCE map{};
    if (FAILED(m_context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map)))
        return out;
    out.resize(static_cast<size_t>(m_cardW) * m_cardH);
    for (int y = 0; y < m_cardH; ++y)
        memcpy(&out[static_cast<size_t>(y) * m_cardW], static_cast<const uint8_t*>(map.pData) + static_cast<size_t>(y) * map.RowPitch, m_cardW * 4);
    m_context->Unmap(staging.Get(), 0);
    return out;
}

// The photo with its Delete button on the top-right corner of the picture: a dark disc with a
// bin on it; pointed at, the disc goes coral; armed (pressed once), coral with a white ring.
void Camera::DrawCard(int state)
{
    if (m_card.empty() || !m_photoTex)
        return;
    if (state == m_buttonState) {
        if (m_develop != m_developDrawn)
            ComposeCard();
        return;
    }
    m_buttonState = state;
    // The buttons layer: cleared round its buttons (all it ever draws on), drawn, and just those
    // squares sent to the GPU.
    const float clearExt = m_buttonR * 1.08f * 1.55f + 6;
    const int bx0[3] = { static_cast<int>(m_buttonX - clearExt), static_cast<int>(m_keepX - clearExt), static_cast<int>(m_editX - clearExt) };
    const int by0[3] = { static_cast<int>(m_buttonY - clearExt), static_cast<int>(m_keepY - clearExt), static_cast<int>(m_editY - clearExt) };
    const int bsz = static_cast<int>(clearExt * 2) + 2;
    D3D11_BOX boxes[3];
    for (int i = 0; i < 3; ++i) {
        const int x0 = std::clamp(bx0[i], 0, m_cardW), y0 = std::clamp(by0[i], 0, m_cardH);
        const int x1 = std::clamp(bx0[i] + bsz, 0, m_cardW), y1 = std::clamp(by0[i] + bsz, 0, m_cardH);
        boxes[i] = { static_cast<UINT>(x0), static_cast<UINT>(y0), 0, static_cast<UINT>(x1), static_cast<UINT>(y1), 1 };
        for (int y = y0; y < y1; ++y)
            std::fill_n(&m_cardShown[static_cast<size_t>(y) * m_cardW + x0], x1 - x0, 0u);
    }
    const float R = m_buttonR, cx = m_buttonX, cy = m_buttonY;
    const bool hot = state & 1, armed = state & 2, keepHot = state & 4, editHot = state & 8;
    const float scale = armed ? 1.08f : 1.0f, Rd = R * scale;
    auto blend = [&](int x, int y, float r, float g, float b, float a) {
        if (x < 0 || y < 0 || x >= m_cardW || y >= m_cardH || a <= 0)
            return;
        uint32_t& c = m_cardShown[static_cast<size_t>(y) * m_cardW + x]; // (premultiplied)
        const float k = 1 - a;
        c = Pack((c & 0xff) * k + r * a, (c >> 8 & 0xff) * k + g * a, (c >> 16 & 0xff) * k + b * a, (c >> 24) / 255.0f * k + a);
    };
    // Under and around a button: a soft shadow below it and (lit) a glow ring; on it, a light rim
    // and a little gloss across its top. `d` is the distance from its middle, `py` how far below it.
    auto halo = [&](int x, int y, float px, float py, float d, float R0, bool lit, float gr, float gg, float gb) {
        const float ds = std::hypot(px, py - R0 * 0.14f); // (the shadow sits a little lower)
        const float sh = Clamp01(1 - (ds - R0 * 0.85f) / (R0 * 0.45f));
        if (d > R0 - 0.5f) {
            blend(x, y, 10, 4, 18, sh * sh * 0.34f);
            if (lit) {
                const float g = Clamp01(1 - (d - R0) / (R0 * 0.5f));
                blend(x, y, gr, gg, gb, g * g * 0.55f);
            }
        }
    };
    auto rim = [&](int x, int y, float d, float py, float R0, float sc) {
        const float ring = Clamp01(1.0f - std::fabs(d - (R0 - 1.6f * sc)) / (1.1f * sc));
        blend(x, y, 246, 243, 255, ring * 0.30f);
        const float gloss = Clamp01(-py / R0) * Clamp01(R0 - 2.5f * sc - d) * 0.14f;
        blend(x, y, 255, 255, 255, gloss);
    };
    // The bin, as distances (pixels) to its parts: lid bar, handle, body (with two slots).
    const float s = Rd / 22.0f; // drawn on a 44-px disc, scaled
    auto box = [](float px, float py, float x0, float y0, float x1, float y1) { // distance outside a box (<0 inside)
        const float dx = std::max(x0 - px, px - x1), dy = std::max(y0 - py, py - y1);
        return std::max(dx, dy);
    };
    const float ext = Rd * 1.55f + 4;
    const int x0 = static_cast<int>(cx - ext), x1 = static_cast<int>(cx + ext), y0 = static_cast<int>(cy - ext), y1 = static_cast<int>(cy + ext);
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x) {
            const float px = x + 0.5f - cx, py = y + 0.5f - cy, d = std::sqrt(px * px + py * py);
            halo(x, y, px, py, d, Rd, hot || armed, 255, 106, 77);
            const float disc = Clamp01(Rd - d + 0.5f);
            if (disc <= 0)
                continue;
            if (hot || armed)
                blend(x, y, 255, 106, 77, disc); // coral
            else
                blend(x, y, 18, 6, 11, disc * 0.84f); // ink
            rim(x, y, d, py, Rd, s);
            if (armed) { // a white ring just inside the edge
                const float ring = Clamp01(1.0f - std::fabs(d - (Rd - 3.5f * s)) / (1.2f * s));
                blend(x, y, 246, 243, 255, ring);
            }
            const float bx = px / s, by = py / s; // bin space (44 px disc, 0 at the middle)
            const float lid = box(bx, by, -9.5f, -9.0f, 9.5f, -6.5f), handle = box(bx, by, -3.5f, -11.5f, 3.5f, -9.0f);
            const float body = box(bx, by, -7.0f, -5.0f, 7.0f, 11.0f);
            const float slot1 = box(bx, by, -3.6f, -2.0f, -1.8f, 8.0f), slot2 = box(bx, by, 1.8f, -2.0f, 3.6f, 8.0f);
            const float shape = std::min({ lid, handle, std::max(body, -std::min(slot1, slot2)) });
            const float ink = Clamp01(0.5f - shape * s) * disc;
            const bool dark = (hot || armed);
            blend(x, y, dark ? 18.0f : 246.0f, dark ? 6.0f : 243.0f, dark ? 11.0f : 255.0f, ink);
        }
    // Keep: an ink disc with an acid-green check; pointed at, the disc goes acid green, the check ink.
    {
        const float kx = m_keepX, ky = m_keepY, ks = R / 22.0f;
        auto seg = [](float px, float py, float ax, float ay, float bx, float by) { // distance to a segment
            const float dx = bx - ax, dy = by - ay, l = std::max(1e-4f, dx * dx + dy * dy);
            const float h = Clamp01(((px - ax) * dx + (py - ay) * dy) / l);
            return std::hypot(px - ax - dx * h, py - ay - dy * h);
        };
        const float kext = R * 1.55f + 4;
        for (int y = static_cast<int>(ky - kext); y <= static_cast<int>(ky + kext); ++y)
            for (int x = static_cast<int>(kx - kext); x <= static_cast<int>(kx + kext); ++x) {
                const float px = x + 0.5f - kx, py = y + 0.5f - ky, d = std::sqrt(px * px + py * py);
                halo(x, y, px, py, d, R, keepHot, 166, 230, 0);
                const float disc = Clamp01(R - d + 0.5f);
                if (disc <= 0)
                    continue;
                if (keepHot)
                    blend(x, y, 166, 230, 0, disc);
                else
                    blend(x, y, 18, 6, 11, disc * 0.84f);
                rim(x, y, d, py, R, ks);
                const float bx = px / ks, by = py / ks;
                const float check = std::min(seg(bx, by, -9.0f, 0.5f, -3.0f, 7.0f), seg(bx, by, -3.0f, 7.0f, 9.5f, -7.0f)) - 2.6f;
                const float ink = Clamp01(0.5f - check * ks) * disc;
                if (keepHot)
                    blend(x, y, 18, 6, 11, ink);
                else
                    blend(x, y, 166, 230, 0, ink);
            }
    }
    // Edit: an ink disc with a pencil; pointed at, the disc goes periwinkle, the pencil ink.
    {
        const float tx = m_editX, ty = m_editY, ts = R / 22.0f, text = R * 1.55f + 4;
        for (int y = static_cast<int>(ty - text); y <= static_cast<int>(ty + text); ++y)
            for (int x = static_cast<int>(tx - text); x <= static_cast<int>(tx + text); ++x) {
                const float px = x + 0.5f - tx, py = y + 0.5f - ty, d = std::sqrt(px * px + py * py);
                halo(x, y, px, py, d, R, editHot, 138, 148, 255);
                const float disc = Clamp01(R - d + 0.5f);
                if (disc <= 0)
                    continue;
                if (editHot)
                    blend(x, y, 138, 148, 255, disc);
                else
                    blend(x, y, 18, 6, 11, disc * 0.84f);
                rim(x, y, d, py, R, ts);
                const float bx = px / ts, by = py / ts;
                // (along the pencil, from its tip at the bottom left up to its end, and across it)
                const float along = (bx - by) * 0.7071f, across = std::fabs(bx + by) * 0.7071f;
                const float tip = std::max(across - 4.2f * (along + 14.0f) / 7.5f, along + 6.0f) * 0.87f;
                const float wood = std::max({ across - 4.2f, -7.0f - along, along - 13.0f });
                const float gap = std::max(6.2f - along, along - 8.2f); // (the band before its end)
                const float ink = Clamp01(0.5f - std::min(tip, std::max(wood, -gap)) * ts) * disc;
                blend(x, y, editHot ? 18.0f : 246.0f, editHot ? 6.0f : 243.0f, editHot ? 11.0f : 255.0f, ink);
            }
    }
    if (m_buttonsTex)
        for (const D3D11_BOX& bx : boxes)
            if (bx.right > bx.left && bx.bottom > bx.top)
                m_context->UpdateSubresource(m_buttonsTex.Get(), 0, &bx, &m_cardShown[static_cast<size_t>(bx.top) * m_cardW + bx.left], m_cardW * 4, 0);
    ComposeCard();
}

// The photo card: pops out toward you, stays, then fades. Grabbed, it follows the hand; let go
// gently it stays there (and fades as before); thrown, it flies, spins and bursts.
void Camera::UpdatePhoto(const Input& in, double now, float dt)
{
    for (int h = 0; h < 2; ++h) { // the hands' recent positions (for how fast they let go)
        Sample& smp = m_trail[h][m_trailAt[h]];
        for (int i = 0; i < 3; ++i)
            smp.p[i] = in.hand[h].m[i][3];
        smp.t = now;
        m_trailAt[h] = (m_trailAt[h] + 1) % 12;
    }
    if (m_burstShown) {
        const float t = static_cast<float>(now - m_burstAt);
        if (t > kBurstTime) {
            vr::VROverlay()->HideOverlay(m_burst);
            m_burstShown = false;
        } else {
            FaceBurst(in.head);
            vr::VROverlay()->SetOverlayTransformAbsolute(m_burst, vr::TrackingUniverseStanding, &m_burstPose);
            vr::VROverlay()->SetOverlayAlpha(m_burst, Others());
            DrawBurst(t);
        }
    }
    if (!m_photoShown) {
        m_anim.reset(); // (a GIF's frames can be ~80 MB)
        m_animFrame.reset();
        if (!m_burstShown && m_photoTex) { // put away: its card's textures (~3 x 12 MB of GPU memory) and pixels go too
            m_photoTex.Reset(), m_buttonsTex.Reset(), m_cardOutTex.Reset();
            m_photoSrv.Reset(), m_buttonsSrv.Reset(), m_cardOutRtv.Reset();
            m_animTex.Reset(), m_animSrv.Reset();
            std::vector<uint32_t>().swap(m_card);
            std::vector<uint32_t>().swap(m_cardShown);
            std::vector<uint32_t>().swap(m_animPixels);
            m_buttonState = -1;
        }
        for (int h = 0; h < 2; ++h)
            m_gripReady[h] = in.grip[h] < 0.35f; // (the frame gesture's squeeze doesn't count as a fresh one)
        return;
    }
    const float t = static_cast<float>(now - m_photoAt);
    // Developing: redrawn on the GPU every frame until done.
    m_develop = Clamp01(static_cast<float>(now - m_developAt) / kDevelopTime);
    const bool moved = m_anim && ShowFrame(static_cast<int>((now - m_animAt) * 100.0));
    if (moved || m_develop != m_developDrawn)
        ComposeCard();
    if (m_keeping) { // Keep: shrinks, rises a little and fades (0.35 s)
        const float k = Clamp01(static_cast<float>(now - m_keepAt) / 0.35f), e = k * k;
        if (k >= 1) {
            vr::VROverlay()->HideOverlay(m_photo);
            m_photoShown = m_keeping = false;
            return;
        }
        vr::HmdMatrix34_t pose = m_photoPose;
        pose.m[1][3] += 0.08f * e;
        vr::VROverlay()->SetOverlayWidthInMeters(m_photo, m_photoW * (1.0f - 0.65f * e));
        vr::VROverlay()->SetOverlayTransformAbsolute(m_photo, vr::TrackingUniverseStanding, &pose);
        vr::VROverlay()->SetOverlayAlpha(m_photo, (1.0f - k) * Others());
        return;
    }
    if (m_flying) { // in the air: falls, spins, then bursts
        const float g = 9.8f;
        m_vel[1] -= g * dt;
        const float was[3] = { m_photoPose.m[0][3], m_photoPose.m[1][3], m_photoPose.m[2][3] };
        for (int i = 0; i < 3; ++i)
            m_photoPose.m[i][3] += m_vel[i] * dt;
        const float floorY = 0.0f; // (standing universe: the floor)
        if (m_photoPose.m[1][3] <= floorY && m_vel[1] < 0) { // landed: burst exactly where it touched
            const float drop = was[1] - m_photoPose.m[1][3];
            const float f = drop > 1e-5f ? std::clamp((was[1] - floorY) / drop, 0.0f, 1.0f) : 1.0f;
            for (int i = 0; i < 3; ++i)
                m_photoPose.m[i][3] = was[i] + (m_photoPose.m[i][3] - was[i]) * f;
            m_photoPose.m[1][3] = floorY;
            m_impact = true;
            StartBurst(in, now);
            return;
        }
        const float len = std::sqrt(m_spin[0] * m_spin[0] + m_spin[1] * m_spin[1] + m_spin[2] * m_spin[2]);
        if (len > 1e-3f) {
            const float ax[3] = { m_spin[0] / len, m_spin[1] / len, m_spin[2] / len };
            vr::HmdMatrix34_t at = m_photoPose;
            at.m[0][3] = at.m[1][3] = at.m[2][3] = 0;
            vr::HmdMatrix34_t turned = Mul(Turn(ax, len * dt), at);
            for (int i = 0; i < 3; ++i)
                turned.m[i][3] = m_photoPose.m[i][3];
            m_photoPose = turned;
        }
        vr::VROverlay()->SetOverlayTransformAbsolute(m_photo, vr::TrackingUniverseStanding, &m_photoPose);
        if (now - m_flyStart > kFlyTime) {
            m_impact = false;
            StartBurst(in, now);
        }
        return;
    }
    if (t > m_photoTime && m_holder < 0 && !m_placed) { // (never grabbed: it fades; once grabbed it stays until put away)
        vr::VROverlay()->HideOverlay(m_photo);
        m_photoShown = false;
        return;
    }
    if (t < 0.2f) // (the flash first)
        return;
    if (!m_placed && m_holder < 0) { // popping out toward you
        const float s = Clamp01((t - 0.2f) / 0.35f), ease = 1 - (1 - s) * (1 - s) * (1 - s);
        const float margin = 0.035f * 2;
        m_photoPose = CenterPose(m_photoHead, m_photoRect, 0.08f * ease, -0.06f * ease);
        m_photoW = (m_photoRect.x1 - m_photoRect.x0) * m_photoRect.depth * (1.0f + margin);
        m_photoH = m_cardW > 0 ? m_photoW * m_cardH / m_cardW : m_photoW;
        PlaceOn(m_photo, m_photoHead, m_photoRect, 0.08f * ease, -0.06f * ease, margin);
    }

    // Each laser on the photo: where (the photo's own metres, x right, y up), and so where on its
    // picture (card pixels). Shows the pointer dot.
    bool hit[2] = {};
    float hx[2] = {}, hy[2] = {};
    if (t >= 0.5f && m_cardW > 0) {
        const vr::HmdMatrix34_t L = Inverse(m_photoPose);
        for (int h = 0; h < 2; ++h) {
            if (!in.laserOk[h] || m_triggerHeld[h] || m_others < 0.5f) // (its trigger is still the recording's)
                continue;
            const vr::HmdMatrix34_t& T = in.laser[h];
            float o[3], d[3]; // the ray in the photo's own coordinates
            for (int r = 0; r < 3; ++r) {
                o[r] = L.m[r][0] * T.m[0][3] + L.m[r][1] * T.m[1][3] + L.m[r][2] * T.m[2][3] + L.m[r][3];
                d[r] = -(L.m[r][0] * T.m[0][2] + L.m[r][1] * T.m[1][2] + L.m[r][2] * T.m[2][2]);
            }
            if (!(o[2] > -0.03f && d[2] < -0.05f))
                continue;
            const float k = -o[2] / d[2];
            hx[h] = o[0] + d[0] * k, hy[h] = o[1] + d[1] * k;
            hit[h] = std::fabs(hx[h]) < m_photoW * 0.5f && std::fabs(hy[h]) < m_photoH * 0.5f;
            if (hit[h]) {
                const vr::HmdMatrix34_t at = { { { 1, 0, 0, hx[h] }, { 0, 1, 0, hy[h] }, { 0, 0, 1, 0.004f } } };
                m_dotPose[h] = Mul(m_photoPose, at);
                m_dotWanted[h] = true;
            }
        }
    }

    // Grab: a squeeze of a grip (started from a let-go grip, however fast) with the controller at
    // the photo (within 12 cm of its edges, 18 cm of its face) or its laser on it. The free hand
    // can take it from the one holding it (swapping hands).
    for (int h = 0; h < 2; ++h) {
        if (in.grip[h] < 0.35f)
            m_gripReady[h] = true;
        if (h == m_holder || !in.valid[h] || !m_gripReady[h] || in.grip[h] <= 0.6f)
            continue;
        m_gripReady[h] = false; // (one try per squeeze)
        const vr::HmdMatrix34_t local = Mul(Inverse(m_photoPose), in.hand[h]);
        const float x = local.m[0][3], y = local.m[1][3], z = local.m[2][3];
        const bool reach = std::fabs(x) < m_photoW * 0.5f + 0.12f && std::fabs(y) < m_photoH * 0.5f + 0.12f && std::fabs(z) < 0.18f;
        if (reach || hit[h]) {
            const bool swap = m_holder >= 0;
            m_holder = h;
            m_grabOffset = Mul(Inverse(in.hand[h]), m_photoPose); // (where it is now: no jump)
            m_placed = true;
            Buzz(h);
            Log("photo: %s (%s hand)", swap ? "taken over by the other hand" : "grabbed", h ? "right" : "left");
            break;
        }
    }
    // The buttons: either hand's laser on one, trigger pulled. Keep puts it away at once; Delete
    // takes two pulls (within 4 s).
    // A pull is a squeeze past 60% from a trigger let go below 30% (however slowly it's squeezed),
    // and it counts for a button the laser was on up to 0.25 s ago (pulling the trigger nudges
    // the controller off it).
    bool pointed = false, keepPointed = false, editPointed = false;
    m_dotHot[0] = m_dotHot[1] = false;
    for (int h = 0; h < 2; ++h) {
        if (m_triggerHeld[h]) {
            m_hoverButton[h] = 0;
            continue;
        }
        if (in.trigger[h] < 0.3f)
            m_triggerReady[h] = true;
        const bool pulled = m_triggerReady[h] && in.trigger[h] > 0.6f;
        if (pulled)
            m_triggerReady[h] = false;
        int on = 0; // 1 Delete, 2 Keep, 3 the pencil
        if (hit[h]) {
            const float u = (hx[h] / m_photoW + 0.5f) * m_cardW, v = (0.5f - hy[h] / m_photoH) * m_cardH;
            const float reach = m_buttonR * 1.75f;
            const float dk = std::hypot(u - m_keepX, v - m_keepY), dd = std::hypot(u - m_buttonX, v - m_buttonY), dc = std::hypot(u - m_editX, v - m_editY);
            if (dd <= reach && dd <= dk && dd <= dc)
                on = 1;
            else if (dk <= reach && dk <= dc)
                on = 2;
            else if (dc <= reach)
                on = 3;
        }
        if (on) {
            m_hoverButton[h] = on;
            m_hoverAt[h] = now;
        } else if (now - m_hoverAt[h] < 0.25 && m_hoverButton[h]) {
            on = m_hoverButton[h]; // (just slipped off it)
        } else {
            m_hoverButton[h] = 0;
        }
        if (!on)
            continue;
        const bool onKeep = on == 2;
        (onKeep ? keepPointed : on == 3 ? editPointed : pointed) = true;
        m_dotHot[h] = hit[h];
        Hold(h, 2); // (games don't get this trigger while it's on a button)
        if (!pulled)
            continue;
        m_hoverButton[h] = 0;
        Buzz(h);
        if (onKeep || on == 3) { // (the pencil: put away too, the photo card takes over)
            Log("photo: %s", onKeep ? "Keep pressed (put away)" : "Edit pressed");
            if (!onKeep)
                m_toEdit = m_saved;
            m_holder = -1;
            m_keeping = true;
            m_keepAt = now;
            m_deleteArmedUntil = 0;
            DrawCard(0);
            return;
        }
        if (now < m_deleteArmedUntil) {
            Log("photo: Delete pressed");
            DeleteSaved();
            m_holder = -1;
            m_vel[0] = m_vel[1] = m_vel[2] = 0;
            StartBurst(in, now);
            return;
        }
        m_deleteArmedUntil = now + 4.0;
    }
    const bool armed = now < m_deleteArmedUntil;
    if (pointed || keepPointed || editPointed || armed)
        m_photoAt = std::max(m_photoAt, now - 0.6);
    DrawCard((armed ? 2 : 0) + (pointed ? 1 : 0) + (keepPointed ? 4 : 0) + (editPointed ? 8 : 0));

    if (m_holder >= 0) {
        const int h = m_holder;
        Hold(h, 4); // (games don't get this grip while it holds the photo)
        m_photoAt = now - 0.6; // (no fading while held: let go, it has its time again)
        if (in.valid[h] && in.grip[h] > 0.35f) {
            m_photoPose = Mul(in.hand[h], m_grabOffset);
        } else { // let go: how fast was the hand going (over the last ~80 ms)?
            m_holder = -1;
            const Sample& last = m_trail[h][(m_trailAt[h] + 11) % 12];
            const Sample* old = &last;
            for (int k = 2; k <= 12; ++k) {
                const Sample& c = m_trail[h][(m_trailAt[h] + 12 - k) % 12];
                if (c.t <= 0 || last.t - c.t > 0.09)
                    break;
                old = &c;
            }
            const float span = static_cast<float>(last.t - old->t);
            float v[3] = {};
            if (span > 0.02f)
                for (int i = 0; i < 3; ++i)
                    v[i] = (last.p[i] - old->p[i]) / span;
            const float speed = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
            if (speed > kThrowSpeed) {
                m_flying = true;
                m_flyStart = now;
                for (int i = 0; i < 3; ++i)
                    m_vel[i] = v[i] * 1.6f;
                // Tumbles end over end (about the axis across the throw), faster for a harder throw.
                const float up[3] = { 0, 1, 0 };
                float ax[3] = { v[1] * up[2] - v[2] * up[1], v[2] * up[0] - v[0] * up[2], v[0] * up[1] - v[1] * up[0] };
                const float al = std::sqrt(ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2]);
                const float rate = std::min(18.0f, 5.0f + speed * 3.0f);
                for (int i = 0; i < 3; ++i)
                    m_spin[i] = al > 1e-3f ? ax[i] / al * rate : (i == 0 ? rate : 0.0f);
                Log("photo: thrown at %.1f m/s (put away)", speed);
            }
        }
        vr::VROverlay()->SetOverlayTransformAbsolute(m_photo, vr::TrackingUniverseStanding, &m_photoPose);
    }
    vr::VROverlay()->SetOverlayAlpha(m_photo, (m_placed || t < m_photoTime - 0.7f ? 1.0f : (m_photoTime - t) / 0.7f) * Others());
    vr::VROverlay()->ShowOverlay(m_photo);
}

// The Delete button: that picture goes to the Recycle Bin (now, or as soon as it's saved).
void Camera::DeleteSaved()
{
    m_message = "deleted";
    if (!m_saved)
        return;
    std::lock_guard<std::mutex> g(m_saved->lock);
    if (!m_saved->done) {
        m_saved->discard = true;
        return;
    }
    if (!m_saved->file.empty())
        Log("photo: deleted, %s", RecycleFile(m_saved->file) ? "in the Recycle Bin" : "couldn't move it to the Recycle Bin");
    m_saved->file.clear();
}

// The pointer dot's two looks (64 px): a faint disc with a ring and a white middle, pink; on a
// button periwinkle with a bigger middle (like the cards' pointer).
void Camera::MakeDots()
{
    if (!m_device)
        return;
    const int S = 64;
    for (int k = 0; k < 2; ++k) {
        std::vector<uint32_t> px(static_cast<size_t>(S) * S, 0);
        const float cr = k ? 143.0f : 255.0f, cg = k ? 155.0f : 61.0f, cb = k ? 255.0f : 127.0f;
        const float R = 26.0f, line = 3.5f, mid = k ? 9.0f : 6.5f;
        for (int y = 0; y < S; ++y)
            for (int x = 0; x < S; ++x) {
                const float d = std::hypot(x + 0.5f - S * 0.5f, y + 0.5f - S * 0.5f);
                const float disc = Clamp01(R - d + 0.5f) * 0.22f, ring = Clamp01(line * 0.5f - std::fabs(d - R) + 0.5f) * 0.9f;
                const float m = Clamp01(mid - d + 0.5f);
                float a = std::max(disc, ring), r = cr, g = cg, b = cb;
                if (m > 0) { // the middle: white (or the color on a button)
                    const float mr = k ? cr : 246, mg = k ? cg : 243, mb = k ? cb : 255;
                    r = r * (1 - m) + mr * m, g = g * (1 - m) + mg * m, b = b * (1 - m) + mb * m;
                    a = std::max(a, m);
                }
                px[static_cast<size_t>(y) * S + x] = Pack(r, g, b, a);
            }
        D3D11_TEXTURE2D_DESC td{};
        td.Width = td.Height = S;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA init{ px.data(), static_cast<UINT>(S * 4), 0 };
        m_device->CreateTexture2D(&td, &init, &m_dotTex[k]);
    }
}

void Camera::ShowDots()
{
    if (!vr::VROverlay())
        return;
    for (int h = 0; h < 2; ++h) {
        if (m_dot[h] == vr::k_ulOverlayHandleInvalid)
            continue;
        if (!m_dotWanted[h] || !m_photoShown || m_flying || m_keeping) {
            if (m_dotShown[h])
                vr::VROverlay()->HideOverlay(m_dot[h]);
            m_dotShown[h] = false;
            continue;
        }
        const int look = m_dotHot[h] ? 1 : 0;
        if (look != m_dotLook[h] && m_dotTex[look]) {
            vr::Texture_t tex{ m_dotTex[look].Get(), vr::TextureType_DirectX, vr::ColorSpace_Auto };
            vr::VROverlay()->SetOverlayTexture(m_dot[h], &tex);
            m_dotLook[h] = look;
        }
        vr::VROverlay()->SetOverlayTransformAbsolute(m_dot[h], vr::TrackingUniverseStanding, &m_dotPose[h]);
        if (!m_dotShown[h])
            vr::VROverlay()->ShowOverlay(m_dot[h]);
        m_dotShown[h] = true;
    }
}

// The burst: the photo breaks into pieces that fly apart tumbling, with a flash and sparks, on an
// overlay facing you where it was.
void Camera::StartBurst(const Input& in, double now)
{
    m_flying = false;
    m_photoShown = false;
    if (vr::VROverlay())
        vr::VROverlay()->HideOverlay(m_photo);
    if ((m_burst == vr::k_ulOverlayHandleInvalid && vr::VROverlay()) || !m_burstTex)
        return;
    // Facing the head, upright.
    const float p[3] = { m_photoPose.m[0][3], m_photoPose.m[1][3], m_photoPose.m[2][3] };
    m_burstPose.m[0][3] = p[0], m_burstPose.m[1][3] = p[1], m_burstPose.m[2][3] = p[2];
    FaceBurst(in.head);
    const float x[3] = { m_burstPose.m[0][0], m_burstPose.m[1][0], m_burstPose.m[2][0] };
    const float y[3] = { m_burstPose.m[0][1], m_burstPose.m[1][1], m_burstPose.m[2][1] };
    m_burstSize = std::clamp(m_photoW * 6.5f * kBurstScale, 0.9f, 2.2f);
    m_burstAt = now;
    // Its pieces: the photo cut into a grid, each flying out from the middle (and a little on
    // along the throw), some toward you and some away, tumbling over in 3D.
    if (m_impact) // (hit the floor: it stops there, the pieces kick up off it)
        m_vel[1] = 0;
    const float vx = m_vel[0] * x[0] + m_vel[1] * x[1] + m_vel[2] * x[2], vy = m_vel[0] * y[0] + m_vel[1] * y[1] + m_vel[2] * y[2];
    uint32_t seed = static_cast<uint32_t>(now * 1000.0);
    const int cols = 7, rows = std::clamp(static_cast<int>(7.0f * m_photoH / std::max(0.01f, m_photoW) + 0.5f), 4, 10);
    const float pw = m_photoW / cols, ph = m_photoH / rows;
    m_pieces.clear();
    for (int r = 0; r < rows; ++r)
        for (int c = 0; c < cols; ++c) {
            Piece pc;
            pc.x = (c + 0.5f) * pw - m_photoW * 0.5f;
            pc.y = m_photoH * 0.5f - (r + 0.5f) * ph;
            const float d = std::max(0.02f, std::sqrt(pc.x * pc.x + pc.y * pc.y));
            const float out = 0.45f + 0.55f * (0.5f + 0.5f * Noise(seed));
            pc.vx = (pc.x / d * out + Noise(seed) * 0.2f + vx * 0.1f) * kBurstScale;
            pc.vy = (m_impact ? std::abs(pc.y) / d * out * 0.8f + 0.9f + Noise(seed) * 0.3f
                              : pc.y / d * out + Noise(seed) * 0.2f + vy * 0.1f + 0.35f) * kBurstScale;
            pc.z = 0;
            pc.vz = (0.25f + 0.75f * Noise(seed)) * kBurstScale * 1.2f; // (more toward you than away)
            pc.angle = Noise(seed) * 0.25f;
            pc.spin = (Noise(seed) < 0 ? -1.0f : 1.0f) * (5.0f + 7.0f * (0.5f + 0.5f * Noise(seed)));
            // A tumbling axis: mostly in the plane (so it flips over and shows its back), some twist.
            float ax[3] = { Noise(seed), Noise(seed), Noise(seed) * 0.5f };
            const float al = std::max(1e-3f, std::sqrt(ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2]));
            for (int i = 0; i < 3; ++i)
                pc.axis[i] = ax[i] / al;
            pc.u0 = c * m_cardW / cols, pc.u1 = (c + 1) * m_cardW / cols;
            pc.v0 = r * m_cardH / rows, pc.v1 = (r + 1) * m_cardH / rows;
            m_pieces.push_back(pc);
        }
    m_sparks.clear();
    // The starburst: a coral one with a pale blue one inside, each spike its own length and width.
    m_starSeed = seed;
    m_starBoil = -1;
    m_stars[0].r = 255, m_stars[0].g = 106, m_stars[0].b = 77;  // coral
    m_stars[1].r = 196, m_stars[1].g = 222, m_stars[1].b = 240; // pale blue
    m_stars[2].r = 166, m_stars[2].g = 230, m_stars[2].b = 0;   // acid green
    m_starSize = m_burstSize * 0.31f;
    m_stars[1].scale.clear(); // (fresh spikes for every burst)
    m_stars[2].scale.clear();
    MakeStar(m_stars[0], 15 + static_cast<int>((0.5f + 0.5f * Noise(seed)) * 5), seed, 0.0f);
    MakeStar(m_stars[1], 0, seed, 0.0f);
    MakeStar(m_stars[2], 0, seed, 0.0f);
    // Bright sparks (little diamonds) and speed lines shooting out past the star.
    const uint32_t sparkColors[4] = { Pack(255, 255, 255, 1), Pack(166, 230, 0, 1), Pack(255, 61, 127, 1), Pack(255, 214, 90, 1) };
    for (int i = 0; i < 60; ++i) {
        Spark sp;
        const float a = 6.2831853f * (0.5f + 0.5f * Noise(seed)), v = m_starSize * (1.6f + 2.6f * (0.5f + 0.5f * Noise(seed)));
        sp.x = sp.y = 0;
        sp.vx = std::cos(a) * v, sp.vy = std::sin(a) * v;
        sp.life = 0.3f + 0.4f * (0.5f + 0.5f * Noise(seed));
        sp.size = (5.0f + 6.0f * (0.5f + 0.5f * Noise(seed))) * kBurstPx;
        sp.color = sparkColors[i % 4];
        m_sparks.push_back(sp);
    }
    m_rays.clear();
    for (int i = 0; i < 18; ++i) {
        Ray ry;
        ry.angle = 6.2831853f * (i + 0.5f * Noise(seed)) / 18.0f;
        ry.speed = m_starSize * (2.4f + 1.6f * (0.5f + 0.5f * Noise(seed)));
        ry.length = m_starSize * (0.35f + 0.45f * (0.5f + 0.5f * Noise(seed)));
        ry.width = (2.5f + 3.5f * (0.5f + 0.5f * Noise(seed))) * kBurstPx;
        ry.color = i % 3 == 0 ? Pack(255, 214, 90, 1) : Pack(255, 255, 255, 1);
        m_rays.push_back(ry);
    }
    if (m_set.sound) {
        // Quieter the farther from your head it bursts: full volume within 1.2 m, about half at
        // 2.4 m, never below a quarter.
        const float dist = std::sqrt((p[0] - in.head.m[0][3]) * (p[0] - in.head.m[0][3]) + (p[1] - in.head.m[1][3]) * (p[1] - in.head.m[1][3]) +
                                     (p[2] - in.head.m[2][3]) * (p[2] - in.head.m[2][3]));
        PlayBurst(std::clamp(1.2f / std::max(0.01f, dist), 0.25f, 1.0f));
    }
    Buzz(0);
    Buzz(1);
    DrawBurst(0.0f);
    if (vr::VROverlay()) {
        vr::Texture_t tex{ m_burstTex.Get(), vr::TextureType_DirectX, vr::ColorSpace_Auto };
        vr::VROverlay()->SetOverlayTexture(m_burst, &tex);
        vr::VROverlay()->SetOverlayWidthInMeters(m_burst, m_burstSize);
        vr::VROverlay()->SetOverlayTransformAbsolute(m_burst, vr::TrackingUniverseStanding, &m_burstPose);
        vr::VROverlay()->SetOverlaySortOrder(m_burst, 2);
        vr::VROverlay()->ShowOverlay(m_burst);
    }
    m_burstShown = true;
}

// The burst faces the head, upright (it's drawn flat, so turning with the head keeps it from
// showing that); its pieces are drawn in perspective from the head's distance.
void Camera::FaceBurst(const vr::HmdMatrix34_t& head)
{
    const float p[3] = { m_burstPose.m[0][3], m_burstPose.m[1][3], m_burstPose.m[2][3] };
    float z[3] = { head.m[0][3] - p[0], head.m[1][3] - p[1], head.m[2][3] - p[2] };
    float zl = std::sqrt(z[0] * z[0] + z[1] * z[1] + z[2] * z[2]);
    if (zl < 1e-3f)
        z[0] = 0, z[1] = 0, z[2] = 1, zl = 1;
    m_burstDist = std::max(0.4f, zl);
    for (float& c : z)
        c /= zl;
    float x[3] = { z[2], 0, -z[0] }; // up x z
    const float xl = std::max(1e-3f, std::sqrt(x[0] * x[0] + x[2] * x[2]));
    x[0] /= xl, x[2] /= xl;
    const float y[3] = { z[1] * x[2] - z[2] * x[1], z[2] * x[0] - z[0] * x[2], z[0] * x[1] - z[1] * x[0] };
    m_burstPose = { { { x[0], y[0], z[0], p[0] }, { x[1], y[1], z[1], p[1] }, { x[2], y[2], z[2], p[2] } } };
}

// A starburst outline: spikes round the circle at uneven angles, each tip its own length (some
// long, some stubby) and each notch between them its own depth; then its radius for every angle.
// `wobble` > 0 nudges the existing spikes a little instead (the hand-drawn "boil").
void Camera::MakeStar(Star& st, int spikes, uint32_t& seed, float wobble)
{
    auto rnd = [&] { return 0.5f + 0.5f * Noise(seed); }; // 0..1
    const int layer = static_cast<int>(&st - m_stars);
    if (layer > 0) { // an inner layer: the one around it, pulled in along each spike by its own amount
        const Star& out = m_stars[layer - 1];
        if (st.scale.size() != out.rad.size()) {
            st.scale.clear();
            for (size_t i = 0; i < out.rad.size(); ++i) // (tips at even places, notches at odd)
                st.scale.push_back(i % 2 == 0 ? (layer == 1 ? 0.52f + 0.2f * rnd() : 0.42f + 0.18f * rnd()) : (layer == 1 ? 0.7f : 0.6f));
        } else if (wobble > 0) {
            for (size_t i = 0; i < st.scale.size(); i += 2)
                st.scale[i] = std::clamp(st.scale[i] * (1.0f + (rnd() - 0.5f) * wobble), 0.35f, 0.8f);
        }
        st.ang = out.ang;
        st.rad.resize(out.rad.size());
        for (size_t i = 0; i < out.rad.size(); ++i)
            st.rad[i] = out.rad[i] * st.scale[i];
        StarTable(st);
        return;
    }
    if (wobble <= 0 || st.ang.empty()) {
        st.ang.clear();
        st.rad.clear();
        const float step = 6.2831853f / spikes, start = rnd() * step;
        for (int i = 0; i < spikes; ++i) {
            const float tipAt = start + i * step + (rnd() - 0.5f) * step * 0.5f;
            const float len = rnd() < 0.3f ? 0.45f + 0.2f * rnd() : 0.72f + 0.28f * rnd(); // a few short ones
            st.ang.push_back(tipAt);
            st.rad.push_back(len);
            st.ang.push_back(tipAt + step * (0.35f + 0.3f * rnd())); // the notch after it
            st.rad.push_back(0.24f + 0.16f * rnd());
        }
    } else {
        for (size_t i = 0; i < st.rad.size(); ++i)
            st.rad[i] = std::clamp(st.rad[i] * (1.0f + (rnd() - 0.5f) * wobble), 0.15f, 1.0f);
    }
    StarTable(st);
}

// Radius per angle: along each straight edge between neighbouring points.
void Camera::StarTable(Star& st)
{
    st.table.assign(kStarBins, 0.0f);
    const size_t n = st.ang.size();
    for (size_t i = 0; i < n; ++i) {
        const float a0 = st.ang[i], a1 = st.ang[(i + 1) % n] + (i + 1 == n ? 6.2831853f : 0.0f);
        const float x0 = std::cos(a0) * st.rad[i], y0 = std::sin(a0) * st.rad[i];
        const float x1 = std::cos(a1) * st.rad[(i + 1) % n], y1 = std::sin(a1) * st.rad[(i + 1) % n];
        const int b0 = static_cast<int>(std::floor(a0 / 6.2831853f * kStarBins)), b1 = static_cast<int>(std::ceil(a1 / 6.2831853f * kStarBins));
        for (int b = b0; b <= b1; ++b) {
            const float a = (b + 0.5f) / kStarBins * 6.2831853f, dx = std::cos(a), dy = std::sin(a);
            // where the ray at angle a crosses the edge (x0,y0)-(x1,y1)
            const float ex = x1 - x0, ey = y1 - y0, den = dx * ey - dy * ex;
            if (std::fabs(den) < 1e-6f)
                continue;
            const float r = (x0 * ey - y0 * ex) / den;
            const float u = std::fabs(ex) > std::fabs(ey) ? (dx * r - x0) / ex : (dy * r - y0) / ey;
            if (u < -0.01f || u > 1.01f || r <= 0)
                continue;
            st.table[((b % kStarBins) + kStarBins) % kStarBins] = r;
        }
    }
}

void Camera::DrawBurst(float t)
{
    const int N = kBurstSize;
    const float ppm = N / m_burstSize, half = N * 0.5f;
    std::fill(m_burstAcc.begin(), m_burstAcc.end(), 0.0f);
    auto over = [&](int px, int py, float r, float g, float b, float a) { // premultiplied "over"
        if (px < 0 || py < 0 || px >= N || py >= N || a <= 0)
            return;
        float* d = &m_burstAcc[(static_cast<size_t>(py) * N + px) * 4];
        const float k = 1 - a;
        d[0] = r * a + d[0] * k, d[1] = g * a + d[1] * k, d[2] = b * a + d[2] * k, d[3] = a + d[3] * k;
    };
    const float fade = t < kBurstTime * 0.55f ? 1.0f : Clamp01((kBurstTime - t) / (kBurstTime * 0.45f));
    // The starburst: pops out past full size and settles (0.12 s), holds, then shrinks away; its
    // spikes shift a little 12 times a second like a hand-drawn cartoon.
    const int boil = static_cast<int>(t * 12.0f);
    if (boil != m_starBoil) {
        if (m_starBoil >= 0) {
            MakeStar(m_stars[0], 0, m_starSeed, 0.14f);
            MakeStar(m_stars[1], 0, m_starSeed, 0.14f);
            MakeStar(m_stars[2], 0, m_starSeed, 0.14f);
        }
        m_starBoil = boil;
    }
    float pop;
    if (t < 0.06f)
        pop = 1.3f * (1 - (1 - t / 0.06f) * (1 - t / 0.06f));
    else if (t < 0.14f)
        pop = 1.3f - 0.3f * (t - 0.06f) / 0.08f;
    else if (t < kBurstTime * 0.5f)
        pop = 1.0f;
    else
        pop = 1.0f - Clamp01((t - kBurstTime * 0.5f) / (kBurstTime * 0.45f));
    const float px0 = half; // (the middle, in pixels)
    // A white shockwave ring racing out and thinning (first 0.3 s).
    if (t < 0.3f) {
        const float s = t / 0.3f, rad = m_starSize * ppm * (0.5f + 0.98f * (1 - (1 - s) * (1 - s))), th = (14.0f * (1 - s) + 2.0f) * kBurstPx;
        const int r0 = std::min(static_cast<int>(rad + th) + 2, static_cast<int>(half));
        for (int j = -r0; j < r0; ++j)
            for (int i = -r0; i < r0; ++i) {
                const float d = std::sqrt((i + 0.5f) * (i + 0.5f) + (j + 0.5f) * (j + 0.5f));
                const float a = Clamp01(th * 0.5f - std::fabs(d - rad) + 0.5f) * (1 - s);
                if (a > 0)
                    over(static_cast<int>(px0) + i, static_cast<int>(px0) + j, 255, 255, 255, a);
            }
    }
    // Speed lines: thin streaks shooting out past the star (first 0.35 s).
    for (const Ray& ry : m_rays) {
        const float s = t / 0.35f;
        if (s >= 1)
            continue;
        const float r1 = (m_starSize * 0.7f + ry.speed * t) * ppm, r0 = std::max(m_starSize * 0.5f * ppm, r1 - ry.length * ppm * (1 - 0.5f * s));
        const float ca = std::cos(ry.angle), sa = std::sin(ry.angle);
        const float cr = static_cast<float>(ry.color & 0xff), cg = static_cast<float>(ry.color >> 8 & 0xff), cb = static_cast<float>(ry.color >> 16 & 0xff);
        for (float r = r0; r < r1; r += 0.7f) {
            const float k = (r - r0) / std::max(1.0f, r1 - r0); // thin at the back, full at the front
            const float w = ry.width * (0.3f + 0.7f * k) * 0.5f;
            const float x = px0 + ca * r, y = px0 - sa * r;
            for (int j = static_cast<int>(-w - 1); j <= static_cast<int>(w + 1); ++j)
                for (int i = static_cast<int>(-w - 1); i <= static_cast<int>(w + 1); ++i) {
                    const float a = Clamp01(w - std::hypot(static_cast<float>(i), static_cast<float>(j)) + 0.5f) * (1 - s);
                    if (a > 0)
                        over(static_cast<int>(x) + i, static_cast<int>(y) + j, cr, cg, cb, a * 0.6f);
                }
        }
    }
    const bool impact = t < 0.05f; // the first frames: the whole star flashes white
    for (const Star& st : m_stars) {
        if (st.table.empty() || pop <= 0.01f)
            continue;
        const float R = m_starSize * pop * ppm; // pixels (inner layers' radii are already smaller)
        const int r0 = std::min(static_cast<int>(R) + 2, static_cast<int>(half));
        for (int j = -r0; j < r0; ++j)
            for (int i = -r0; i < r0; ++i) {
                const float x = i + 0.5f, y = -(j + 0.5f), d = std::sqrt(x * x + y * y);
                if (d > R + 1)
                    continue;
                float a = std::atan2(y, x);
                if (a < 0)
                    a += 6.2831853f;
                const float edge = st.table[std::min(kStarBins - 1, static_cast<int>(a / 6.2831853f * kStarBins))] * R;
                const float cover = Clamp01(edge - d + 0.5f);
                if (cover > 0) {
                    if (impact)
                        over(static_cast<int>(half) + i, static_cast<int>(half) + j, 255, 255, 255, cover);
                    else
                        over(static_cast<int>(half) + i, static_cast<int>(half) + j, st.r, st.g, st.b, cover);
                }
            }
    }
    // The pieces: each a little card of the photo tumbling over in 3D, flying out (toward you or
    // away) and falling; drawn in perspective from the head (nearer = bigger), lit from above
    // (darker as it turns away, a glint as it faces the light), its light back showing when it
    // flips; farthest first.
    {
        const float D = m_burstDist;
        float L[3] = { -0.35f, 0.75f, 0.55f };
        const float ll = std::sqrt(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]);
        for (float& c : L)
            c /= ll;
        std::vector<int> order(m_pieces.size());
        for (size_t i = 0; i < order.size(); ++i)
            order[i] = static_cast<int>(i);
        auto zAt = [&](const Piece& pc) { return std::min(pc.z + pc.vz * t, D * 0.45f); };
        std::sort(order.begin(), order.end(), [&](int a, int b) { return zAt(m_pieces[a]) < zAt(m_pieces[b]); });
        const float shrink = 1.0f - 0.35f * Clamp01(t / kBurstTime);
        for (int idx : order) {
            const Piece& pc = m_pieces[idx];
            const float C[3] = { pc.x + pc.vx * t, pc.y + pc.vy * t - 1.6f * kBurstScale * t * t, zAt(pc) };
            // Its sides: x and y turned by `ang` about `axis` (Rodrigues).
            const float ang = pc.angle + pc.spin * t, ca = std::cos(ang), sa = std::sin(ang);
            auto turn = [&](const float v[3], float o[3]) {
                const float* k = pc.axis;
                const float kv = k[0] * v[0] + k[1] * v[1] + k[2] * v[2];
                const float kx[3] = { k[1] * v[2] - k[2] * v[1], k[2] * v[0] - k[0] * v[2], k[0] * v[1] - k[1] * v[0] };
                for (int i = 0; i < 3; ++i)
                    o[i] = v[i] * ca + kx[i] * sa + k[i] * kv * (1 - ca);
            };
            const float ex[3] = { 1, 0, 0 }, ey[3] = { 0, 1, 0 };
            float U[3], V[3];
            turn(ex, U);
            turn(ey, V);
            float nrm[3] = { U[1] * V[2] - U[2] * V[1], U[2] * V[0] - U[0] * V[2], U[0] * V[1] - U[1] * V[0] };
            const float hw = (pc.u1 - pc.u0) / static_cast<float>(m_cardW) * m_photoW * 0.5f * shrink;
            const float hh = (pc.v1 - pc.v0) / static_cast<float>(m_cardH) * m_photoH * 0.5f * shrink;
            // Which side faces the head, and how it's lit.
            const float toEye[3] = { -C[0], -C[1], D - C[2] };
            const bool back = nrm[0] * toEye[0] + nrm[1] * toEye[1] + nrm[2] * toEye[2] < 0;
            if (back)
                for (float& c : nrm)
                    c = -c;
            const float nl = std::max(0.0f, nrm[0] * L[0] + nrm[1] * L[1] + nrm[2] * L[2]);
            const float el = std::max(1e-3f, std::sqrt(toEye[0] * toEye[0] + toEye[1] * toEye[1] + toEye[2] * toEye[2]));
            float H[3] = { L[0] + toEye[0] / el, L[1] + toEye[1] / el, L[2] + toEye[2] / el };
            const float hl = std::max(1e-3f, std::sqrt(H[0] * H[0] + H[1] * H[1] + H[2] * H[2]));
            const float nh = std::max(0.0f, (nrm[0] * H[0] + nrm[1] * H[1] + nrm[2] * H[2]) / hl);
            const float shade = 0.5f + 0.5f * nl, glint = std::pow(nh, 24.0f) * 0.55f;
            // On screen: the corners seen from the head (0,0,D), onto the burst's plane.
            float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f;
            for (int k = 0; k < 4; ++k) {
                const float sx = k & 1 ? hw : -hw, sy = k & 2 ? hh : -hh;
                const float P[3] = { C[0] + U[0] * sx + V[0] * sy, C[1] + U[1] * sx + V[1] * sy, C[2] + U[2] * sx + V[2] * sy };
                const float f = D / std::max(0.05f, D - P[2]);
                minX = std::min(minX, P[0] * f), maxX = std::max(maxX, P[0] * f);
                minY = std::min(minY, P[1] * f), maxY = std::max(maxY, P[1] * f);
            }
            const int x0 = std::max(0, static_cast<int>(half + minX * ppm) - 1), x1 = std::min(kBurstSize - 1, static_cast<int>(half + maxX * ppm) + 1);
            const int y0 = std::max(0, static_cast<int>(half - maxY * ppm) - 1), y1 = std::min(kBurstSize - 1, static_cast<int>(half - minY * ppm) + 1);
            for (int py = y0; py <= y1; ++py)
                for (int px = x0; px <= x1; ++px) {
                    // The ray from the head through this pixel, onto the piece.
                    const float d[3] = { (px + 0.5f - half) / ppm, -(py + 0.5f - half) / ppm, -D };
                    const float den = d[0] * nrm[0] + d[1] * nrm[1] + d[2] * nrm[2];
                    if (std::fabs(den) < 1e-5f)
                        continue;
                    const float k = (C[0] * nrm[0] + C[1] * nrm[1] + (C[2] - D) * nrm[2]) / den;
                    const float q[3] = { d[0] * k - C[0], d[1] * k - C[1], D + d[2] * k - C[2] };
                    const float lx = q[0] * U[0] + q[1] * U[1] + q[2] * U[2], ly = q[0] * V[0] + q[1] * V[1] + q[2] * V[2];
                    if (std::fabs(lx) > hw || std::fabs(ly) > hh)
                        continue;
                    float r, g, b;
                    if (back) { // its back: plain light paper (a dark one vanished against a dark room)
                        r = 226, g = 221, b = 236;
                    } else {
                        const int u = std::clamp(pc.u0 + static_cast<int>((lx / hw * 0.5f + 0.5f) * (pc.u1 - pc.u0)), 0, m_cardW - 1);
                        const int v = std::clamp(pc.v0 + static_cast<int>((0.5f - ly / hh * 0.5f) * (pc.v1 - pc.v0)), 0, m_cardH - 1);
                        const uint32_t c = m_card[static_cast<size_t>(v) * m_cardW + u];
                        r = static_cast<float>(c & 0xff), g = static_cast<float>(c >> 8 & 0xff), b = static_cast<float>(c >> 16 & 0xff);
                    }
                    r = std::min(255.0f, r * shade + 255 * glint), g = std::min(255.0f, g * shade + 255 * glint), b = std::min(255.0f, b * shade + 255 * glint);
                    over(px, py, r, g, b, fade);
                }
        }
    }
    // Sparks: short bright streaks.
    for (const Spark& sp : m_sparks) {
        if (t > sp.life)
            continue;
        const float a = 1 - t / sp.life;
        const float r = static_cast<float>(sp.color & 0xff), g = static_cast<float>(sp.color >> 8 & 0xff), b = static_cast<float>(sp.color >> 16 & 0xff);
        for (int k = 5; k >= 0; --k) { // a short trail, then the diamond itself (slowing down as it goes)
            const float tt = std::max(0.0f, t - k * 0.014f), slow = tt * (1 - 0.45f * tt / std::max(0.01f, sp.life));
            const float x = sp.vx * slow, y = sp.vy * slow - 0.8f * tt * tt;
            const int px = static_cast<int>(half + x * ppm), py = static_cast<int>(half - y * ppm);
            const float size = k == 0 ? sp.size * (0.6f + 0.4f * a) : 1.6f * kBurstPx;
            const float aa = k == 0 ? a : a * 0.5f * (1 - k / 6.0f);
            const int r0 = static_cast<int>(size) + 1;
            for (int j = -r0; j <= r0; ++j)
                for (int i = -r0; i <= r0; ++i) {
                    const float dd = std::fabs(static_cast<float>(i)) + std::fabs(static_cast<float>(j)); // diamond
                    const float c = Clamp01(size - dd + 0.5f);
                    if (c > 0)
                        over(px + i, py + j, r, g, b, aa * c);
                }
        }
    }
    for (size_t i = 0; i < m_burstPixels.size(); ++i) {
        const float* d = &m_burstAcc[i * 4];
        m_burstPixels[i] = d[3] > 0.001f ? Pack(d[0] / d[3], d[1] / d[3], d[2] / d[3], d[3]) : 0;
    }
    m_context->UpdateSubresource(m_burstTex.Get(), 0, nullptr, m_burstPixels.data(), N * 4, 0);
    // (SteamVR takes its copy when it's handed the texture, not when we draw into it: hand it over
    // after every redraw, or it keeps showing the first frame)
    if (vr::VROverlay() && m_burst != vr::k_ulOverlayHandleInvalid) {
        vr::Texture_t tex{ m_burstTex.Get(), vr::TextureType_DirectX, vr::ColorSpace_Auto };
        vr::VROverlay()->SetOverlayTexture(m_burst, &tex);
    }
}

// --test-mirror <folder>: with SteamVR running, saves each eye's mirror image with a cross where
// the photo math says each controller (and the eye's straight-ahead) should be. If the crosses sit
// off the controllers, the photo crop is off by the same amount.
bool TestMirror(const fs::path& dir)
{
    vr::EVRInitError err = vr::VRInitError_None;
    vr::VR_Init(&err, vr::VRApplication_Overlay);
    if (err != vr::VRInitError_None) {
        Log("test-mirror: SteamVR: %s", vr::VR_GetVRInitErrorAsEnglishDescription(err));
        return false;
    }
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)))
        return false;
    ID3D11ShaderResourceView* srv[2] = {};
    for (int e = 0; e < 2; ++e)
        vr::VRCompositor()->GetMirrorTextureD3D11(e ? vr::Eye_Right : vr::Eye_Left, device.Get(), reinterpret_cast<void**>(&srv[e]));
    // Three small magenta squares riding on the headset, 1.5 m ahead: straight ahead, 0.4 m up and
    // 0.4 m down. Crosses are drawn where the photo math puts them; they should land on the squares.
    const float marks[3][3] = { { 0, 0, -1.5f }, { 0, 0.4f, -1.5f }, { 0, -0.4f, -1.5f } };
    vr::VROverlayHandle_t mark[3] = {};
    std::vector<uint8_t> magenta(32 * 32 * 4);
    for (size_t i = 0; i < magenta.size(); i += 4)
        magenta[i] = 255, magenta[i + 1] = 0, magenta[i + 2] = 255, magenta[i + 3] = 255;
    for (int k = 0; k < 3; ++k) {
        char key[48];
        snprintf(key, sizeof(key), "fragmentsvr.mirrortest%d", k);
        if (vr::VROverlay()->CreateOverlay(key, key, &mark[k]) != vr::VROverlayError_None)
            continue;
        vr::VROverlay()->SetOverlayRaw(mark[k], magenta.data(), 32, 32, 4);
        vr::VROverlay()->SetOverlayWidthInMeters(mark[k], 0.04f);
        vr::VROverlay()->SetOverlaySortOrder(mark[k], 10);
        const vr::HmdMatrix34_t at = { { { 1, 0, 0, marks[k][0] }, { 0, 1, 0, marks[k][1] }, { 0, 0, 1, marks[k][2] } } };
        vr::VROverlay()->SetOverlayTransformTrackedDeviceRelative(mark[k], vr::k_unTrackedDeviceIndex_Hmd, &at);
        vr::VROverlay()->ShowOverlay(mark[k]);
    }
    Sleep(500); // (let SteamVR fill them)
    vr::TrackedDevicePose_t poses[vr::k_unMaxTrackedDeviceCount];
    vr::VRCompositor()->GetLastPoses(poses, vr::k_unMaxTrackedDeviceCount, nullptr, 0);
    const vr::HmdMatrix34_t head = poses[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking;
    std::error_code ec;
    fs::create_directories(dir, ec);
    for (int e = 0; e < 2; ++e) {
        if (!srv[e])
            continue;
        const vr::EVREye which = e ? vr::Eye_Right : vr::Eye_Left;
        float L, R, T, B;
        vr::VRSystem()->GetProjectionRaw(which, &L, &R, &T, &B);
        const vr::HmdMatrix34_t e2h = vr::VRSystem()->GetEyeToHeadTransform(which);
        const vr::HmdMatrix34_t toEye = Inverse(Mul(head, e2h)); // room -> eye
        ComPtr<ID3D11Resource> res;
        srv[e]->GetResource(&res);
        ComPtr<ID3D11Texture2D> src;
        res.As(&src);
        D3D11_TEXTURE2D_DESC d{};
        src->GetDesc(&d);
        Log("test-mirror: eye %d: %ux%u format %d; raw L %.3f R %.3f T %.3f B %.3f; eye-to-head offset %.4f %.4f %.4f", e, d.Width, d.Height, d.Format,
            L, R, T, B, e2h.m[0][3], e2h.m[1][3], e2h.m[2][3]);
        D3D11_TEXTURE2D_DESC sd = d;
        sd.MipLevels = sd.ArraySize = 1;
        sd.Usage = D3D11_USAGE_STAGING;
        sd.BindFlags = 0;
        sd.MiscFlags = 0;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> staging;
        if (FAILED(device->CreateTexture2D(&sd, nullptr, &staging)))
            continue;
        context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, src.Get(), 0, nullptr);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
            continue;
        const int w = static_cast<int>(d.Width), h = static_cast<int>(d.Height);
        const bool bgra = d.Format == DXGI_FORMAT_B8G8R8A8_UNORM || d.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB || d.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS;
        std::vector<uint32_t> px(static_cast<size_t>(w) * h);
        for (int y = 0; y < h; ++y) {
            const uint32_t* row = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch);
            for (int x = 0; x < w; ++x) {
                uint32_t c = row[x];
                if (bgra)
                    c = (c & 0xff00ff00u) | ((c & 0xff) << 16) | ((c >> 16) & 0xff);
                px[static_cast<size_t>(y) * w + x] = c | 0xff000000u;
            }
        }
        context->Unmap(staging.Get(), 0);
        auto cross = [&](float u, float v, uint32_t color) {
            const int cx = static_cast<int>(u * w), cy = static_cast<int>(v * h);
            for (int k = -40; k <= 40; ++k)
                for (int t = -2; t <= 2; ++t) {
                    if (cx + k >= 0 && cx + k < w && cy + t >= 0 && cy + t < h)
                        px[static_cast<size_t>(cy + t) * w + cx + k] = color;
                    if (cx + t >= 0 && cx + t < w && cy + k >= 0 && cy + k < h)
                        px[static_cast<size_t>(cy + k) * w + cx + t] = color;
                }
        };
        { // every magenta run down the middle column (the squares), top to bottom
            const vr::HmdMatrix34_t he = Inverse(e2h);
            const float qx = he.m[0][3], qz = -1.5f + he.m[2][3]; // (the squares' column, seen from this eye)
            const int x = static_cast<int>((qx / -qz - L) / (R - L) * w);
            int start = -1;
            for (int y = 0; y <= h; ++y) {
                const uint32_t c = y < h ? px[static_cast<size_t>(y) * w + x] : 0;
                const bool on = (c & 0xff) > 200 && ((c >> 8) & 0xff) < 60 && ((c >> 16) & 0xff) > 200;
                if (on && start < 0)
                    start = y;
                if (!on && start >= 0) {
                    Log("test-mirror: eye %d: square from y %d to %d (middle %d, v %.4f)", e, start, y - 1, (start + y - 1) / 2, (start + y - 1) * 0.5 / h);
                    start = -1;
                }
            }
        }
        cross((0 - L) / (R - L), B / (B - T), 0xff00ffffu); // straight ahead: yellow
        const vr::HmdMatrix34_t headToEye = Inverse(e2h);
        for (int k = 0; k < 3; ++k) {
            float q[3];
            for (int r = 0; r < 3; ++r)
                q[r] = headToEye.m[r][0] * marks[k][0] + headToEye.m[r][1] * marks[k][1] + headToEye.m[r][2] * marks[k][2] + headToEye.m[r][3];
            const float u = (q[0] / -q[2] - L) / (R - L), v = (B + q[1] / q[2]) / (B - T);
            const int pxu = static_cast<int>(u * w), pxv = static_cast<int>(v * h);
            double sx = 0, sy = 0;
            int n = 0;
            for (int y = std::max(0, pxv - 400); y < std::min(h, pxv + 400); ++y)
                for (int x = std::max(0, pxu - 400); x < std::min(w, pxu + 400); ++x) {
                    const uint32_t c = px[static_cast<size_t>(y) * w + x];
                    if ((c & 0xff) > 200 && ((c >> 8) & 0xff) < 60 && ((c >> 16) & 0xff) > 200)
                        sx += x, sy += y, ++n;
                }
            if (n)
                Log("test-mirror: eye %d: mark %d predicted px %d, %d; found px %.0f, %.0f (%d px) -> off by %.0f, %.0f", e, k, pxu, pxv, sx / n, sy / n, n,
                    sx / n - pxu, sy / n - pxv);
            else
                Log("test-mirror: eye %d: mark %d predicted px %d, %d; not found", e, k, pxu, pxv);
            cross(u, v, 0xffffffffu); // white: where the square should be
        }
        for (int role = 1; role <= 2; ++role) {
            const vr::TrackedDeviceIndex_t i = vr::VRSystem()->GetTrackedDeviceIndexForControllerRole(static_cast<vr::ETrackedControllerRole>(role));
            if (i >= vr::k_unMaxTrackedDeviceCount || !poses[i].bPoseIsValid)
                continue;
            const vr::HmdMatrix34_t& c = poses[i].mDeviceToAbsoluteTracking;
            float q[3];
            for (int r = 0; r < 3; ++r)
                q[r] = toEye.m[r][0] * c.m[0][3] + toEye.m[r][1] * c.m[1][3] + toEye.m[r][2] * c.m[2][3] + toEye.m[r][3];
            if (q[2] > -1e-3f)
                continue;
            const float u = (q[0] / -q[2] - L) / (R - L), v = (B + q[1] / q[2]) / (B - T);
            Log("test-mirror: eye %d: %s controller at u %.3f v %.3f", e, role == 1 ? "left" : "right", u, v);
            cross(u, v, role == 1 ? 0xffff00ffu : 0xff00ff00u); // left magenta, right green
        }
        const std::string png = EncodePng(px, w, h);
        std::ofstream f(dir / (e ? L"mirror_right.png" : L"mirror_left.png"), std::ios::binary);
        f.write(png.data(), static_cast<std::streamsize>(png.size()));
        vr::VRCompositor()->ReleaseMirrorTextureD3D11(srv[e]);
    }
    for (vr::VROverlayHandle_t m : mark)
        if (m)
            vr::VROverlay()->DestroyOverlay(m);
    vr::VR_Shutdown();
    return true;
}

bool Camera::TestRender(const fs::path& dir)
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)))
        return false;
    m_device = device.Get();
    m_context = context.Get();
    BuildCompose();
    D3D11_TEXTURE2D_DESC bd{};
    bd.Width = bd.Height = kBurstSize;
    bd.MipLevels = bd.ArraySize = 1;
    bd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    bd.SampleDesc.Count = 1;
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    device->CreateTexture2D(&bd, nullptr, &m_burstTex);
    m_burstPixels.assign(static_cast<size_t>(kBurstSize) * kBurstSize, 0);
    m_burstAcc.assign(static_cast<size_t>(kBurstSize) * kBurstSize * 4, 0.0f);
    // A made-up photo: a blue sky over a purple floor with a pink sun.
    const int w = 900, h = 640;
    std::vector<uint32_t> px(static_cast<size_t>(w) * h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const float fy = static_cast<float>(y) / h;
            const bool sun = std::hypot(x - w * 0.62f, y - h * 0.42f) < h * 0.16f;
            px[static_cast<size_t>(y) * w + x] = sun ? Pack(255, 61, 127, 1) : fy < 0.6f ? Pack(30 + 60 * fy, 60 + 120 * fy, 200, 1) : Pack(70, 40, 110 + 60 * (fy - 0.6f), 1);
        }
    ShowPhoto(px, w, h);
    bool ok = true;
    for (int k = 0; k <= 4; ++k) { // developing: 0, 25, 50, 75, 100%
        m_develop = k / 4.0f;
        DrawCard(0);
        const std::string png = EncodePng(ReadCard(), m_cardW, m_cardH);
        std::ofstream f(dir / ("develop_" + std::to_string(k * 25) + ".png"), std::ios::binary);
        f.write(png.data(), static_cast<std::streamsize>(png.size()));
        ok = ok && f.good();
    }
    const char* names[] = { "card_plain", "card_delete_hot", "card_delete_armed", "card_delete_armed_hot", "card_keep_hot", "card_edit_hot" };
    const int states[] = { 0, 1, 2, 3, 4, 8 };
    for (int i = 0; i < 6; ++i) {
        DrawCard(states[i]);
        const std::string png = EncodePng(ReadCard(), m_cardW, m_cardH);
        std::ofstream f(dir / (std::string(names[i]) + ".png"), std::ios::binary);
        f.write(png.data(), static_cast<std::streamsize>(png.size()));
        ok = ok && f.good();
    }
    // A GIF, recorded from two made-up eyes (a ball crossing a grid; the right eye's image is tinted
    // where only it reaches) through the real grabber and clip: the file, and its card.
    m_grabber.Init(device.Get());
    {
        const int ew = 1200, eh = 1200, frames = 25;
        gifrec::View v;
        v.x0 = -0.2f, v.x1 = 1.1f, v.y0 = -0.4f, v.y1 = 0.4f, v.depth = 0.4f; // (past the left eye's inner edge)
        const float proj[2][4] = { { -1.2f, 0.8f, -1.0f, 1.0f }, { -0.8f, 1.2f, -1.0f, 1.0f } };
        ComPtr<ID3D11Texture2D> tex[2];
        ComPtr<ID3D11ShaderResourceView> srv[2];
        D3D11_TEXTURE2D_DESC ed{};
        ed.Width = ew, ed.Height = eh, ed.MipLevels = ed.ArraySize = 1;
        ed.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        ed.SampleDesc.Count = 1;
        ed.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        for (int e = 0; e < 2; ++e) {
            if (FAILED(device->CreateTexture2D(&ed, nullptr, &tex[e])) || FAILED(device->CreateShaderResourceView(tex[e].Get(), nullptr, &srv[e])))
                return false;
            v.eye[e] = srv[e].Get();
            for (int i = 0; i < 3; ++i)
                v.toEye[e][i][i] = 1;
            std::copy(proj[e], proj[e] + 4, v.proj[e]);
        }
        const int gw = 720, gh = 442;
        HANDLE finished = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        bool saved = false;
        m_clip = gifrec::Clip::Start(gw, gh, [&](const std::string& gif) {
            std::ofstream f(dir / "clip.gif", std::ios::binary);
            f.write(gif.data(), static_cast<std::streamsize>(gif.size()));
            f.close();
            saved = !gif.empty() && f.good();
            SetEvent(finished);
        });
        ok = m_grabber.Start(device.Get(), v, gw, gh) && ok;
        std::vector<uint32_t> eye(static_cast<size_t>(ew) * eh), got;
        m_poster.clear();
        for (int k = 0; k < frames; ++k) {
            for (int e = 0; e < 2; ++e) {
                for (int y = 0; y < eh; ++y)
                    for (int x = 0; x < ew; ++x) {
                        const float tx = proj[e][0] + (x + 0.5f) / ew * (proj[e][1] - proj[e][0]), ty = proj[e][3] - (y + 0.5f) / eh * (proj[e][3] - proj[e][2]);
                        const bool ball = std::hypot(tx - k * 0.04f, ty) < 0.12f;
                        const bool line = std::fabs(tx * 10 - std::round(tx * 10)) < 0.04f || std::fabs(ty * 10 - std::round(ty * 10)) < 0.04f;
                        eye[static_cast<size_t>(y) * ew + x] = ball ? Pack(255, 61, 127, 1) : line ? Pack(235, 235, 235, 1)
                            : Pack(e ? 90.0f : 30.0f, 80 + 100 * (ty + 0.5f), 120 + 60 * tx, 1);
                    }
                context->UpdateSubresource(tex[e].Get(), 0, nullptr, eye.data(), ew * 4, 0);
            }
            int at = 0;
            ok = m_grabber.Grab(context.Get(), v, k * 8) && ok;
            for (int tries = 0; tries < 500 && !m_grabber.Poll(context.Get(), &got, &at); ++tries)
                Sleep(1);
            if (m_poster.empty())
                m_poster = got;
            m_clip->Push(got, at);
        }
        m_clip->Finish(frames * 8);
        ok = WaitForSingleObject(finished, 20000) == WAIT_OBJECT_0 && saved && ok;
        CloseHandle(finished);
        m_anim = m_clip;
        ShowPhoto(std::vector<uint32_t>(static_cast<size_t>(gw) * 2 * gh * 2, 0xff808080u), gw * 2, gh * 2); // (gray: it must not show)
        m_develop = 1;
        for (int cs : { 0, 100, 199 }) {
            ok = ShowFrame(cs) && ok;
            m_buttonState = -1;
            DrawCard(0);
            const std::string png = EncodePng(ReadCard(), m_cardW, m_cardH);
            std::ofstream f(dir / ("card_gif_" + std::to_string(cs) + ".png"), std::ios::binary);
            f.write(png.data(), static_cast<std::streamsize>(png.size()));
            ok = ok && f.good();
        }
        m_grabber.Stop();
        m_anim.reset();
        m_clip.reset();
    }
    // The burst, thrown to the right, seen from 0.6 m away.
    m_photoW = 0.32f;
    m_photoH = m_photoW * m_cardH / m_cardW;
    m_photoPose = { { { 1, 0, 0, 0 }, { 0, 1, 0, 1.5f }, { 0, 0, 1, -0.6f } } };
    m_vel[0] = 2.0f, m_vel[1] = 0.5f, m_vel[2] = -1.0f;
    Input in;
    in.head = { { { 1, 0, 0, 0 }, { 0, 1, 0, 1.6f }, { 0, 0, 1, 0 } } };
    m_set.sound = false;
    StartBurst(in, 100.0);
    const float times[] = { 0.02f, 0.06f, 0.12f, 0.22f, 0.4f, 0.65f };
    for (float t : times) {
        DrawBurst(t);
        std::vector<uint32_t> shown(m_burstPixels.size());
        for (size_t i = 0; i < shown.size(); ++i) { // over a dark background, to look at
            const uint32_t c = m_burstPixels[i];
            const float a = (c >> 24) / 255.0f;
            shown[i] = Pack(30 * (1 - a) + (c & 0xff) * a, 28 * (1 - a) + (c >> 8 & 0xff) * a, 45 * (1 - a) + (c >> 16 & 0xff) * a, 1);
        }
        char name[48];
        snprintf(name, sizeof(name), "burst_%03d.png", static_cast<int>(t * 100));
        const std::string png = EncodePng(shown, kBurstSize, kBurstSize);
        std::ofstream f(dir / name, std::ios::binary);
        f.write(png.data(), static_cast<std::streamsize>(png.size()));
        ok = ok && f.good();
    }
    m_device = nullptr;
    m_context = nullptr;
    return ok;
}

} // namespace photo
