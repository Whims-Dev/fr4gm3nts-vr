// What the PC is busy with (CPU / RAM / GPU / VRAM, per process), for the Overview's chips.
#pragma once

#include <windows.h>
#include <dxgi1_4.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace panel {

using Microsoft::WRL::ComPtr;

// What the PC is busy with, per process, for the Overview's CPU / RAM / GPU / VRAM chips
// and their breakdowns: process times and working sets, Windows' "GPU Engine" counters,
// and "GPU Process Memory\Local Usage" for VRAM. (Not "Dedicated Usage": that counts all
// video memory a process can address, shared surfaces included, and wildly overstates;
// "Local Usage" adds up to what nvidia-smi reports.)
struct ProcInfo
{
    std::string name; // exe name, UTF-8
    DWORD pid = 0;
    float cpu = 0;    // % of all cores
    float ramMb = 0;  // working set
    float gpu = 0;    // % of the busiest GPU engine
    float vramMb = 0; // video memory resident on the GPU
};

struct SystemSnapshot
{
    bool valid = false;
    std::string gpuName;
    float cpu = -1, ramUsedMb = 0, ramTotalMb = 0, gpu = -1, vramUsedMb = 0, vramTotalMb = 0;
    std::vector<ProcInfo> procs;
};

class SystemProbe
{
public:
    ~SystemProbe()
    {
        if (m_query)
            PdhCloseQuery(m_query);
    }

    SystemSnapshot Read()
    {
        SystemSnapshot snap;
        const ULONGLONG nowTicks = GetTickCount64();
        const double elapsed100ns = m_lastTicks ? (nowTicks - m_lastTicks) * 10000.0 : 0.0;
        m_lastTicks = nowTicks;
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        const double cores = si.dwNumberOfProcessors;

        // Whole-machine CPU from idle vs busy time since the last read.
        FILETIME idleF, kernelF, userF;
        if (GetSystemTimes(&idleF, &kernelF, &userF)) {
            const uint64_t idle = ToU64(idleF), total = ToU64(kernelF) + ToU64(userF); // kernel includes idle
            if (m_lastSysTotal && total > m_lastSysTotal)
                snap.cpu = static_cast<float>(100.0 * (1.0 - double(idle - m_lastSysIdle) / double(total - m_lastSysTotal)));
            m_lastSysIdle = idle;
            m_lastSysTotal = total;
        }
        MEMORYSTATUSEX mem{ sizeof(mem) };
        if (GlobalMemoryStatusEx(&mem)) {
            snap.ramTotalMb = static_cast<float>(mem.ullTotalPhys / 1048576.0);
            snap.ramUsedMb = static_cast<float>((mem.ullTotalPhys - mem.ullAvailPhys) / 1048576.0);
        }

        // Every process: name, CPU time and memory.
        std::map<DWORD, uint64_t> cpuNow;
        std::map<DWORD, size_t> index;
        HANDLE snapH = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapH != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W e{ sizeof(e) };
            for (BOOL ok = Process32FirstW(snapH, &e); ok; ok = Process32NextW(snapH, &e)) {
                ProcInfo pi;
                pi.pid = e.th32ProcessID;
                pi.name = Utf8(e.szExeFile);
                if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID)) {
                    FILETIME c, x, k, u;
                    if (GetProcessTimes(h, &c, &x, &k, &u)) {
                        const uint64_t t = ToU64(k) + ToU64(u);
                        cpuNow[pi.pid] = t;
                        auto prev = m_lastCpu.find(pi.pid);
                        if (prev != m_lastCpu.end() && elapsed100ns > 0 && t >= prev->second)
                            pi.cpu = static_cast<float>(100.0 * (t - prev->second) / (elapsed100ns * cores));
                    }
                    PROCESS_MEMORY_COUNTERS pmc{ sizeof(pmc) };
                    if (K32GetProcessMemoryInfo(h, &pmc, sizeof(pmc)))
                        pi.ramMb = static_cast<float>(pmc.WorkingSetSize / 1048576.0);
                    CloseHandle(h);
                }
                index[pi.pid] = snap.procs.size();
                snap.procs.push_back(std::move(pi));
            }
            CloseHandle(snapH);
        }
        m_lastCpu = std::move(cpuNow);

        // GPU: engine utilization and dedicated memory per process.
        if (m_query || Open()) {
            if (PdhCollectQueryData(m_query) == ERROR_SUCCESS) {
                std::map<DWORD, std::map<std::string, double>> engine; // pid -> engine type -> %
                std::map<std::string, double> engineTotal;
                for (const auto& [name, value] : Items(m_engine, PDH_FMT_DOUBLE)) {
                    const DWORD pid = PidOf(name);
                    const size_t et = name.find("engtype_");
                    const std::string type = et == std::string::npos ? "?" : name.substr(et + 8);
                    engine[pid][type] += value;
                    engineTotal[type] += value;
                }
                double gpu = 0;
                for (const auto& [_, v] : engineTotal)
                    gpu = std::max(gpu, v);
                snap.gpu = static_cast<float>(std::min(gpu, 100.0));
                for (const auto& [pid, types] : engine) {
                    double busiest = 0;
                    for (const auto& [_, v] : types)
                        busiest = std::max(busiest, v);
                    auto it = index.find(pid);
                    if (it != index.end())
                        snap.procs[it->second].gpu = static_cast<float>(std::min(busiest, 100.0));
                }
                for (const auto& [name, value] : Items(m_vram, PDH_FMT_LARGE)) {
                    auto it = index.find(PidOf(name));
                    if (it != index.end())
                        snap.procs[it->second].vramMb += static_cast<float>(value / 1048576.0);
                }
                double used = 0;
                for (const auto& [_, value] : Items(m_adapterVram, PDH_FMT_LARGE))
                    used = std::max(used, value); // one per GPU; ours is the big one
                snap.vramUsedMb = static_cast<float>(used / 1048576.0);
            }
            snap.vramTotalMb = m_vramTotalMb;
            snap.gpuName = m_gpuName;
        }
        snap.valid = true;
        return snap;
    }

