#include "caption.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <thread>

#include "gifrec.h"
#include "media.h"
#include "netutil.h"
#include "text.h"
#include "panel.h" // Log
#include "photo.h"

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

namespace caption {

Layout LayOut(const std::string& text, float width, const std::function<float(const std::string&, float)>& measure)
{
    Layout l;
    const float room = width * 0.92f;
    for (l.px = width * 0.1f;; l.px *= 0.92f) { // smaller until it's at most four lines and the longest word fits
        l.lines.clear();
        bool fits = true;
        const int n = static_cast<int>(text.size());
        int from = 0, to = 0; // the line so far (without the spaces after it)
        for (int at = 0; at < n;) {
            int word = at;
            while (word < n && text[word] == ' ')
                ++word;
            int end = word;
            while (end < n && text[end] != ' ')
                ++end;
            if (to > from && end > word && measure(text.substr(from, end - from), l.px) > room) {
                l.lines.push_back({ from, to });
                from = word;
            }
            fits = fits && measure(text.substr(word, end - word), l.px) <= room;
            at = to = end;
        }
        l.lines.push_back({ from, n });
        if ((fits && l.lines.size() <= 4) || l.px < width * 0.025f)
            break;
    }
    l.lineH = l.px * 1.2f;
    l.barH = l.lineH * l.lines.size() + width * 0.06f;
    return l;
}

namespace {

// The bar: one byte per pixel, 0 white .. 255 ink.
std::vector<uint8_t> DrawBar(const std::string& text, int w, int* barH)
{
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc)
        return {};
    const HGDIOBJ was = GetCurrentObject(dc, OBJ_FONT);
    HFONT font = nullptr;
    float fontPx = 0;
    auto use = [&](float px) {
        if (font && px == fontPx)
            return;
        HFONT next = CreateFontW(-std::max(6, static_cast<int>(std::lround(px))), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Impact");
        SelectObject(dc, next);
        if (font)
            DeleteObject(font);
        font = next, fontPx = px;
    };
    const Layout l = LayOut(text, static_cast<float>(w), [&](const std::string& s, float px) {
        use(px);
        const std::wstring t = text::Wide(s);
        SIZE size{};
        GetTextExtentPoint32W(dc, t.c_str(), static_cast<int>(t.size()), &size);
        return static_cast<float>(size.cx);
    });
    use(l.px);
    const int h = std::max(8, static_cast<int>(std::lround(l.barH)));
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    std::vector<uint8_t> bar;
    if (HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0)) {
        const HGDIOBJ old = SelectObject(dc, bmp);
        std::memset(bits, 0, static_cast<size_t>(w) * h * 4);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        for (size_t i = 0; i < l.lines.size(); ++i) {
            const std::wstring t = text::Wide(text.substr(l.lines[i].from, l.lines[i].to - l.lines[i].from));
            const int top = static_cast<int>(std::lround(l.Top(static_cast<int>(i))));
            RECT r{ 0, top, w, top + static_cast<int>(std::lround(l.lineH)) };
            DrawTextW(dc, t.c_str(), static_cast<int>(t.size()), &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_NOCLIP);
        }
        GdiFlush();
        bar.resize(static_cast<size_t>(w) * h);
        const auto* px = static_cast<const uint32_t*>(bits);
        for (size_t i = 0; i < bar.size(); ++i)
            bar[i] = static_cast<uint8_t>(px[i] >> 8 & 0xff);
        SelectObject(dc, old);
        DeleteObject(bmp);
        *barH = h;
    }
    SelectObject(dc, was);
    if (font)
        DeleteObject(font);
    DeleteDC(dc);
    return bar;
}

// A file's (first) picture, on white where it's see-through.
bool ReadPicture(const fs::path& file, std::vector<uint32_t>& rgba, int& w, int& h)
{
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> conv;
    UINT uw = 0, uh = 0;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
        FAILED(wic->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) ||
        FAILED(dec->GetFrame(0, &frame)) || FAILED(wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) ||
        FAILED(conv->GetSize(&uw, &uh)) || !uw || !uh || uw > 16384 || uh > 16384)
        return false;
    rgba.resize(static_cast<size_t>(uw) * uh);
    if (FAILED(conv->CopyPixels(nullptr, uw * 4, static_cast<UINT>(rgba.size() * 4), reinterpret_cast<BYTE*>(rgba.data()))))
        return false;
    for (uint32_t& c : rgba)
        if (const uint32_t a = c >> 24; a < 255) {
            uint32_t out = 0xff000000u;
            for (int s = 0; s < 24; s += 8)
                out |= ((c >> s & 0xff) * a + 255 * (255 - a)) / 255 << s;
            c = out;
        }
    w = static_cast<int>(uw), h = static_cast<int>(uh);
    return true;
}

