#pragma once

#include <d3d11.h>
#include <dxgi1_2.h>
#include <windows.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <thread>

namespace fvr {

// A desktop window inside vrserver.exe that mirrors exactly what will be streamed to
// the headset, and doubles as a stand-in headset: right-drag to look around,
// WASD/QE to move. Lets the whole PC side be tested with no headset attached.
class PreviewWindow
{
public:
    enum Key : uint32_t
    {
        KeyForward = 1 << 0,
        KeyBack = 1 << 1,
        KeyLeft = 1 << 2,
        KeyRight = 1 << 3,
        KeyDown = 1 << 4,
        KeyUp = 1 << 5,
        KeyFast = 1 << 6,
    };

    struct Input
    {
        float mouseDx = 0.0f; // pixels since last call, while right button held
        float mouseDy = 0.0f;
        uint32_t keys = 0;    // bitmask of Key
        bool reset = false;   // R pressed since last call
    };

    bool Start(uint32_t imageWidth, uint32_t imageHeight);
    void Stop();

    // Called on SteamVR's present thread with the composited frame.
    void Show(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* frame);

    // Drains accumulated input (called by the simulated head tracker).
    Input ConsumeInput();

private:
    void ThreadMain(uint32_t width, uint32_t height);
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    void SetKey(WPARAM vk, bool down);

    std::thread m_thread;
    std::atomic<HWND> m_hwnd{ nullptr };
    std::atomic<bool> m_stopping{ false };

    std::mutex m_swapMutex;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> m_swapChain;
    UINT m_swapWidth = 0;
    UINT m_swapHeight = 0;
    DXGI_FORMAT m_swapFormat = DXGI_FORMAT_UNKNOWN;
    bool m_loggedFormatProblem = false;

    std::mutex m_inputMutex;
    Input m_input;
    bool m_dragging = false;
    POINT m_lastMouse{};
    std::atomic<uint32_t> m_keys{ 0 };
};

} // namespace fvr
