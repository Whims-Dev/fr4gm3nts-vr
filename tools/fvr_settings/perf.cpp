#include "perf.h"

#include <windows.h>

#include <openvr.h>

#include <algorithm>

namespace perf {

namespace {

double Now()
{
    return GetTickCount64() / 1000.0;
}

uint64_t ToU64(const FILETIME& f)
{
    return (uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime;
}

struct NvmlUtilization
{
    unsigned gpu, memory;
};

struct NvmlMemory
{
    unsigned long long total, free, used;
};

constexpr size_t kHistory = 180; // frames kept for the graphs (~2 s at 90 Hz)

} // namespace

Probe::~Probe()
{
    if (m_nvml) {
        if (m_shutdown)
            m_shutdown();
        FreeLibrary(static_cast<HMODULE>(m_nvml));
    }
}

void Probe::Reset()
{
    m_stats = Stats();
    m_intervals.clear();
    m_lastFrame = 0;
    m_lastFast = m_lastSlow = 0;
    m_lastGameFrame = -100;
    m_compositorFps = 0;
}

bool Probe::LoadNvml()
{
    if (m_nvmlTried)
        return m_device != nullptr;
    m_nvmlTried = true;
    HMODULE lib = LoadLibraryW(L"nvml.dll"); // installed with NVIDIA's driver
    if (!lib)
        return false;
    auto init = reinterpret_cast<int (*)()>(GetProcAddress(lib, "nvmlInit_v2"));
    auto byIndex = reinterpret_cast<int (*)(unsigned, void**)>(GetProcAddress(lib, "nvmlDeviceGetHandleByIndex_v2"));
    m_utilization = reinterpret_cast<int (*)(void*, void*)>(GetProcAddress(lib, "nvmlDeviceGetUtilizationRates"));
    m_temperature = reinterpret_cast<int (*)(void*, int, unsigned*)>(GetProcAddress(lib, "nvmlDeviceGetTemperature"));
    m_memory = reinterpret_cast<int (*)(void*, void*)>(GetProcAddress(lib, "nvmlDeviceGetMemoryInfo"));
    m_shutdown = reinterpret_cast<int (*)()>(GetProcAddress(lib, "nvmlShutdown"));
    if (!init || !byIndex || init() != 0 || byIndex(0, &m_device) != 0) {
        FreeLibrary(lib);
        m_device = nullptr;
        m_shutdown = nullptr;
        return false;
    }
    m_nvml = lib;
    return true;
}

void Probe::ReadSystem()
{
    FILETIME idleF, kernelF, userF;
    if (GetSystemTimes(&idleF, &kernelF, &userF)) {
        const uint64_t idle = ToU64(idleF), total = ToU64(kernelF) + ToU64(userF); // kernel includes idle
        if (m_lastTotal && total > m_lastTotal)
            m_stats.cpuLoad = static_cast<float>(100.0 * (1.0 - double(idle - m_lastIdle) / double(total - m_lastTotal)));
        m_lastIdle = idle;
        m_lastTotal = total;
    }
    MEMORYSTATUSEX mem{ sizeof(mem) };
    if (GlobalMemoryStatusEx(&mem)) {
        m_stats.ramTotalGb = static_cast<float>(mem.ullTotalPhys / 1073741824.0);
        m_stats.ramUsedGb = static_cast<float>((mem.ullTotalPhys - mem.ullAvailPhys) / 1073741824.0);
    }
    if (LoadNvml()) {
        NvmlUtilization u{};
        if (m_utilization && m_utilization(m_device, &u) == 0)
            m_stats.gpuLoad = static_cast<float>(u.gpu);
        unsigned temp = 0;
        if (m_temperature && m_temperature(m_device, 0 /* the GPU die */, &temp) == 0)
            m_stats.gpuTempC = static_cast<float>(temp);
        NvmlMemory m{};
        if (m_memory && m_memory(m_device, &m) == 0) {
            m_stats.vramTotalGb = static_cast<float>(m.total / 1073741824.0);
            m_stats.vramUsedGb = static_cast<float>(m.used / 1073741824.0);
        }
    }
    if (vr::IVRCompositor* compositor = vr::VRCompositor()) {
        vr::Compositor_CumulativeStats cs{};
        compositor->GetCumulativeStats(&cs, sizeof(cs));
        m_stats.steamvrDropped = cs.m_nNumDroppedFrames;
        // Display frames = presents + re-shown old frames. Re-shown ones are reprojected either by
        // SteamVR (Steam Link and other drivers) or, on our path, by the headset itself.
        const double shown = double(cs.m_nNumFramePresents) + cs.m_nNumDroppedFrames;
        const double reused = double(cs.m_nNumReprojectedFrames) + cs.m_nNumDroppedFrames;
        m_stats.reprojectedPct = shown > 0 ? static_cast<float>(std::min(100.0, 100.0 * reused / shown)) : 0.0f;
    }
    if (vr::IVRSystem* sys = vr::VRSystem())
        m_stats.targetFps = sys->GetFloatTrackedDeviceProperty(vr::k_unTrackedDeviceIndex_Hmd, vr::Prop_DisplayFrequency_Float);
}

bool Probe::Update()
{
    const double now = Now();
    bool changed = false;
    // Frame timing, 10 times a second: every frame since the last read.
    if (now - m_lastFast >= 0.1) {
        const double since = now - m_lastFast;
        m_lastFast = now;
        int newFrames = 0;
        if (vr::IVRCompositor* compositor = vr::VRCompositor()) {
            vr::Compositor_FrameTiming t[96];
            for (auto& f : t)
                f.m_nSize = sizeof(f);
            const uint32_t n = compositor->GetFrameTimings(t, 96);
            std::sort(t, t + n, [](const auto& a, const auto& b) { return a.m_nFrameIndex < b.m_nFrameIndex; });
            for (uint32_t i = 0; i < n; ++i) {
                const vr::Compositor_FrameTiming& f = t[i];
                if (f.m_nFrameIndex <= m_lastFrame)
                    continue;
                m_lastFrame = f.m_nFrameIndex;
                ++newFrames;
                const float gpu = f.m_flTotalRenderGpuMs;
                const float cpu = std::max(0.0f, f.m_flNewFrameReadyMs - f.m_flNewPosesReadyMs) + f.m_flCompositorRenderCpuMs;
                m_stats.gpuHistory.push_back(gpu);
                m_stats.cpuHistory.push_back(cpu);
                if (f.m_nNumFramePresents <= 1 && f.m_flClientFrameIntervalMs > 0.5f) { // a new frame from the game
                    m_intervals.push_back(f.m_flClientFrameIntervalMs);
                    m_lastGameFrame = now;
                }
                changed = true;
            }
            auto trim = [](std::vector<float>& v, size_t keep) {
                if (v.size() > keep)
                    v.erase(v.begin(), v.end() - keep);
            };
            trim(m_stats.gpuHistory, kHistory);
            trim(m_stats.cpuHistory, kHistory);
            trim(m_intervals, 900); // ~10 s for the average
            auto average = [](const std::vector<float>& v, size_t last) {
                const size_t k = std::min(last, v.size());
                double sum = 0;
                for (size_t i = v.size() - k; i < v.size(); ++i)
                    sum += v[i];
                return k ? static_cast<float>(sum / k) : 0.0f;
            };
            if (!m_stats.gpuHistory.empty()) {
                m_stats.gpuMs = average(m_stats.gpuHistory, 45);
                m_stats.cpuMs = average(m_stats.cpuHistory, 45);
            }
            // SteamVR's own frame rate: its frames since the last read (it keeps drawing with no game).
            if (since > 0 && since < 1.0) {
                const float rate = static_cast<float>(newFrames / since);
                m_compositorFps = m_compositorFps <= 0 ? rate : m_compositorFps * 0.8f + rate * 0.2f;
            }
            if (now - m_lastGameFrame > 1.0) { // no game drawing (SteamVR Home off, just menus): show SteamVR's
                m_intervals.clear();
                m_stats.fps = m_stats.avgFps = m_compositorFps;
            } else if (!m_intervals.empty()) {
                const float recent = average(m_intervals, 45), all = average(m_intervals, m_intervals.size());
                m_stats.fps = recent > 0 ? 1000.0f / recent : 0;
                m_stats.avgFps = all > 0 ? 1000.0f / all : 0;
            }
        }
    }
    // Everything else once a second.
    if (now - m_lastSlow >= 1.0) {
        m_lastSlow = now;
        ReadSystem();
        changed = true;
    }
    m_stats.valid = m_stats.valid || changed;
    return changed;
}

} // namespace perf
