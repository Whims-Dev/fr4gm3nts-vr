#pragma once

#include "config.h"
#include "video_encoder.h"

#include <openvr_driver.h>

#include <d3d11_4.h>
#include <wrl/client.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace fvr {

class PreviewWindow;

// Receives SteamVR's final composited frame for each refresh and turns it into video.
// The frame already contains the game, the SteamVR dashboard and any Steam overlay
// popups (such as purchase confirmations), side by side for both eyes.
//
//   SteamVR present thread:  shared backbuffer --copy--> slot texture --> queue
//   encoder thread:          newest queued slot --NVENC/AMF--> HEVC access unit --> callback / recording
//
// The present thread never waits for the encoder; if encoding falls behind, the
// oldest unencoded frames are dropped so latency doesn't pile up.
class FrameSink
{
public:
    using FrameCallback = std::function<void(const EncodedFrame&)>;

    bool Init(const Config& config);
    void Shutdown();

    // LUID of the GPU we opened. SteamVR must composite on the same GPU so the
    // shared backbuffer can be opened here without a cross-adapter copy.
    uint64_t AdapterLuid() const { return m_adapterLuid; }

    void SetPreview(PreviewWindow* preview) { m_preview = preview; }

    // Receives every encoded frame on the encoder thread (the network sender hooks in here).
    void SetFrameCallback(FrameCallback cb);

    // Changes the encoder's bitrate before its next frame (any thread).
    void SetBitrate(uint32_t bitsPerSecond) { m_pendingBitrate = bitsPerSecond; }

    // Next encoded frame will be a keyframe (a receiver joined or lost data).
    void RequestKeyframe() { m_keyframeRequested = true; }

    // The headset isn't showing our picture (its own menu / boundary editor / asleep): skip
    // encoding until it's back, then start with a keyframe (any thread).
    void SetPaused(bool paused)
    {
        if (m_paused.exchange(paused) && !paused)
            m_keyframeRequested = true;
    }
    bool Paused() const { return m_paused.load(); }

    // Writes the next `seconds` of video to a .h265 file. Returns the path, or an error message.
    std::string StartRecording(double seconds);

    // One-line human-readable status for logs and debug requests.
    std::string StatusLine();

    // key=value lines for the settings panel (latest ~2 s window).
    std::string StatsLines();
    double LastEncodeMs(); // average over the latest ~2 s window

    // Direct mode: the compositor draws each frame into a free encoder slot texture
    // (RGBA8, width x height), then hands it over with the matching tracking timestamp.
    // BeginFrame returns nullptr if the encoder is still busy with every slot.
    ID3D11Texture2D* BeginFrame(uint32_t width, uint32_t height, int* slotIndex);
    void EndFrame(int slotIndex, uint64_t frameId, uint64_t trackingTimeUs, const uint16_t foveaCenter[4]);

    ID3D11Device* Device() const { return m_device.Get(); }
    ID3D11DeviceContext* Context() const { return m_context.Get(); }

private:
    // One being drawn into while the other is encoded. Encoding (~6-9 ms) fits in a frame
    // (11 ms at 90 Hz); a third full-size frame would only cost ~23 MB of VRAM.
    static constexpr int kSlotCount = 2;
    enum SlotState : int { SlotFree = 0, SlotQueued = 1, SlotEncoding = 2 };

    struct Slot
    {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        Microsoft::WRL::ComPtr<ID3D11Query> copyDone; // (used when the GPU fence isn't available)
        uint64_t copyFenceValue = 0;                    // m_copyFence reaches this when the copy is done
        std::atomic<int> state{ SlotFree };
        uint64_t frameId = 0;
        double presentTime = 0.0;
        uint64_t trackingTimeUs = 0;
        uint16_t foveaCenter[4] = {};
    };


    bool EnsureSlots(const D3D11_TEXTURE2D_DESC& desc);
    void EncodeThreadMain();
    void HandleRecording(const EncodedFrame& frame);
    void LogStatsIfDue();
    void UpdateFrameBudget(double presentTime);

    Config m_config;