int Get16(const std::string& s, size_t at)
{
    return static_cast<uint8_t>(s[at]) | static_cast<uint8_t>(s[at + 1]) << 8;
}

void Put16(std::string& s, int v)
{
    s.push_back(static_cast<char>(v & 0xff));
    s.push_back(static_cast<char>(v >> 8 & 0xff));
}

// One whole picture of the new GIF (bar and all), shown for `cs` hundredths of a second.
std::string WholeFrame(const std::vector<uint32_t>& rgba, int w, int h, const std::vector<uint8_t>& bar, int barH, int cs)
{
    std::string s("\x21\xF9\x04\x04", 4);
    Put16(s, cs);
    s += std::string("\0\0\x2C", 3);
    Put16(s, 0);
    Put16(s, 0);
    Put16(s, w);
    Put16(s, h + barH);
    s.push_back(static_cast<char>(0x87)); // its own 256 colors
    return s + gifrec::EncodeUnderBar(rgba, w, h, bar, barH);
}

// The first picture is made anew with the bar on it. Every later one is copied as it is, just moved
// down under the bar (it stays from the first one), so a GIF loses nothing and hardly grows. One whose
// pictures clear what's under them would take the bar along: those are put together and made anew.
std::string CaptionGif(const std::string& in, const std::vector<uint32_t>& first, int fw, int fh, const std::string& text)
{
    if (in.size() < 14 || in.compare(0, 4, "GIF8") != 0)
        return {};
    const int w = Get16(in, 6), h = Get16(in, 8);
    if (w <= 0 || h <= 0)
        return {};
    int barH = 0;
    const std::vector<uint8_t> bar = DrawBar(text, w, &barH);
    if (bar.empty() || h + barH > 65535)
        return {};
    const uint8_t flags = static_cast<uint8_t>(in[10]);
    size_t at = 13 + (flags & 0x80 ? static_cast<size_t>(3) << ((flags & 7) + 1) : 0);
    if (at > in.size())
        return {};
    auto blocks = [&](size_t from) -> size_t { // past a run of data blocks (0 = cut short)
        while (from < in.size() && in[from])
            from += static_cast<uint8_t>(in[from]) + 1u;
        return from < in.size() ? from + 1 : 0;
    };
    std::string out = "GIF89a";
    Put16(out, w);
    Put16(out, h + barH);
    out.append(in, 10, at - 10);
    std::string control; // the one waiting for its picture
    int pictures = 0;
    bool clears = false;
    while (at < in.size()) {
        if (in[at] == '\x21' && at + 2 < in.size()) {
            const size_t end = blocks(at + 2);
            if (!end)
                break; // (a file cut short: what there is of it)
            if (static_cast<uint8_t>(in[at + 1]) == 0xF9)
                control = in.substr(at, end - at);
            else
                out.append(in, at, end - at);
            at = end;
        } else if (in[at] == '\x2C' && at + 10 < in.size()) {
            const uint8_t lf = static_cast<uint8_t>(in[at + 9]);
            const size_t data = at + 10 + (lf & 0x80 ? static_cast<size_t>(3) << ((lf & 7) + 1) : 0);
            const size_t end = data < in.size() ? blocks(data + 1) : 0;
            if (!end)
                break;
            if (control.size() >= 8)
                clears |= (control[3] >> 2 & 7) >= 2;
            const int x = Get16(in, at + 1), y = Get16(in, at + 3);
            if (pictures++ == 0) {
                std::vector<uint32_t> whole(static_cast<size_t>(w) * h, 0xffffffffu);
                for (int py = 0; py < fh && py + y < h; ++py)
                    for (int px = 0; px < fw && px + x < w; ++px)
                        whole[static_cast<size_t>(py + y) * w + px + x] = first[static_cast<size_t>(py) * fw + px];
                out += WholeFrame(whole, w, h, bar, barH, control.size() >= 8 ? Get16(control, 4) : 0);
            } else {
                out += control;
                out.append(in, at, 3);
                Put16(out, y + barH);
                out.append(in, at + 5, end - at - 5);
            }
            control.clear();
            at = end;
        } else {
            break; // (the end mark)
        }
    }
    if (!pictures)
        return {};
    if (clears && pictures > 1) {
        const auto pic = media::DecodeAnimation(in, 1280, 1280, 256u * 1024 * 1024);
        if (!pic || pic->frames.size() < 2 || pic->delaysMs.size() < pic->frames.size())
            return {};
        int bh = 0;
        const std::vector<uint8_t> again = DrawBar(text, pic->width, &bh);
        if (again.empty())
            return {};
        out = "GIF89a";
        Put16(out, pic->width);
        Put16(out, pic->height + bh);
        out += std::string("\x70\0\0", 3) + std::string("\x21\xFF\x0BNETSCAPE2.0\x03\x01\0\0\0", 19);
        for (size_t i = 0; i < pic->frames.size(); ++i) {
            std::vector<uint32_t> px = pic->frames[i];
            for (uint32_t& c : px)
                if ((c >> 24) < 128)
                    c = 0xffffffffu;
            out += WholeFrame(px, pic->width, pic->height, again, bh, std::max(2, pic->delaysMs[i] / 10));
        }
    }
    out.push_back('\x3B');
    return out;
}

