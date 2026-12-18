#pragma once

// The wrist watch's performance card: frame timing from SteamVR's compositor, GPU load,
// temperature and VRAM from NVIDIA's driver library (nvml.dll), whole-machine CPU and RAM.
// Deliberately light: no per-process scans and no hardware-monitor driver (so no CPU
// temperature), and it only runs while the card is open. GpuLog (below) runs all the time, for the log.

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

namespace perf {

struct Stats
{
    bool valid = false;
    float fps = 0, avgFps = 0, targetFps = 0; // the game's frame rate (SteamVR's own with no game); target = the headset's refresh rate
    float gpuMs = 0, cpuMs = 0;               // recent frame times
    std::vector<float> gpuHistory, cpuHistory; // oldest first, one per frame (last ~2 s)
    float gpuLoad = -1, gpuTempC = -1;        // %, degrees; < 0 = unknown
    float vramUsedGb = -1, vramTotalGb = -1;
    float cpuLoad = -1, ramUsedGb = 0, ramTotalGb = 0;
    // SteamVR's own count of display frames that re-showed an old frame "without reprojection".
    // On our direct-mode path SteamVR never reprojects, so this is every slot the game missed,
    // even though the headset does reproject them: not shown as "Dropped" (2026-12-09).
    uint32_t steamvrDropped = 0;
    float reprojectedPct = 0; // share of display frames that showed a reprojected older frame
    // Frames that really didn't reach the headset (Wi-Fi lost + skipped on the PC + repeats by the
    // headset's compositor), since the driver started; filled in from the driver's stats.
    // -1 = older driver without those totals (then steamvrDropped is shown, as before).
    int64_t streamDropped = -1;
    // The headset's own load (newer Quest apps send it about once a second while streaming; the
    // driver's hs* stats): filled in by the overlay. hsValid false = not known (older app, not streaming).
    bool hsValid = false;
    float hsGpuPct = -1, hsCpuPct = -1; // whole-headset GPU / CPU load, %
    float hsFps = 0, hsHz = 0;          // frames it showed from us a second, and its refresh rate
    float hsDecodeMs = -1;              // decoding a video frame
};

class Probe
{
public:
    ~Probe();
    // Call often while the card is open; returns true when Get() changed.
    bool Update();
    const Stats& Get() const { return m_stats; }
    void Reset(); // card closed: forget the history

private:
    void ReadSystem();
    bool LoadNvml();

    Stats m_stats;
    uint32_t m_lastFrame = 0;
    double m_lastFast = 0, m_lastSlow = 0;
    std::vector<float> m_intervals; // recent frame intervals (ms), for the averages
    double m_lastGameFrame = -100;  // when a game last handed SteamVR a frame
    float m_compositorFps = 0;      // SteamVR's own frame rate (shown while no game is drawing)
    uint64_t m_lastIdle = 0, m_lastTotal = 0;
    // nvml.dll, loaded on first use
    void* m_nvml = nullptr;
    void* m_device = nullptr;
    bool m_nvmlTried = false;
    int (*m_utilization)(void*, void*) = nullptr;
    int (*m_temperature)(void*, int, unsigned*) = nullptr;
    int (*m_memory)(void*, void*) = nullptr;
    int (*m_shutdown)() = nullptr;
};

// The graphics card's state for the log, to put next to the driver's "encode" lines (also one per 10 s) when
// a session goes slow: load, memory, clocks, heat, power, and what NVIDIA's driver says holds the clock back.
// A line every `busySec` while the card is near a limit, else every `calmSec`. Reads once a second on a thread
// of its own, so a slow answer from the graphics driver never holds up the cards. NVIDIA only.
class GpuLog
{
public:
    using Logger = void (*)(const char* fmt, ...);
    ~GpuLog();
    void Start(Logger log, int busySec = 10, int calmSec = 60);

private:
    void Run(Logger log, int busySec, int calmSec);

    std::thread m_thread;
    std::mutex m_mutex;
    std::condition_variable m_wake;
    bool m_stop = false;
};

} // namespace perf
