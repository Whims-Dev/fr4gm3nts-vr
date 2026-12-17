// PC test of the Quest app's game-sound buffer (quest/src/jitter_buffer.h): plays a steady tone through it
// the way the headset does (192-frame device callbacks at 48 kHz) while the "PC" sends 10 ms packets with
// Wi-Fi-like bunching, clock drift, and one long stall, then checks the output for clicks (sample-to-sample
// jumps far above what the tone itself does) and how the buffered amount behaves.
//   cl /std:c++17 /O2 /EHsc /I quest\src tools\test_jitter_buffer.cpp && test_jitter_buffer.exe
// Last part: the same with real threads (writer + reader racing), checking the tone stays whole.

#include "jitter_buffer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <thread>

using fvr::JitterBuffer;

namespace {

constexpr uint32_t kRate = 48000;
constexpr double kTone = 440.0;
constexpr double kAmp = 10000.0;
// The biggest step a 440 Hz tone of this size takes between samples, with room for the speed changes.
const double kToneStep = kAmp * 2.0 * 3.14159265358979 * kTone / kRate * 1.1;

struct Result
{
    uint32_t clicks = 0, underruns = 0, skips = 0, overflow = 0;
    double minBuf = 1e9, maxBuf = 0, maxSpeed = 0;
};

// drift: the PC's clock runs this much faster (+) or slower (-). stallAt/stallFor: seconds.
Result Run(const char* name, double seconds, double drift, double jitterMs, double stallAt, double stallFor, uint32_t seed)
{
    JitterBuffer buf;
    buf.Reset(kRate);
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> jitter(0.0, jitterMs / 1000.0);

    Result res;
    double phase = 0.0;               // of the tone the PC sends
    uint64_t sentPackets = 0;
    double nextPacketAt = 0.0;        // when the next packet is due to be sent (PC clock, in headset seconds)
    double lastArrive = 0.0;
    std::vector<std::pair<double, std::vector<int16_t>>> inFlight; // arrival time, samples
    int16_t prevL = 0;
    bool havePrev = false;
    std::vector<int16_t> out(192 * 2);

    for (double t = 0.0; t < seconds; t += 192.0 / kRate) {
        // The PC sends 10 ms packets on its own clock.
        while (nextPacketAt <= t) {
            std::vector<int16_t> p(480 * 2);
            for (int i = 0; i < 480; ++i) {
                const int16_t s = static_cast<int16_t>(kAmp * std::sin(phase));
                p[i * 2] = p[i * 2 + 1] = s;
                phase += 2.0 * 3.14159265358979 * kTone / kRate;
            }
            double arrive = nextPacketAt + 0.002 + jitter(rng);
            if (nextPacketAt >= stallAt && nextPacketAt < stallAt + stallFor)
                arrive = stallAt + stallFor + 0.002; // held up, then all arrive at once
            arrive = std::max(arrive, lastArrive); // one link keeps the order: a late packet holds up the next
            lastArrive = arrive;
            inFlight.emplace_back(arrive, std::move(p));
            ++sentPackets;
            nextPacketAt = sentPackets * 0.010 / (1.0 + drift);
        }
        // Deliver what has arrived (in order, as TCP-less UDP mostly does on one link).
        for (auto it = inFlight.begin(); it != inFlight.end();) {
            if (it->first <= t) {
                buf.Write(it->second.data(), 480);
                it = inFlight.erase(it);
            } else {
                ++it;
            }
        }
        // The device asks for 192 frames.
        buf.Read(out.data(), 192);
        for (int i = 0; i < 192; ++i) {
            const int16_t s = out[i * 2];
            if (havePrev && std::abs(s - prevL) > kToneStep && t > 0.2 && !(s == 0 && prevL == 0))
                ++res.clicks;
            prevL = s;
            havePrev = true;
        }
        if (t > 1.0) {
            const double b = buf.BufferedSeconds() * 1000.0;
            res.minBuf = std::min(res.minBuf, b);
            res.maxBuf = std::max(res.maxBuf, b);
            res.maxSpeed = std::max(res.maxSpeed, std::fabs(buf.LastSpeed() - 1.0) * 100.0);
        }
        res.underruns += buf.TakeUnderruns();
        res.skips += buf.TakeSkips();
        res.overflow += buf.TakeOverflowFrames();
    }
    std::printf("%-34s clicks %u, underruns %u, skips %u, overflow %u frames, buffered %.0f..%.0f ms, speed up to %.2f%%\n",
        name, res.clicks, res.underruns, res.skips, res.overflow, res.minBuf, res.maxBuf, res.maxSpeed);
    return res;
}

bool ThreadedRun()
{
    JitterBuffer buf;
    buf.Reset(kRate);
    std::atomic<bool> stop{ false };
    std::thread writer([&] {
        double phase = 0.0;
        std::vector<int16_t> p(480 * 2);
        auto next = std::chrono::steady_clock::now();
        while (!stop) {
            for (int i = 0; i < 480; ++i) {
                const int16_t s = static_cast<int16_t>(kAmp * std::sin(phase));
                p[i * 2] = p[i * 2 + 1] = s;
                phase += 2.0 * 3.14159265358979 * kTone / kRate;
            }
            buf.Write(p.data(), 480);
            next += std::chrono::microseconds(10000);
            std::this_thread::sleep_until(next);
        }
    });
    std::vector<int16_t> out(192 * 2);
    uint32_t clicks = 0;
    int16_t prev = 0;
    bool started = false;
    auto next = std::chrono::steady_clock::now();
    const auto end = next + std::chrono::seconds(5);
    while (next < end) {
        buf.Read(out.data(), 192);
        for (int i = 0; i < 192; ++i) {
            if (started && std::abs(out[i * 2] - prev) > kToneStep && !(out[i * 2] == 0 && prev == 0))
                ++clicks;
            if (out[i * 2] != 0)
                started = true;
            prev = out[i * 2];
        }
        next += std::chrono::microseconds(4000);
        std::this_thread::sleep_until(next);
    }
    stop = true;
    writer.join();
    const uint32_t underruns = buf.TakeUnderruns();
    std::printf("%-34s clicks %u, underruns %u (real threads, Windows timers: underruns here are timer slop)\n",
        "threads, 5 s", clicks, underruns);
    return clicks <= underruns * 2;
}

} // namespace

