#include "photo.h"

#include <windows.h>
#include <mmsystem.h>
#include <objbase.h>
#include <shlobj.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <cwchar>
#include <fstream>
#include <iterator>
#include <thread>

#include "panel.h" // Log, Mul, Inverse

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

namespace photo {

using namespace panel;

namespace {

constexpr int kFinderSize = 1024;     // the viewfinder's texture: the frame is drawn into its top-left corner, square pixels
constexpr int kRingSize = 256;        // the hold-still ring's own texture (sharp however big the frame is)
constexpr float kShowAfter = 0.2f;    // seconds in the pose before the outline shows (no flicker while grabbing)
constexpr float kStillSpeed = 0.12f;  // m/s: slower than this counts as still
constexpr float kPhotoTime = 3.2f;    // the photo card's time in front of you
constexpr unsigned kTriggerTouch = 1u << 6;
constexpr unsigned kThumbTouches = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 5) | (1u << 8); // A/B (X/Y), stick, thumbrest

float Clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

uint32_t Pack(float r, float g, float b, float a)
{
    auto c = [](float v) { return static_cast<uint32_t>(Clamp01(v / 255.0f) * 255.0f + 0.5f); };
    return c(r) | c(g) << 8 | c(b) << 16 | static_cast<uint32_t>(Clamp01(a) * 255.0f + 0.5f) << 24;
}

// A camera shutter: two short clicks of noise, the second softer (16-bit mono WAV, 48 kHz).
const std::vector<uint8_t>& ShutterSound()
{
    static std::vector<uint8_t> wav;
    if (!wav.empty())
        return wav;
    const int rate = 48000, n = rate * 90 / 1000;
    std::vector<int16_t> s(n);
    uint32_t seed = 12345;
    for (int i = 0; i < n; ++i) {
        seed = seed * 1664525u + 1013904223u;
        const float noise = static_cast<float>(static_cast<int32_t>(seed) >> 8) / 8388608.0f;
        const float t = static_cast<float>(i) / rate;
        float env = std::exp(-t / 0.006f);
        if (t > 0.045f)
            env += 0.6f * std::exp(-(t - 0.045f) / 0.008f);
        s[i] = static_cast<int16_t>(std::clamp(noise * env * 0.55f, -1.0f, 1.0f) * 32767.0f);
    }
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

} // namespace

fs::path Folder()
{
    PWSTR p = nullptr;
    fs::path out;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Pictures, 0, nullptr, &p)))
        out = fs::path(p) / L"FragmentsVR";
    CoTaskMemFree(p);
    return out;
}

bool CopyFileToClipboard(const fs::path& file)
{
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
    if (m_ring != vr::k_ulOverlayHandleInvalid) {
        vr::VROverlay()->SetOverlaySortOrder(m_ring, 1); // over the outline
        vr::Texture_t tex{ m_ringTex.Get(), vr::TextureType_DirectX, vr::ColorSpace_Auto };
        vr::VROverlay()->SetOverlayTexture(m_ring, &tex);
    }
    return m_finder != vr::k_ulOverlayHandleInvalid && m_photo != vr::k_ulOverlayHandleInvalid && m_ring != vr::k_ulOverlayHandleInvalid;
}

void Camera::Shutdown()
{
    if (m_finder != vr::k_ulOverlayHandleInvalid)
        vr::VROverlay()->DestroyOverlay(m_finder);
    if (m_photo != vr::k_ulOverlayHandleInvalid)
        vr::VROverlay()->DestroyOverlay(m_photo);
    if (m_ring != vr::k_ulOverlayHandleInvalid)
        vr::VROverlay()->DestroyOverlay(m_ring);
    m_finder = m_photo = m_ring = vr::k_ulOverlayHandleInvalid;
}

