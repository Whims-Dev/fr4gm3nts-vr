// Color emoji for ImGui: a font loader (ImGui 1.92's per-source FontLoader) that draws Segoe UI Emoji's glyphs
// in color with DirectWrite + Direct2D. stb_truetype only knows outlines, so emoji came out as flat silhouettes,
// and before ImWchar went 32-bit they didn't come out at all (names, notifications and Discord are full of them).
//
// It only answers for emoji code points, and sits right after the main font, so letters stay Segoe UI and other
// symbols still go to the fallbacks. Variation selectors, joiners, skin tones and tags draw as nothing: without
// text shaping a family emoji shows its people side by side, and a toned hand shows the default yellow one.
#include "emoji_font.h"
#include "panel.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <windows.h>
#include <d2d1_1.h>
#include <dwrite_2.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <vector>

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "windowscodecs.lib")

using Microsoft::WRL::ComPtr;

namespace {

// Glyph index we hand out for the invisible joiners (past every real glyph).
constexpr int kInvisible = 0x7FFFFFF0;

struct Shared
{
    ComPtr<IDWriteFactory2> dwrite;
    ComPtr<ID2D1Factory1> d2d;
    ComPtr<IWICImagingFactory> wic;
    bool tried = false;
    bool Ready()
    {
        if (!tried) {
            tried = true;
            if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory2), reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))))
                dwrite.Reset();
            if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), nullptr, reinterpret_cast<void**>(d2d.GetAddressOf()))))
                d2d.Reset();
            CoInitializeEx(nullptr, COINIT_MULTITHREADED); // (as the panel's other WIC users; fonts are set up before any of them)
            if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))))
                wic.Reset();
        }
        return dwrite && d2d && wic;
    }
};
Shared g_shared;

struct Source
{
    ComPtr<IDWriteFontFace> face;
    DWRITE_FONT_METRICS metrics{};
    UINT16 glyphCount = 0;
};

bool Invisible(unsigned c)
{
    return (c >= 0xFE00 && c <= 0xFE0F) || c == 0x200D || c == 0x20E3 || (c >= 0x1F3FB && c <= 0x1F3FF) || (c >= 0xE0020 && c <= 0xE007F);
}

// Code points we draw (when the font has them). The rest of these blocks' symbols fall through to the next font.
bool EmojiRange(unsigned c)
{
    return (c >= 0x1F000 && c <= 0x1FAFF) || (c >= 0x2600 && c <= 0x27BF) || c == 0x231A || c == 0x231B || c == 0x2328 || c == 0x23CF ||
           (c >= 0x23E9 && c <= 0x23FA) || c == 0x2934 || c == 0x2935 || (c >= 0x2B05 && c <= 0x2B07) || c == 0x2B1B || c == 0x2B1C ||
           c == 0x2B50 || c == 0x2B55 || c == 0x3030 || c == 0x303D || c == 0x3297 || c == 0x3299;
}

// Emoji at the same em size as Segoe UI at this ImGui size (ImGui sizes a font by ascent + descent: 2724/2048 em).
float EmSize(const ImFontBaked* baked) { return baked->Size * (2048.0f / 2724.0f); }

bool LoaderInit(ImFontAtlas*) { return true; }
void LoaderShutdown(ImFontAtlas*) {}

bool FontSrcInit(ImFontAtlas*, ImFontConfig* src)
{
    if (!g_shared.Ready()) {
        panel::Log("emoji: DirectWrite/Direct2D/WIC not available (%d %d %d)", g_shared.dwrite != nullptr, g_shared.d2d != nullptr, g_shared.wic != nullptr);
        return false;
    }
    ComPtr<IDWriteFontFile> file;
    if (FAILED(g_shared.dwrite->CreateFontFileReference(L"C:\\Windows\\Fonts\\seguiemj.ttf", nullptr, &file)))
        return false;
    auto* s = IM_NEW(Source)();
    if (FAILED(g_shared.dwrite->CreateFontFace(DWRITE_FONT_FACE_TYPE_TRUETYPE, 1, file.GetAddressOf(), 0, DWRITE_FONT_SIMULATIONS_NONE, &s->face))) {
        IM_DELETE(s);
        return false;
    }
    s->face->GetMetrics(&s->metrics);
    s->glyphCount = s->face->GetGlyphCount();
    src->FontLoaderData = s;
    static bool logged = false;
    if (!logged)
        panel::Log("emoji: color emoji ready (%u glyphs)", s->glyphCount), logged = true;
    return true;
}

