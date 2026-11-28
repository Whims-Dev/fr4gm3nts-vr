#include "preview_window.h"

#include "log.h"

#include <windowsx.h>

#include <condition_variable>

using Microsoft::WRL::ComPtr;

namespace fvr {

namespace {

constexpr wchar_t kClassName[] = L"FragmentsVRPreview";
constexpr wchar_t kTitle[] =
    L"FragmentsVR preview  |  right-drag: look   WASD: move   Q/E: down/up   Shift: fast   R: reset";

// The swap chain must use a non-sRGB format from the same family as SteamVR's
// backbuffer so CopyResource can move the bytes across unchanged.
DXGI_FORMAT SwapFormatFor(DXGI_FORMAT src)
{
    switch (src) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
        return DXGI_FORMAT_R10G10B10A2_UNORM;
    default:
        return DXGI_FORMAT_UNKNOWN;
    }
}

} // namespace

bool PreviewWindow::Start(uint32_t imageWidth, uint32_t imageHeight)
{
    std::mutex m;
    std::condition_variable cv;
    bool ready = false;

    m_stopping = false;
    m_thread = std::thread([this, imageWidth, imageHeight, &m, &cv, &ready] {
        // Signal the creator as soon as the window exists (or failed to).
        struct Notify {
            std::mutex& m; std::condition_variable& cv; bool& ready;
            ~Notify() { std::lock_guard l(m); ready = true; cv.notify_one(); }
        };
        {
            Notify n{ m, cv, ready };
            WNDCLASSEXW wc{ sizeof(wc) };
            wc.lpfnWndProc = &PreviewWindow::WndProc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
            wc.lpszClassName = kClassName;
            RegisterClassExW(&wc); // fails harmlessly if already registered

            // Half-size window with the same aspect as the streamed image.
            RECT r{ 0, 0, static_cast<LONG>(imageWidth / 2), static_cast<LONG>(imageHeight / 2) };
            AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
            HWND hwnd = CreateWindowExW(0, kClassName, kTitle, WS_OVERLAPPEDWINDOW,
                CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top,
                nullptr, nullptr, wc.hInstance, this);
            if (!hwnd) {
                Log("preview window creation failed (%lu)", GetLastError());
                return;
            }
            ShowWindow(hwnd, SW_SHOWNOACTIVATE);
            m_hwnd = hwnd;
        }

        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        m_hwnd = nullptr;
    });

    std::unique_lock l(m);
    cv.wait(l, [&] { return ready; });
    return m_hwnd.load() != nullptr;
}

void PreviewWindow::Stop()
{
    m_stopping = true;
    {
        // Swap chain has to go before its window does.
        std::lock_guard l(m_swapMutex);
        m_swapChain.Reset();
    }
    if (HWND hwnd = m_hwnd.load())
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
    if (m_thread.joinable())
        m_thread.join();
}

void PreviewWindow::Show(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* frame)
{
    HWND hwnd = m_hwnd.load();
    if (!hwnd || m_stopping || IsIconic(hwnd))
        return;

    D3D11_TEXTURE2D_DESC desc;
    frame->GetDesc(&desc);
    const DXGI_FORMAT swapFormat = SwapFormatFor(desc.Format);

    std::lock_guard l(m_swapMutex);
    if (swapFormat == DXGI_FORMAT_UNKNOWN) {
        if (!m_loggedFormatProblem) {
            Log("preview can't display backbuffer format %d", static_cast<int>(desc.Format));
            m_loggedFormatProblem = true;
        }
        return;
    }

    if (!m_swapChain || m_swapWidth != desc.Width || m_swapHeight != desc.Height || m_swapFormat != swapFormat) {
        m_swapChain.Reset();

        ComPtr<IDXGIDevice> dxgiDevice;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory;
        if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgiDevice))) ||
            FAILED(dxgiDevice->GetAdapter(&adapter)) ||
            FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))))
            return;

        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Width = desc.Width;
        sd.Height = desc.Height;
        sd.Format = swapFormat;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 2;
        sd.Scaling = DXGI_SCALING_STRETCH; // DXGI scales the full-res frame to the window
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;

        HRESULT hr = factory->CreateSwapChainForHwnd(device, hwnd, &sd, nullptr, nullptr, &m_swapChain);
        if (FAILED(hr)) {
            Log("preview swap chain creation failed (0x%08lx)", static_cast<unsigned long>(hr));
            return;
        }
        factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
        m_swapWidth = desc.Width;
        m_swapHeight = desc.Height;
        m_swapFormat = swapFormat;
        Log("preview showing %ux%u frames (format %d)", desc.Width, desc.Height, static_cast<int>(desc.Format));
    }

    ComPtr<ID3D11Texture2D> back;
    if (FAILED(m_swapChain->GetBuffer(0, IID_PPV_ARGS(&back))))
        return;
    context->CopyResource(back.Get(), frame);
    // Never let the preview stall SteamVR's compositor.
    m_swapChain->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
}

PreviewWindow::Input PreviewWindow::ConsumeInput()
{
    std::lock_guard l(m_inputMutex);
    Input out = m_input;
    out.keys = m_keys.load();
    m_input.mouseDx = 0.0f;
    m_input.mouseDy = 0.0f;
    m_input.reset = false;
    return out;
}

void PreviewWindow::SetKey(WPARAM vk, bool down)
{
    uint32_t bit = 0;
    switch (vk) {
    case 'W': bit = KeyForward; break;
    case 'S': bit = KeyBack; break;
    case 'A': bit = KeyLeft; break;
    case 'D': bit = KeyRight; break;
    case 'Q': bit = KeyDown; break;
    case 'E': bit = KeyUp; break;
    case VK_SHIFT: bit = KeyFast; break;
    case 'R':
        if (down) {
            std::lock_guard l(m_inputMutex);
            m_input.reset = true;
        }
        return;
    default: return;
    }
    if (down)
        m_keys |= bit;
    else
        m_keys &= ~bit;
}

LRESULT CALLBACK PreviewWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto* self = reinterpret_cast<PreviewWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    return self ? self->HandleMessage(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT PreviewWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CLOSE:
        if (!m_stopping) {
            // Closing by hand just tucks it away; it lives as long as SteamVR does.
            ShowWindow(hwnd, SW_MINIMIZE);
            return 0;
        }
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;

    case WM_RBUTTONDOWN:
        m_dragging = true;
        m_lastMouse = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        SetCapture(hwnd);
        return 0;
    case WM_RBUTTONUP:
        m_dragging = false;
        ReleaseCapture();
        return 0;
    case WM_MOUSEMOVE:
        if (m_dragging) {
            POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            std::lock_guard l(m_inputMutex);
            m_input.mouseDx += static_cast<float>(p.x - m_lastMouse.x);
            m_input.mouseDy += static_cast<float>(p.y - m_lastMouse.y);
            m_lastMouse = p;
        }
        return 0;

    case WM_KEYDOWN:
        SetKey(wp, true);
        return 0;
    case WM_KEYUP:
        SetKey(wp, false);
        return 0;
    case WM_KILLFOCUS:
        m_keys = 0;
        m_dragging = false;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace fvr