std::string Camera::TakeMessage()
{
    std::string m;
    m.swap(m_message);
    return m;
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
void Camera::DrawViewfinder(const Rect& r, float progress, float flash)
{
    const float W = (r.x1 - r.x0) * r.depth, H = (r.y1 - r.y0) * r.depth;
    const float ppm = std::min({ kFinderSize / W, kFinderSize / H, 5000.0f }); // pixels per metre
    const int w = std::clamp(static_cast<int>(W * ppm), 16, kFinderSize), h = std::clamp(static_cast<int>(H * ppm), 16, kFinderSize);
    const float p = 1.0f / ppm;
    const float t = std::max(0.0045f * r.depth, 1.5f * p), tb = 2.4f * t, L = std::min(W, H) * 0.2f;
    const float k = progress > 0.02f ? progress : 0.0f; // white -> acid green as the ring fills
    const float lr = 246 + (166 - 246) * k, lg = 243 + (230 - 243) * k, lb = 255 + (0 - 255) * k;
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
// behind it so it reads on bright scenes.
void Camera::DrawRing(float progress)
{
    if (std::fabs(progress - m_ringDrawn) < 0.002f)
        return;
    m_ringDrawn = progress;
    const int n = kRingSize;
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

namespace {

// One eye's image, read back from SteamVR's mirror copy: where the frame's points land in it, and
// its pixels.
struct EyeImage
{
    bool ok = false;
    vr::HmdMatrix34_t toEye{}; // the head (when the outline showed) -> this eye (now)
    float L = -1, R = 1, T = -1, B = 1; // its image edges as tangents (top < 0: y down)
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
        if (q[2] > -1e-3f)
            return 0;
        *u = (q[0] / -q[2] - L) / (R - L);
        *v = (q[1] / q[2] - T) / (B - T);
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
        ID3D11ShaderResourceView* srv = nullptr;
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
        vr::VRCompositor()->ReleaseMirrorTextureD3D11(srv);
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
    std::vector<uint32_t> pixels(static_cast<size_t>(w) * h);
    int fromRight = 0;
    for (int y = 0; y < h; ++y) {
        const float fy = r.y1 - (y + 0.5f) / h * (r.y1 - r.y0);
        for (int x = 0; x < w; ++x) {
            float p[3];
            point(r.x0 + (x + 0.5f) / w * (r.x1 - r.x0), fy, p);
            float ul = 0, vl = 0, ur = 0, vr_ = 0, l[3] = {}, rc[3] = {};
            const float wl = eyes[0].ok ? eyes[0].Where(p, &ul, &vl) : 0.0f;
            const float wr = eyes[1].ok ? eyes[1].Where(p, &ur, &vr_) : 0.0f;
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
    if (m_set.show)
        ShowPhoto(pixels, w, h);
    // Saving and the clipboard on a thread of their own (encoding takes a moment).
    const fs::path folder = Folder();
    const bool clip = m_set.clipboard;
    std::thread([pixels = std::move(pixels), w, h, folder, clip] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const std::string png = EncodePng(pixels, w, h);
        std::error_code ec;
        fs::create_directories(folder, ec);
        const std::time_t now = std::time(nullptr);
        std::tm tm{};
        localtime_s(&tm, &now);
        wchar_t stamp[64];
        wcsftime(stamp, 64, L"FragmentsVR %Y-%m-%d %H-%M-%S", &tm);
        fs::path file = folder / (std::wstring(stamp) + L".png");
        for (int k = 2; fs::exists(file, ec); ++k)
            file = folder / (std::wstring(stamp) + L" (" + std::to_wstring(k) + L").png");
        bool saved = false;
        if (!png.empty() && !folder.empty()) {
            std::ofstream f(file, std::ios::binary);
            f.write(png.data(), static_cast<std::streamsize>(png.size()));
            saved = f.good();
        }
        const bool copied = clip && CopyToClipboard(pixels, w, h, png);
        Log("photo: %dx%d %s, %s", w, h, saved ? Utf8String(file.c_str()).c_str() : "NOT saved", !clip ? "not copied (off)" : copied ? "copied" : "NOT copied");
        CoUninitialize();
    }).detach();
    return true;
}

// The photo, in a white border (thicker at the bottom, like an instant photo), shown where the frame was.
void Camera::ShowPhoto(const std::vector<uint32_t>& rgba, int w, int h)
{
    const int b = std::max(6, w * 35 / 1000), bottom = b * 3;
    const int tw = w + 2 * b, th = h + b + bottom;
    std::vector<uint32_t> card(static_cast<size_t>(tw) * th, Pack(246, 243, 255, 1));
    for (int y = 0; y < h; ++y)
        std::copy_n(rgba.begin() + static_cast<std::ptrdiff_t>(y) * w, w, card.begin() + static_cast<std::ptrdiff_t>(y + b) * tw + b);
    D3D11_TEXTURE2D_DESC td{};
    td.Width = tw;
    td.Height = th;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA init{ card.data(), static_cast<UINT>(tw * 4), 0 };
    m_photoTex.Reset();
    if (FAILED(m_device->CreateTexture2D(&td, &init, &m_photoTex)))
        return;
    vr::Texture_t tex{ m_photoTex.Get(), vr::TextureType_DirectX, vr::ColorSpace_Auto };
    vr::VROverlay()->SetOverlayTexture(m_photo, &tex);
    vr::VROverlay()->SetOverlayTexelAspect(m_photo, 1.0f);
    m_photoShown = true;
}

bool Camera::Update(const Input& in, double now)
{
    if (m_finder == vr::k_ulOverlayHandleInvalid)
        return false;
    const float dt = static_cast<float>(std::clamp(now - m_last, 0.0, 0.1));
    m_last = now;
    if (!m_set.on && m_phase != Phase::Capturing) // turned off: let whatever's up finish fading, start nothing
        m_phase = Phase::Idle;
    auto posed = [&](int h) {
        return in.valid[h] && in.grip[h] > 0.6f && in.trigger[h] < 0.12f && !(in.buttons[h] & kTriggerTouch) && !(in.buttons[h] & kThumbTouches);
    };
    Rect r;
    if (m_set.on && posed(0) && posed(1) && !in.blocked) {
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
        }
        break;
    case Phase::Framing:
        if (!r.ok) {
            m_phase = Phase::Idle;
            break;
        }
        m_rect = r;
        if (now - m_since > kShowAfter)
            m_still = speed < kStillSpeed ? m_still + dt : std::max(0.0f, m_still - 3 * dt);
        progress = Clamp01(m_still / std::max(0.1f, m_set.hold));
        if (progress >= 1) { // the picture, a moment after the outline is gone (so it isn't in it)
            m_phase = Phase::Capturing;
            m_captureAt = now + 0.06;
        }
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
    case Phase::Done: // one picture per frame: let go of the pose for the next
        if (!r.ok)
            m_phase = Phase::Idle;
        break;
    }

    // The viewfinder: the outline while framing, then the flash where the picture was taken.
    const bool framing = m_phase == Phase::Framing && now - m_since > kShowAfter;
    const float flash = static_cast<float>(1.0 - (now - m_flashAt) / 0.2);
    // Fades in over 0.12 s, and out the same when you let go (gone at once for the picture).
    m_fade = framing ? std::min(1.0f, m_fade + dt / 0.12f) : m_phase == Phase::Capturing ? 0.0f : std::max(0.0f, m_fade - dt / 0.12f);
    if (framing || flash > 0 || m_fade > 0) {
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
    if (framing && progress > 0) { // the ring, in the middle, its own size (sharp)
        DrawRing(progress);
        PlaceOnHead(m_ring, m_rect, 0.002f, 0.032f * m_rect.depth / 0.34f);
        if (!m_ringShown) {
            vr::VROverlay()->ShowOverlay(m_ring);
            m_ringShown = true;
        }
    } else if (m_ringShown) {
        vr::VROverlay()->HideOverlay(m_ring);
        m_ringShown = false;
        m_ringDrawn = -1;
    }

    // The photo card: pops out toward you, stays, then fades.
    if (m_photoShown) {
        const float t = static_cast<float>(now - m_photoAt);
        if (t > kPhotoTime) {
            vr::VROverlay()->HideOverlay(m_photo);
            m_photoShown = false;
        } else if (t >= 0.2f) { // (after the flash)
            const float s = Clamp01((t - 0.2f) / 0.35f), ease = 1 - (1 - s) * (1 - s) * (1 - s);
            const float b = 0.035f * 2;
            PlaceOn(m_photo, m_photoHead, m_photoRect, 0.08f * ease, -0.06f * ease, b);
            vr::VROverlay()->SetOverlayAlpha(m_photo, t < kPhotoTime - 0.7f ? 1.0f : (kPhotoTime - t) / 0.7f);
            vr::VROverlay()->ShowOverlay(m_photo);
        }
    }
    return framing;
}

} // namespace photo