int main()
{
    bool ok = true;
    auto check = [&](const Result& r, bool expectSkip) {
        ok = ok && r.clicks == 0 && r.underruns == 0 && (expectSkip ? r.skips <= 1 : r.skips == 0) && r.overflow == 0;
    };
    check(Run("steady, no jitter", 60, 0.0, 0.0, 1e9, 0, 1), false);
    check(Run("jitter 0-15 ms", 60, 0.0, 15.0, 1e9, 0, 2), false);
    check(Run("jitter 0-25 ms", 60, 0.0, 25.0, 1e9, 0, 3), false);
    check(Run("PC clock +200 ppm, jitter 10 ms", 600, 200e-6, 10.0, 1e9, 0, 4), false);
    check(Run("PC clock -200 ppm, jitter 10 ms", 600, -200e-6, 10.0, 1e9, 0, 5), false);
    // A 120 ms stall: the buffer (40 ms) runs dry once (faded, counted), then the flood is steered back.
    Result stall = Run("stall 120 ms at 10 s", 30, 0.0, 5.0, 10.0, 0.120, 6);
    ok = ok && stall.underruns <= 1 && stall.skips == 0 && stall.clicks <= 2;
    // A 400 ms stall then a flood: far over the 250 ms limit -> one counted jump.
    Result big = Run("stall 400 ms at 10 s", 30, 0.0, 5.0, 10.0, 0.400, 7);
    ok = ok && big.underruns <= 1 && big.skips <= 1;
    ok = ThreadedRun() && ok;
    std::printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