// A GIF picture's pixels out of its image data (`at`: its code size byte), top row first.
bool Unpack(const std::string& in, size_t at, int w, int h, bool interlaced, std::vector<uint8_t>& px)
{
    const int root = static_cast<uint8_t>(in[at++]);
    if (root < 2 || root > 8)
        return false;
    const int clear = 1 << root, end = clear + 1;
    const size_t want = static_cast<size_t>(w) * h;
    std::vector<uint8_t> out;
    out.reserve(want + 4096);
    struct Code { uint16_t before; uint8_t first, last; uint16_t length; };
    std::vector<Code> table(4096);
    for (int i = 0; i < clear; ++i)
        table[i] = { 0, static_cast<uint8_t>(i), static_cast<uint8_t>(i), 1 };
    uint32_t bits = 0;
    int have = 0, size = root + 1, next = end + 1, was = -1;
    bool going = true;
    while (going && at < in.size() && in[at] && out.size() < want) {
        const size_t stop = std::min(in.size(), at + 1 + static_cast<uint8_t>(in[at]));
        for (++at; at < stop && going; ++at) {
            bits |= static_cast<uint32_t>(static_cast<uint8_t>(in[at])) << have;
            have += 8;
            while (have >= size && going) {
                const int code = static_cast<int>(bits & ((1u << size) - 1));
                bits >>= size, have -= size;
                if (code == clear) {
                    size = root + 1, next = end + 1, was = -1;
                    continue;
                }
                if (code == end || out.size() >= want || code > next || (code == next && was < 0) || (code > end && code >= next && was < 0)) {
                    going = false;
                    break;
                }
                if (was >= 0 && next < 4096) {
                    table[next] = { static_cast<uint16_t>(was), table[was].first, code == next ? table[was].first : table[code].first,
                        static_cast<uint16_t>(table[was].length + 1) };
                    ++next;
                    if (next == 1 << size && size < 12)
                        ++size;
                }
                const size_t from = out.size(), n = table[code].length;
                out.resize(from + n);
                for (size_t i = n, c = code; i-- > 0; c = table[c].before)
                    out[from + i] = table[c].last;
                was = code;
            }
        }
        at = stop;
    }
    out.resize(want);
    if (!interlaced) {
        px = std::move(out);
        return true;
    }
    px.resize(want);
    size_t row = 0;
    for (const auto& [first, step] : { std::pair(0, 8), std::pair(4, 8), std::pair(2, 4), std::pair(1, 2) })
        for (int y = first; y < h; y += step, ++row)
            std::copy_n(&out[row * w], w, &px[static_cast<size_t>(y) * w]);
    return true;
}