    Microsoft::WRL::ComPtr<ID3D11Device> m_device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_context;
    // The present thread signals this after each frame's copy; the encoder thread sleeps on an
    // event until it's reached, instead of spinning on a query while the GPU is behind.
    Microsoft::WRL::ComPtr<ID3D11Fence> m_copyFence;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext4> m_context4;
    uint64_t m_copyFenceValue = 0; // (present thread)
    HANDLE m_copyFenceEvent = nullptr; // (encoder thread)
    uint64_t m_adapterLuid = 0;


    Slot m_slots[kSlotCount];
    uint32_t m_slotWidth = 0;
    uint32_t m_slotHeight = 0;
    DXGI_FORMAT m_slotFormat = DXGI_FORMAT_UNKNOWN;
    int m_nextSlot = 0;
    std::atomic<bool> m_encoderFailed{ false };

    std::unique_ptr<VideoEncoder> m_encoder; // null until the first frame (or when none works)
    uint32_t m_gpuVendor = 0;
    std::atomic<const char*> m_encoderName{ "none" }; // "NVENC" / "AMF" (static strings)
    std::thread m_encodeThread;
    std::atomic<bool> m_running{ false };
    std::mutex m_queueMutex;
    std::condition_variable m_queueCv;
    std::deque<int> m_queue;
    std::atomic<bool> m_keyframeRequested{ true };
    std::atomic<bool> m_paused{ false };
    std::atomic<uint32_t> m_pendingBitrate{ 0 };

    // Bits per frame follow the game's real frame rate (like ALVR's "adapt to framerate"): the
    // encoder is set up for the headset's refresh rate, so when the game only delivers 30 fps
    // each frame would get a third of the link. The average Mbps stays at the target; each
    // frame gets refresh/fps times the bits, up to kMaxBudgetScale. Encoder thread only.
    static constexpr double kMaxBudgetScale = 3.0;
    uint32_t m_targetBitrate = 0;        // what the link should carry (settings / auto bitrate)
    double m_budgetScale = 1.0;          // applied: encoder bitrate = target * scale
    double m_lastFramePresent = 0.0;
    double m_intervals[5] = {};          // recent present-to-present gaps of encoded frames
    int m_intervalCount = 0, m_intervalPos = 0;
    double m_scaleUpSince = 0.0;         // when a bigger budget was first wanted
    double m_lastBudgetLog = 0.0;
    std::atomic<float> m_lastBudgetScale{ 1.0f }; // for the panel

    std::mutex m_callbackMutex;
    FrameCallback m_callback;

    PreviewWindow* m_preview = nullptr;

    // Recording (encoder thread writes, control thread starts).
    std::mutex m_recordMutex;
    FILE* m_recordFile = nullptr;
    std::string m_recordPath;
    double m_recordEnd = 0.0;
    bool m_recordStarted = false; // waiting for a keyframe before writing
    uint64_t m_recordFrames = 0;
    uint64_t m_recordBytes = 0;

    // Stats, reset every 10 s. Present-thread and encoder-thread counters are atomics.
    std::atomic<uint64_t> m_presented{ 0 };
    std::atomic<uint64_t> m_droppedMutex{ 0 };
    std::atomic<uint64_t> m_droppedBusy{ 0 };
    std::atomic<uint64_t> m_droppedStale{ 0 };
    std::atomic<uint64_t> m_encoded{ 0 };
    std::atomic<uint64_t> m_encodedBytes{ 0 };
    std::atomic<uint64_t> m_keyframes{ 0 };
    std::atomic<uint64_t> m_encodeMicrosTotal{ 0 };
    std::atomic<uint64_t> m_encodeMicrosMax{ 0 };
    std::atomic<uint64_t> m_latencyMicrosTotal{ 0 }; // present -> encoded
    double m_statsStart = 0.0;
    std::mutex m_statsMutex;
    std::string m_lastStatus = "no frames yet";
    double m_lastEncodeMs = 0.0;
    double m_lastEncodeFps = 0.0;
    double m_lastPresentFps = 0.0;
    uint64_t m_lastKeyframes = 0;
    double m_lastFrameWaitMs = 0.0;   // present -> encoder start: waiting on the GPU
    uint64_t m_lastSkipped = 0;       // frames dropped because every slot was busy
    std::atomic<uint64_t> m_skippedTotal{ 0 }; // all frames dropped on the PC since the driver started
    const char* m_gpuPriority = "unchanged";
    int m_windowsSinceLog = 0;
};

} // namespace fvr
