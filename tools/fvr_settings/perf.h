#pragma once

// The wrist watch's performance card: frame timing from SteamVR's compositor, GPU load,
// temperature and VRAM from NVIDIA's driver library (nvml.dll), whole-machine CPU and RAM.
// Deliberately light: no per-process scans and no hardware-monitor driver (so no CPU
// temperature), and it only runs while the card is open.

#include <cstdint>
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
    uint32_t dropped = 0;    // frames the game missed (this app, since it started)
    float reprojectedPct = 0; // share of frames SteamVR had to reproject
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

} // namespace perf