void FontSrcDestroy(ImFontAtlas*, ImFontConfig* src)
{
    IM_DELETE(static_cast<Source*>(src->FontLoaderData));
    src->FontLoaderData = nullptr;
}

int GlyphIndex(ImFontAtlas*, ImFontConfig* src, ImWchar codepoint)
{
    const auto* s = static_cast<Source*>(src->FontLoaderData);
    const unsigned c = static_cast<unsigned>(codepoint);
    if (!s)
        return 0;
    if (Invisible(c))
        return kInvisible;
    if (!EmojiRange(c))
        return 0;
    UINT32 cp = c;
    UINT16 index = 0;
    if (FAILED(s->face->GetGlyphIndices(&cp, 1, &index)))
        return 0;
    return index;
}

bool ContainsGlyph(ImFontAtlas*, ImFontConfig* src, int glyph)
{
    const auto* s = static_cast<Source*>(src->FontLoaderData);
    return s && (glyph == kInvisible || (glyph > 0 && glyph < s->glyphCount));
}

bool BakedInit(ImFontAtlas*, ImFontConfig*, ImFontBaked*, void*) { return true; }
void BakedDestroy(ImFontAtlas*, ImFontConfig*, ImFontBaked*, void*) {}

bool LoadGlyph(ImFontAtlas* atlas, ImFontConfig* src, ImFontBaked* baked, void*, int glyph, ImFontGlyph* out, float* outAdvance)
{
    auto* s = static_cast<Source*>(src->FontLoaderData);
    if (glyph == kInvisible) {
        if (outAdvance)
            *outAdvance = 0;
        else
            out->AdvanceX = 0, out->Visible = false;
        return true;
    }
    const float density = src->RasterizerDensity * baked->RasterizerDensity;
    const float em = EmSize(baked);
    const UINT16 index = static_cast<UINT16>(glyph);
    DWRITE_GLYPH_METRICS gm{};
    if (FAILED(s->face->GetDesignGlyphMetrics(&index, 1, &gm)))
        return false;
    const float unit = em / s->metrics.designUnitsPerEm;
    const float advance = gm.advanceWidth * unit;
    if (outAdvance) {
        *outAdvance = advance;
        return true;
    }
    out->AdvanceX = advance;

    // Draw it in a box from the font's ascent to its descent, a pixel spare on each side.
    const float px = em * density, upx = px / s->metrics.designUnitsPerEm;
    const int pad = 1;
    const int w = static_cast<int>(std::ceil(gm.advanceWidth * upx)) + pad * 2;
    const float ascent = s->metrics.ascent * upx;
    const int h = static_cast<int>(std::ceil((s->metrics.ascent + s->metrics.descent) * upx)) + pad * 2;
    if (w <= pad * 2 || h <= pad * 2)
        return true;

    ComPtr<IWICBitmap> bitmap;
    ComPtr<ID2D1RenderTarget> rt;
    const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(g_shared.wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap)) ||
        FAILED(g_shared.d2d->CreateWicBitmapRenderTarget(bitmap.Get(), props, &rt)))
        return false;
    rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    const D2D1_POINT_2F origin = D2D1::Point2F(static_cast<float>(pad), pad + ascent);
    DWRITE_GLYPH_RUN run{};
    run.fontFace = s->face.Get();
    run.fontEmSize = px;
    run.glyphCount = 1;
    run.glyphIndices = &index;
    rt->BeginDraw();
    rt->Clear(D2D1::ColorF(0, 0, 0, 0));
    ComPtr<IDWriteColorGlyphRunEnumerator> layers;
    bool colored = false;
    if (SUCCEEDED(g_shared.dwrite->TranslateColorGlyphRun(origin.x, origin.y, &run, nullptr, DWRITE_MEASURING_MODE_NATURAL, nullptr, 0, &layers)) && layers) {
        colored = true;
        BOOL more = FALSE;
        while (SUCCEEDED(layers->MoveNext(&more)) && more) {
            const DWRITE_COLOR_GLYPH_RUN* layer = nullptr;
            if (FAILED(layers->GetCurrentRun(&layer)))
                break;
            const D2D1_COLOR_F c = layer->paletteIndex == 0xFFFF ? D2D1::ColorF(1, 1, 1, 1)
                                                                 : D2D1::ColorF(layer->runColor.r, layer->runColor.g, layer->runColor.b, layer->runColor.a);
            ComPtr<ID2D1SolidColorBrush> brush;
            if (SUCCEEDED(rt->CreateSolidColorBrush(c, &brush)))
                rt->DrawGlyphRun(D2D1::Point2F(layer->baselineOriginX, layer->baselineOriginY), &layer->glyphRun, brush.Get());
        }
    } else { // no color layers: white, tinted by ImGui like text
        ComPtr<ID2D1SolidColorBrush> brush;
        if (SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &brush)))
            rt->DrawGlyphRun(origin, &run, brush.Get());
    }
    if (FAILED(rt->EndDraw()))
        return false;

    std::vector<uint32_t> pixels(static_cast<size_t>(w) * h);
    if (FAILED(bitmap->CopyPixels(nullptr, w * 4, static_cast<UINT>(pixels.size() * 4), reinterpret_cast<BYTE*>(pixels.data()))))
        return false;
    for (uint32_t& p : pixels) { // premultiplied BGRA -> straight RGBA (ImGui's layout: R in the low byte)
        const uint32_t a = p >> 24;
        uint32_t b = p & 0xFF, g = (p >> 8) & 0xFF, r = (p >> 16) & 0xFF;
        if (a > 0 && a < 255)
            r = std::min(255u, r * 255 / a), g = std::min(255u, g * 255 / a), b = std::min(255u, b * 255 / a);
        p = r | (g << 8) | (b << 16) | (a << 24);
    }

    const ImFontAtlasRectId pack = ImFontAtlasPackAddRect(atlas, w, h);
    if (pack == ImFontAtlasRectId_Invalid)
        return false;
    ImTextureRect* r = ImFontAtlasPackGetRect(atlas, pack);
    const float x0 = -pad / density, y0 = baked->Ascent - (pad + ascent) / density;
    out->X0 = x0;
    out->Y0 = y0;
    out->X1 = x0 + w / density;
    out->Y1 = y0 + h / density;
    out->Visible = true;
    out->Colored = colored;
    out->PackId = pack;
    ImFontAtlasBakedSetFontGlyphBitmap(atlas, baked, src, out, r, reinterpret_cast<const unsigned char*>(pixels.data()), ImTextureFormat_RGBA32, w * 4);
    return true;
}

} // namespace

const ImFontLoader* EmojiFontLoader()
{
    static ImFontLoader loader = [] {
        ImFontLoader l;
        l.Name = "DirectWrite color emoji";
        l.LoaderInit = LoaderInit;
        l.LoaderShutdown = LoaderShutdown;
        l.FontSrcInit = FontSrcInit;
        l.FontSrcDestroy = FontSrcDestroy;
        l.FontSrcGetGlyphIndexFromCodepoint = GlyphIndex;
        l.FontSrcContainsGlyph = ContainsGlyph;
        l.FontBakedInit = BakedInit;
        l.FontBakedDestroy = BakedDestroy;
        l.FontBakedLoadGlyph = LoadGlyph;
        return l;
    }();
    return &loader;
}