// Every picture cut to the part that's kept, in the colors it has.
std::string CropGif(const std::string& in, const Part& part)
{
    if (in.size() < 14 || in.compare(0, 4, "GIF8") != 0)
        return {};
    const int w = Get16(in, 6), h = Get16(in, 8);
    if (w <= 0 || h <= 0)
        return {};
    const int X0 = std::clamp(static_cast<int>(std::lround(part.x0 * w)), 0, w - 1), Y0 = std::clamp(static_cast<int>(std::lround(part.y0 * h)), 0, h - 1);
    const int X1 = std::clamp(static_cast<int>(std::lround(part.x1 * w)), X0 + 1, w), Y1 = std::clamp(static_cast<int>(std::lround(part.y1 * h)), Y0 + 1, h);
    const uint8_t flags = static_cast<uint8_t>(in[10]);
    size_t at = 13 + (flags & 0x80 ? static_cast<size_t>(3) << ((flags & 7) + 1) : 0);
    if (at > in.size())
        return {};
    auto blocks = [&](size_t from) -> size_t { // past a run of data blocks (0 = cut short)
        while (from < in.size() && in[from])
            from += static_cast<uint8_t>(in[from]) + 1u;
        return from < in.size() ? from + 1 : 0;
    };
    std::string out = "GIF89a", control;
    Put16(out, X1 - X0);
    Put16(out, Y1 - Y0);
    out.append(in, 10, at - 10);
    int pictures = 0;
    std::vector<uint8_t> px, cut;
    while (at < in.size()) {
        if (in[at] == '\x21' && at + 2 < in.size()) {
            const size_t end = blocks(at + 2);
            if (!end)
                break;
            if (static_cast<uint8_t>(in[at + 1]) == 0xF9)
                control = in.substr(at, end - at);
            else
                out.append(in, at, end - at);
            at = end;
        } else if (in[at] == '\x2C' && at + 10 < in.size()) {
            const uint8_t lf = static_cast<uint8_t>(in[at + 9]);
            const size_t data = at + 10 + (lf & 0x80 ? static_cast<size_t>(3) << ((lf & 7) + 1) : 0);
            const size_t end = data < in.size() ? blocks(data + 1) : 0;
            if (!end)
                break;
            const int x = Get16(in, at + 1), y = Get16(in, at + 3), iw = Get16(in, at + 5), ih = Get16(in, at + 7);
            const int x0 = std::max(x, X0), y0 = std::max(y, Y0), x1 = std::min(x + iw, X1), y1 = std::min(y + ih, Y1);
            if (x1 > x0 && y1 > y0) {
                if (!Unpack(in, data, iw, ih, lf & 0x40, px))
                    return {};
                cut.resize(static_cast<size_t>(x1 - x0) * (y1 - y0));
                for (int r = y0; r < y1; ++r)
                    std::copy_n(&px[static_cast<size_t>(r - y) * iw + (x0 - x)], x1 - x0, &cut[static_cast<size_t>(r - y0) * (x1 - x0)]);
                out += control;
                out.push_back('\x2C');
                Put16(out, x0 - X0);
                Put16(out, y0 - Y0);
                Put16(out, x1 - x0);
                Put16(out, y1 - y0);
                out.push_back(static_cast<char>(lf & ~0x40));
                out.append(in, at + 10, data - at - 10);
                out += gifrec::Pack(cut);
            } else { // nothing of it is in the part kept: a see-through dot, for its time
                if (control.size() >= 8) {
                    control[3] = static_cast<char>(control[3] | 1);
                    control[6] = 0;
                } else {
                    control.assign("\x21\xF9\x04\x01\0\0\0\0", 8);
                }
                out += control + std::string("\x2C\0\0\0\0\x01\0\x01\0\x80\0\0\0\0\0\0", 16) + gifrec::Pack({ 0 });
            }
            ++pictures;
            control.clear();
            at = end;
        } else {
            break; // (the end mark)
        }
    }
    if (!pictures)
        return {};
    out.push_back('\x3B');
    return out;
}