private:
    static uint64_t ToU64(const FILETIME& f) { return (uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime; }

    static std::string Utf8(const wchar_t* w)
    {
        char buf[MAX_PATH * 2];
        const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, buf, sizeof(buf), nullptr, nullptr);
        return n > 0 ? std::string(buf) : std::string();
    }

    // Counter instance names look like "pid_1234_luid_0x..._phys_0[_eng_0_engtype_3D]".
    static DWORD PidOf(const std::string& name)
    {
        return name.rfind("pid_", 0) == 0 ? static_cast<DWORD>(std::strtoul(name.c_str() + 4, nullptr, 10)) : 0;
    }

    bool Open()
    {
        if (PdhOpenQueryW(nullptr, 0, &m_query) != ERROR_SUCCESS)
            return false;
        if (PdhAddEnglishCounterW(m_query, L"\\GPU Engine(*)\\Utilization Percentage", 0, &m_engine) != ERROR_SUCCESS ||
            PdhAddEnglishCounterW(m_query, L"\\GPU Process Memory(*)\\Local Usage", 0, &m_vram) != ERROR_SUCCESS ||
            PdhAddEnglishCounterW(m_query, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &m_adapterVram) != ERROR_SUCCESS) {
            PdhCloseQuery(m_query);
            m_query = nullptr;
            return false;
        }
        PdhCollectQueryData(m_query); // utilization is a rate: needs a first sample
        ComPtr<IDXGIFactory1> factory;
        ComPtr<IDXGIAdapter1> adapter;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && SUCCEEDED(factory->EnumAdapters1(0, &adapter))) {
            DXGI_ADAPTER_DESC1 d;
            adapter->GetDesc1(&d);
            m_vramTotalMb = static_cast<float>(d.DedicatedVideoMemory / 1048576.0);
            m_gpuName = Utf8(d.Description);
        }
        return true;
    }

    static std::vector<std::pair<std::string, double>> Items(PDH_HCOUNTER counter, DWORD format)
    {
        std::vector<std::pair<std::string, double>> out;
        DWORD bytes = 0, count = 0;
        if (PdhGetFormattedCounterArrayW(counter, format, &bytes, &count, nullptr) != PDH_MORE_DATA)
            return out;
        std::vector<uint8_t> buf(bytes);
        auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data());
        if (PdhGetFormattedCounterArrayW(counter, format, &bytes, &count, items) != ERROR_SUCCESS)
            return out;
        for (DWORD i = 0; i < count; ++i) {
            if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA && items[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA)
                continue;
            const double v = format == PDH_FMT_LARGE ? static_cast<double>(items[i].FmtValue.largeValue) : items[i].FmtValue.doubleValue;
            out.emplace_back(Utf8(items[i].szName), v);
        }
        return out;
    }

    PDH_HQUERY m_query = nullptr;
    PDH_HCOUNTER m_engine = nullptr, m_vram = nullptr, m_adapterVram = nullptr;
    float m_vramTotalMb = 0;
    std::string m_gpuName;
    std::map<DWORD, uint64_t> m_lastCpu;
    uint64_t m_lastSysIdle = 0, m_lastSysTotal = 0;
    ULONGLONG m_lastTicks = 0;
};

} // namespace panel
