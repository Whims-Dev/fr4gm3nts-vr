#pragma once

// Game sound between the network thread (Write) and the audio device's callback (Read): one writer,
// one reader, no lock, so the callback never waits and never plays a gap because the other side is busy.
//
// Wi-Fi delivers sound in bunches and the PC's and headset's clocks drift apart, so the amount buffered
// wanders. Instead of cutting sound out when it runs long (an audible click), Read plays slightly faster
// or slower (at most kMaxAdjust, blending between neighbouring samples) to steer it back to the target.
// Only a far-off buffer (over kHardMax: a long stall then a flood) is jumped back, and that is counted.
// Plain C++ (no Android), so tools/test_jitter_buffer.cpp can run it on the PC.

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <vector>

namespace fvr {

class JitterBuffer
{
public:
    static constexpr double kTargetSeconds = 0.04;  // aimed for, and buffered before (re)starting
    static constexpr double kHardMax = 0.25;        // above this, jump back to the target (counted as a skip)
    static constexpr double kMaxAdjust = 0.005;     // at most 0.5% faster / slower (about 9 cents: not heard)
    static constexpr double kAdjustPerSecond = 0.15; // speed change per second of buffer error (30 ms over: 0.45%)

    // Only while no Read/Write can run (the device stream is closed).
    void Reset(uint32_t rate)
    {
        m_rate = rate;
        m_ring.assign(static_cast<size_t>(rate) / 2 * 2, 0); // 0.5 s of stereo
        m_capacity = m_ring.size() / 2;
        m_written.store(0);
        m_readPos.store(0);
        m_frac = 0.0;
        m_primed = false;
    }

    // Writer thread. Frames that don't fit (the reader has stalled for 0.5 s) are dropped and counted.
    void Write(const int16_t* stereo, uint32_t frames)
    {
        if (m_capacity == 0)
            return;
        const uint64_t w = m_written.load(std::memory_order_relaxed);
        const uint64_t r = m_readPos.load(std::memory_order_acquire);
        const uint64_t room = m_capacity - std::min<uint64_t>(w - r, m_capacity);
        const uint32_t n = static_cast<uint32_t>(std::min<uint64_t>(frames, room));
        for (uint32_t i = 0; i < n; ++i) {
            const size_t at = static_cast<size_t>((w + i) % m_capacity);
            m_ring[at * 2] = stereo[i * 2];
            m_ring[at * 2 + 1] = stereo[i * 2 + 1];
        }
        if (n < frames)
            m_overflows.fetch_add(frames - n, std::memory_order_relaxed);
        m_written.store(w + n, std::memory_order_release);
    }

    // Reader (audio callback). Always fills `frames` frames (silence where there is no sound).
    void Read(int16_t* out, uint32_t frames)
    {
        std::memset(out, 0, static_cast<size_t>(frames) * 4);
        if (m_capacity == 0)
            return;
        uint64_t r = m_readPos.load(std::memory_order_relaxed);
        const uint64_t w = m_written.load(std::memory_order_acquire);
        const double target = kTargetSeconds * m_rate;
        double avail = static_cast<double>(w - r) - m_frac;

        if (!m_primed) {
            if (avail < target)
                return; // (re)buffering
            m_primed = true;
            m_fadeIn = 64; // start softly after silence
        }
        if (avail > kHardMax * m_rate) { // a stall then a flood: too far to steer back smoothly
            r = w - static_cast<uint64_t>(target);
            m_frac = 0.0;
            avail = target;
            m_skips.fetch_add(1, std::memory_order_relaxed);
            m_fadeIn = 64;
        }

        // Speed for this callback: steer the buffered amount towards the target.
        const double error = (avail - target) / m_rate; // seconds
        const double speed = 1.0 + std::clamp(error * kAdjustPerSecond, -kMaxAdjust, kMaxAdjust);
        m_lastSpeed.store(speed, std::memory_order_relaxed);

        for (uint32_t i = 0; i < frames; ++i) {
            if (w - r < 2) { // ran dry: rebuffer; fade the last few samples out instead of cutting
                m_primed = false;
                m_underruns.fetch_add(1, std::memory_order_relaxed);
                FadeOut(out, i);
                break;
            }
            const size_t a = static_cast<size_t>(r % m_capacity);
            const size_t b = static_cast<size_t>((r + 1) % m_capacity);
            const float f = static_cast<float>(m_frac);
            float gain = 1.0f;
            if (m_fadeIn > 0)
                gain = 1.0f - static_cast<float>(m_fadeIn--) / 64.0f;
            for (int c = 0; c < 2; ++c) {
                const float s = m_ring[a * 2 + c] + (m_ring[b * 2 + c] - m_ring[a * 2 + c]) * f;
                out[i * 2 + c] = static_cast<int16_t>(std::clamp(s * gain, -32768.0f, 32767.0f));
            }
            m_frac += speed;
            const double whole = static_cast<double>(static_cast<uint64_t>(m_frac));
            r += static_cast<uint64_t>(whole);
            m_frac -= whole;
        }
        m_readPos.store(r, std::memory_order_release);
    }

    // Any thread: about how much is buffered.
    double BufferedSeconds() const
    {
        if (m_rate == 0)
            return 0.0;
        const uint64_t w = m_written.load(std::memory_order_acquire);
        const uint64_t r = m_readPos.load(std::memory_order_acquire);
        return static_cast<double>(w - r) / m_rate;
    }
    double LastSpeed() const { return m_lastSpeed.load(std::memory_order_relaxed); }

    // Since the last call (any thread).
    uint32_t TakeUnderruns() { return m_underruns.exchange(0); }
    uint32_t TakeSkips() { return m_skips.exchange(0); }
    uint32_t TakeOverflowFrames() { return m_overflows.exchange(0); }

private:
    static void FadeOut(int16_t* out, uint32_t played)
    {
        const uint32_t n = std::min<uint32_t>(played, 32);
        for (uint32_t k = 0; k < n; ++k) {
            const float g = static_cast<float>(k) / static_cast<float>(n); // 0 at the last sample played
            int16_t* s = out + (played - 1 - k) * 2;
            s[0] = static_cast<int16_t>(s[0] * g);
            s[1] = static_cast<int16_t>(s[1] * g);
        }
    }

    uint32_t m_rate = 0;
    std::vector<int16_t> m_ring; // interleaved stereo
    size_t m_capacity = 0;       // in frames
    std::atomic<uint64_t> m_written{ 0 }; // frames ever written (writer)
    std::atomic<uint64_t> m_readPos{ 0 }; // frames ever consumed (reader)
    double m_frac = 0.0;   // reader: position between m_readPos and the next frame
    bool m_primed = false; // reader
    int m_fadeIn = 0;      // reader: samples left of a fade-in
    std::atomic<double> m_lastSpeed{ 1.0 };
    std::atomic<uint32_t> m_underruns{ 0 };
    std::atomic<uint32_t> m_skips{ 0 };
    std::atomic<uint32_t> m_overflows{ 0 };
};

} // namespace fvr