std::string ReadAll(const fs::path& file)
{
    std::ifstream f(file, std::ios::binary);
    return { std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() };
}

bool IsGif(const fs::path& file) { return _wcsicmp(file.extension().c_str(), L".gif") == 0; }

fs::path Write(const std::string& bytes, const fs::path& to, bool gif)
{
    if (bytes.empty())
        return {};
    const fs::path file = to.empty() ? photo::NewFile(gif ? L".gif" : L".png") : to;
    std::ofstream f(file, std::ios::binary);
    f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    f.close();
    return f.good() ? file : fs::path();
}

std::shared_ptr<Job> Run(const fs::path& from, const char* what, std::function<fs::path()> make)
{
    auto job = std::make_shared<Job>();
    job->from = from;
    std::thread([job, what, make = std::move(make)] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); // (the game first)
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const fs::path file = make();
        const bool copied = !file.empty() && photo::CopyFileToClipboard(file);
        panel::Log("photo: %s %s, %s", what, file.empty() ? "FAILED" : text::Utf8(file.c_str()).c_str(), copied ? "copied" : "NOT copied");
        {
            std::lock_guard l(job->lock);
            job->file = file;
            job->copied = copied;
            job->done = true;
        }
        CoUninitialize();
    }).detach();
    return job;
}

} // namespace

fs::path Crop(const fs::path& from, const Part& part, const fs::path& to)
{
    if (IsGif(from))
        return Write(CropGif(ReadAll(from), part), to, true);
    std::vector<uint32_t> rgba;
    int w = 0, h = 0;
    if (!ReadPicture(from, rgba, w, h))
        return {};
    const int x0 = std::clamp(static_cast<int>(std::lround(part.x0 * w)), 0, w - 1), y0 = std::clamp(static_cast<int>(std::lround(part.y0 * h)), 0, h - 1);
    const int x1 = std::clamp(static_cast<int>(std::lround(part.x1 * w)), x0 + 1, w), y1 = std::clamp(static_cast<int>(std::lround(part.y1 * h)), y0 + 1, h);
    std::vector<uint32_t> cut(static_cast<size_t>(x1 - x0) * (y1 - y0));
    for (int y = y0; y < y1; ++y)
        std::copy_n(&rgba[static_cast<size_t>(y) * w + x0], x1 - x0, &cut[static_cast<size_t>(y - y0) * (x1 - x0)]);
    return Write(photo::Png(cut, x1 - x0, y1 - y0), to, false);
}

std::shared_ptr<Job> StartCrop(const fs::path& from, const Part& part)
{
    return Run(from, "crop", [from, part] { return Crop(from, part); });
}

fs::path Make(const fs::path& from, std::string text, const fs::path& to)
{
    while (!text.empty() && text.back() == ' ')
        text.pop_back();
    text.erase(0, std::min(text.size(), text.find_first_not_of(' ')));
    std::vector<uint32_t> rgba;
    int w = 0, h = 0;
    if (text.empty() || !ReadPicture(from, rgba, w, h))
        return {};
    std::string bytes;
    const bool gif = IsGif(from);
    if (gif) {
        bytes = CaptionGif(ReadAll(from), rgba, w, h, text);
    } else {
        int barH = 0;
        const std::vector<uint8_t> bar = DrawBar(text, w, &barH);
        if (bar.empty())
            return {};
        std::vector<uint32_t> all(bar.size() + rgba.size());
        for (size_t i = 0; i < bar.size(); ++i) {
            const uint32_t v = 255 - bar[i] * 229u / 255; // (ink: 26, not quite black)
            all[i] = 0xff000000u | v << 16 | v << 8 | v;
        }
        std::copy(rgba.begin(), rgba.end(), all.begin() + static_cast<ptrdiff_t>(bar.size()));
        bytes = photo::Png(all, w, h + barH);
    }
    return Write(bytes, to, gif);
}

std::shared_ptr<Job> Start(const fs::path& from, const std::string& text)
{
    return Run(from, "caption", [from, text] { return Make(from, text); });
}

} // namespace caption
