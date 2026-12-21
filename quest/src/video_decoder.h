#pragma once

#include "net_client.h"

#include <android/hardware_buffer.h>
#include <media/NdkImageReader.h>
#include <media/NdkMediaCodec.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace fvr {

// Hardware HEVC decoding (Android MediaCodec) straight into GPU-readable buffers:
// the decoder renders into an AImageReader, and the renderer samples those buffers
// as textures. Pixels never touch the CPU.
class VideoDecoder
{
public:
    struct Image
    {
        AHardwareBuffer* buffer = nullptr;
        uint32_t frameIndex = 0;
        uint64_t trackingTimeUs = 0;
        uint16_t foveaCenter[4] = {}; // how this picture was packed (all 0 = StreamConfig's)
        int acquireFence = -1;        // with fences on: wait for this before sampling (caller owns it)
    };

    // `requestKeyframe` is called when the decoder needs a fresh start.
    bool Start(uint32_t width, uint32_t height, std::function<void()> requestKeyframe);
    void Stop();
    bool IsStarted() const { return m_reader != nullptr; }
    uint32_t Width() const { return m_width; }
    uint32_t Height() const { return m_height; }

    // Network thread.
    void Submit(ReceivedFrame&& frame);

    // Render thread: newest decoded picture, if a new one arrived since the last call.
    // The returned buffer stays valid until the next successful call.
    bool AcquireLatest(Image* out);

    // Test switches (2026-12-07, the left-eye seam): how many pictures are kept before one is
    // handed back to the decoder (default 3), and whether the handoff uses GPU fences: the
    // newest picture's "finished writing" fence is waited on by the GPU, and old ones go back
    // with the fence of the last frame drawn (SetDrawFence) instead of at once.
    void SetHold(int n) { m_hold = n < 1 ? 1 : n > 4 ? 4 : n; }
    void SetFences(bool on) { m_fences = on; }
    bool Fences() const { return m_fences; }
    void SetDrawFence(int fd); // taken over; signals when the last frame's drawing is done

    // Recent average time from handing a frame to the decoder to the decoded picture (any thread).
    float DecodeMs() const { return m_decodeMsAvg.load(); }

private:
    void ThreadMain();
    bool ConfigureFromKeyframe(const ReceivedFrame& keyframe);
    void ReleaseCodec();

    uint32_t m_width = 0;
    uint32_t m_height = 0;
    std::function<void()> m_requestKeyframe;

    AImageReader* m_reader = nullptr;
    ANativeWindow* m_window = nullptr;
    AMediaCodec* m_codec = nullptr;
    std::vector<uint8_t> m_csd; // parameter sets the running codec was configured with
    // Pictures we've shown, newest last. The GPU runs a frame or so behind, so one is only
    // handed back to the decoder (which then writes the next picture into it) once newer
    // ones have been on screen for a couple of frames; handing it back at once let the
    // decoder overwrite a picture the GPU was still reading (a torn, color-fringed seam).
    std::deque<AImage*> m_heldImages;
    int m_hold = 3;
    bool m_fences = false;
    int m_drawFence = -1;

    std::thread m_thread;
    std::atomic<bool> m_running{ false };
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::deque<ReceivedFrame> m_queue;
    bool m_needKeyframe = false; // (under m_mutex) a frame went missing: drop P-frames until a keyframe

    // frameIndex -> tracking timestamp, for pictures in flight through the decoder.
    static constexpr int kMetaRing = 64;
    std::mutex m_metaMutex;
    uint32_t m_metaIndex[kMetaRing] = {};
    uint64_t m_metaTracking[kMetaRing] = {};
    uint16_t m_metaFovea[kMetaRing][4] = {};

    // Stats.
    uint64_t m_statsStartUs = 0;
    uint32_t m_decoded = 0;
    uint64_t m_decodeLatencyUsTotal = 0;
    std::atomic<float> m_decodeMsAvg{ 0.0f };
    uint64_t m_submitTimeUs[kMetaRing] = {};
};

} // namespace fvr
