#pragma once

#include "jitter_buffer.h"

#include <fvr_protocol.h>

#include <aaudio/AAudio.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <vector>

struct android_app;

namespace fvr {

// Game sound from the PC, played through the headset's speakers. A small jitter buffer
// (jitter_buffer.h) absorbs Wi-Fi timing wobble and clock drift without cutting sound out.
class AudioPlayer
{
public:
    void Push(const proto::AudioPacketHeader& header, const int16_t* samples); // network thread
    void Stop();
    void LogStats();

private:
    bool Open(uint32_t rate);
    static aaudio_data_callback_result_t OnData(AAudioStream* s, void* self, void* data, int32_t frames);
    static void OnError(AAudioStream* s, void* self, aaudio_result_t error);

    std::mutex m_mutex;
    AAudioStream* m_stream = nullptr;
    uint32_t m_rate = 0;
    std::atomic<bool> m_needsReopen{ false };
    JitterBuffer m_buffer; // written under m_mutex (Push), read lock-free by the device callback
    uint32_t m_packets = 0;
    uint32_t m_lost = 0;
    uint32_t m_nextSequence = 0;
};

// The headset microphone, recorded and sent to the PC in 10 ms packets.
class MicRecorder
{
public:
    using Sender = std::function<void(const uint8_t* packet, size_t size)>;
    bool Start(Sender send, proto::MicMode mode); // needs RECORD_AUDIO permission
    void Stop();
    bool IsRunning() const { return m_stream != nullptr; }
    proto::MicMode Mode() const { return m_mode; } // as last asked for in Start
    // The stream reported an error, or delivered nothing for 2 s: Stop it so it's opened again.
    // (Seen 2026-12-07: Android still listed the recording as active, but no data came, and the
    // mic stayed silent until the app restarted.)
    bool Stalled() const;
    void LogLevels(); // average / peak level and clipping since the last call

private:
    static aaudio_data_callback_result_t OnData(AAudioStream* s, void* self, void* data, int32_t frames);
    static void OnError(AAudioStream* s, void* self, aaudio_result_t error);

    std::atomic<bool> m_failed{ false };
    std::atomic<uint64_t> m_lastDataUs{ 0 }; // last data callback (or Start), NowUs()

    // Level meter (audio thread writes, LogLevels reads and resets).
    std::atomic<uint64_t> m_sumSquares{ 0 };
    std::atomic<uint64_t> m_samples{ 0 };
    std::atomic<uint32_t> m_peak{ 0 };
    std::atomic<uint32_t> m_clipped{ 0 };
    std::atomic<uint64_t> m_loudSamples{ 0 }; // above -30 dBFS, i.e. speech rather than room noise

    AAudioStream* m_stream = nullptr;
    proto::MicMode m_mode = proto::MicMode::VoiceCall;
    Sender m_send;
    std::vector<int16_t> m_pending;
    uint32_t m_sequence = 0;
    uint32_t m_rate = proto::kAudioRate;
};

// Android runtime permissions, called from the native app thread through JNI.
bool HasPermission(android_app* app, const char* permission);
void RequestPermissions(android_app* app, const std::vector<const char*>& permissions); // one prompt

// Headset battery, 0..1 (false if unknown). No permission needed.
bool ReadBattery(android_app* app, float* level, bool* charging);

// The current Wi-Fi link: speed (Mbps), frequency (MHz), signal (dBm). False if unknown.
bool ReadWifi(android_app* app, float* linkMbps, float* frequencyMhz, float* rssiDbm);

// Keeps Wi-Fi in low-latency mode (no power save, no background scans) while held.
// Returns the lock to pass to ReleaseWifiLock, or null if it couldn't be taken.
void* AcquireWifiLock(android_app* app);
void ReleaseWifiLock(android_app* app, void* lock);

} // namespace fvr
