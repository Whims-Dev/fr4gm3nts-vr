#include "frame_sink.h"

#include <cstring>

#include "log.h"
#include "preview_window.h"
#include "vsync_clock.h"

#include <d3d11_4.h>
#include <dxgi1_2.h>

#include <algorithm>
#include <ctime>
#include <filesystem>
#include <iterator>

using Microsoft::WRL::ComPtr;

namespace fvr {

namespace {

// The encoders read 8-bit RGBA/BGRA directly. Slot textures use the plain UNORM member
// of the backbuffer's format family so CopyResource is legal and the encoder accepts it.
DXGI_FORMAT EncodableFormatFor(DXGI_FORMAT src)
{
    switch (src) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    default:
        return DXGI_FORMAT_UNKNOWN;
    }
}

// <project>/recordings, found from where this DLL lives:
// <project>/driver_package/fragments/bin/win64/driver_fragments.dll
std::filesystem::path DefaultRecordDir()
{
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&DefaultRecordDir), &self);
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(self, buf, MAX_PATH);
    std::filesystem::path p(buf);
    for (int i = 0; i < 5 && p.has_parent_path(); ++i)
        p = p.parent_path();
    return p / "recordings";
}

// Our compositing pass is tiny, but with the SteamVR menu closed it samples the game's own
// textures, and at normal GPU priority it queues behind the game's next frame: the frame
// reaches the encoder 7-18 ms late and SteamVR throttles the game to ~60 fps. SteamVR gives
// its own compositor high GPU priority for the same reason; do the same for this process.
const char* RaiseGpuPriority(ID3D11Device* device)
{
    // D3DKMTSetProcessSchedulingPriorityClass (gdi32): 4 = HIGH, 5 = REALTIME.
    using SetPriorityClassFn = LONG(APIENTRY*)(HANDLE, int);
    const char* result = "unchanged";
    if (HMODULE gdi = GetModuleHandleW(L"gdi32.dll")) {
        if (auto set = reinterpret_cast<SetPriorityClassFn>(GetProcAddress(gdi, "D3DKMTSetProcessSchedulingPriorityClass"))) {
            if (set(GetCurrentProcess(), 5) == 0)
                result = "realtime";
            else if (set(GetCurrentProcess(), 4) == 0)
                result = "high";
        }
    }
    ComPtr<IDXGIDevice> dxgi;
    HRESULT thread = E_FAIL;
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi))))
        thread = dxgi->SetGPUThreadPriority(7);
    Log("GPU priority: process %s, device thread priority %s", result, SUCCEEDED(thread) ? "raised" : "unchanged");
    return result;
}

void AtomicMax(std::atomic<uint64_t>& target, uint64_t value)
{
    uint64_t cur = target.load();
    while (value > cur && !target.compare_exchange_weak(cur, value)) {
    }
}

} // namespace

bool FrameSink::Init(const Config& config)
{
    m_config = config;

    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        Log("CreateDXGIFactory1 failed");
        return false;
    }

    // First hardware GPU. (Single-GPU desktops are the common case; a setting to
    // pick a specific adapter can come later if anyone needs it.)
    ComPtr<IDXGIAdapter1> adapter;
    DXGI_ADAPTER_DESC1 desc{};
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        adapter->GetDesc1(&desc);
        if (!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
            break;
        adapter.Reset();
    }
    if (!adapter) {
        Log("no hardware GPU found");
        return false;
    }

    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    HRESULT hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, static_cast<UINT>(std::size(levels)),
        D3D11_SDK_VERSION, &m_device, nullptr, &m_context);
    if (FAILED(hr)) {
        Log("D3D11CreateDevice failed (0x%08lx)", static_cast<unsigned long>(hr));
        return false;
    }

    // The present thread copies and the encoder thread waits on queries / runs the encoder,
    // both on this device's immediate context.
    ComPtr<ID3D11Multithread> mt;
    if (SUCCEEDED(m_context.As(&mt)))
        mt->SetMultithreadProtected(TRUE);

    m_gpuPriority = RaiseGpuPriority(m_device.Get());

    // A GPU fence for "the copy into a slot is done" (Windows 10 1703+; else the encoder thread
    // polls an event query as before).
    {
        ComPtr<ID3D11Device5> device5;
        if (SUCCEEDED(m_device.As(&device5)) && SUCCEEDED(m_context.As(&m_context4)) &&
            SUCCEEDED(device5->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_copyFence))))
            m_copyFenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!m_copyFenceEvent) {
            m_copyFence.Reset();
            m_context4.Reset();
        }
        Log("frame copy wait: %s", m_copyFence ? "GPU fence" : "event query");
    }

    m_adapterLuid = (static_cast<uint64_t>(static_cast<uint32_t>(desc.AdapterLuid.HighPart)) << 32) |
                    desc.AdapterLuid.LowPart;
    m_gpuVendor = desc.VendorId;

    char name[128]{};
    WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof(name), nullptr, nullptr);
    Log("using GPU '%s' (vendor 0x%04x, %llu MB VRAM)", name, static_cast<unsigned>(desc.VendorId),
        static_cast<unsigned long long>(desc.DedicatedVideoMemory / (1024 * 1024)));

    m_statsStart = VsyncClock::Now();
    m_running = true;
    m_encodeThread = std::thread(&FrameSink::EncodeThreadMain, this);
    return true;
}

void FrameSink::Shutdown()
{
    m_running = false;
    m_queueCv.notify_all();
    if (m_encodeThread.joinable())
        m_encodeThread.join();

    {
        std::lock_guard l(m_recordMutex);
        if (m_recordFile) {
            fclose(m_recordFile);
            m_recordFile = nullptr;
        }
    }

    m_encoder.reset();
    m_preview = nullptr;
    for (Slot& s : m_slots) {
        s.texture.Reset();
        s.copyDone.Reset();
    }
    m_copyFence.Reset();
    m_context4.Reset();
    if (m_copyFenceEvent) {
        CloseHandle(m_copyFenceEvent);
        m_copyFenceEvent = nullptr;
    }
    m_context.Reset();
    m_device.Reset();
}

void FrameSink::SetFrameCallback(FrameCallback cb)
{
    std::lock_guard l(m_callbackMutex);
    m_callback = std::move(cb);
}

// (Re)creates the slot textures and the encoder when the backbuffer size/format changes.
// Runs on the present thread; the encoder thread only touches slots that are queued,
// so it is paused around the swap.
bool FrameSink::EnsureSlots(const D3D11_TEXTURE2D_DESC& frameDesc)
{
    const DXGI_FORMAT encodable = EncodableFormatFor(frameDesc.Format);
    const DXGI_FORMAT slotFormat = encodable != DXGI_FORMAT_UNKNOWN ? encodable : frameDesc.Format;
    if (m_slots[0].texture && m_slotWidth == frameDesc.Width && m_slotHeight == frameDesc.Height &&
        m_slotFormat == slotFormat)
        return true;

    // Pause the encoder thread while everything it uses is replaced.
    m_running = false;
    m_queueCv.notify_all();
    if (m_encodeThread.joinable())
        m_encodeThread.join();
    {
        std::lock_guard l(m_queueMutex);
        m_queue.clear();
    }
    m_encoderFailed = true;
    m_encoderName = "none";
    m_encoder.reset();

    for (Slot& s : m_slots) {
        s.texture.Reset();
        s.copyDone.Reset();
        s.state = SlotFree;

        D3D11_TEXTURE2D_DESC d{};
        d.Width = frameDesc.Width;
        d.Height = frameDesc.Height;
        d.MipLevels = 1;
        d.ArraySize = 1;
        d.Format = slotFormat;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(m_device->CreateTexture2D(&d, nullptr, &s.texture)))
            return false;

        D3D11_QUERY_DESC q{ D3D11_QUERY_EVENT, 0 };
        if (FAILED(m_device->CreateQuery(&q, &s.copyDone)))
            return false;
    }
    m_slotWidth = frameDesc.Width;
    m_slotHeight = frameDesc.Height;
    m_slotFormat = slotFormat;
    m_nextSlot = 0;

    m_encoderFailed = true;
    if (encodable == DXGI_FORMAT_UNKNOWN) {
        Log("backbuffer format %d can't be encoded; preview only", static_cast<int>(frameDesc.Format));
    } else {
        EncoderSettings es;
        es.width = frameDesc.Width;
        es.height = frameDesc.Height;
        es.fps = static_cast<uint32_t>(m_config.refreshRate + 0.5f);
        es.bitrateBps = m_config.bitrateMbps * 1'000'000u;
        es.preset = m_config.encoderPreset;
        // NVENC on NVIDIA, AMF on AMD (the "encoder" setting can force one).
        for (EncoderKind kind : EncodersFor(m_gpuVendor, m_config.encoder.c_str())) {
            m_encoder = CreateEncoder(kind);
            if (m_encoder->Init(m_device.Get(), es)) {
                bool allRegistered = true;
                for (Slot& s : m_slots)
                    allRegistered = allRegistered && m_encoder->RegisterTexture(s.texture.Get());
                m_encoderFailed = !allRegistered;
            }
            if (!m_encoderFailed) {
                m_encoderName = m_encoder->Name();
                break;
            }
            m_encoder.reset();
        }
        if (m_encoderFailed)
            Log("no hardware encoder works on this GPU; preview only");
    }

    m_keyframeRequested = true;
    // The new encoder starts at the plain target; the frame budget is learned again.
    m_targetBitrate = m_config.bitrateMbps * 1'000'000u;
    m_budgetScale = 1.0;
    m_lastBudgetScale = 1.0f;
    m_lastFramePresent = 0.0;
    m_intervalCount = m_intervalPos = 0;
    m_scaleUpSince = 0.0;
    m_running = true;
    m_encodeThread = std::thread(&FrameSink::EncodeThreadMain, this);
    return true;
}

ID3D11Texture2D* FrameSink::BeginFrame(uint32_t width, uint32_t height, int* slotIndex)
{
    *slotIndex = -1;
    if (!m_device)
        return nullptr;

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    if (!EnsureSlots(desc))
        return nullptr;

    ++m_presented;
    if (m_paused && !m_preview)
        return nullptr; // nothing to send it to: don't draw it (was a full-size pack + scale every frame, no headset)

    // Find a slot the encoder isn't holding. If all are busy the encoder is behind;
    // skip this frame rather than make SteamVR wait.
    for (int i = 0; i < kSlotCount; ++i) {
        const int candidate = (m_nextSlot + i) % kSlotCount;
        if (m_slots[candidate].state.load() == SlotFree) {
            *slotIndex = candidate;
            break;
        }
    }
    if (*slotIndex < 0) {
        ++m_droppedBusy;
        return nullptr;
    }
    m_nextSlot = (*slotIndex + 1) % kSlotCount;
    return m_slots[*slotIndex].texture.Get();
}

void FrameSink::EndFrame(int slotIndex, uint64_t frameId, uint64_t trackingTimeUs, const uint16_t foveaCenter[4])
{
    if (slotIndex < 0 || slotIndex >= kSlotCount)
        return;
    Slot& slot = m_slots[slotIndex];
    if (m_copyFence) {
        slot.copyFenceValue = ++m_copyFenceValue;
        m_context4->Signal(m_copyFence.Get(), slot.copyFenceValue);
    } else {
        m_context->End(slot.copyDone.Get());
    }
    m_context->Flush();

    if (m_preview)
        m_preview->Show(m_device.Get(), m_context.Get(), slot.texture.Get());

    if (m_encoderFailed || m_paused)
        return;

    slot.frameId = frameId;
    slot.presentTime = VsyncClock::Now();
    slot.trackingTimeUs = trackingTimeUs;
    std::memcpy(slot.foveaCenter, foveaCenter, sizeof(slot.foveaCenter));
    slot.state = SlotQueued;
    {
        std::lock_guard l(m_queueMutex);
        m_queue.push_back(slotIndex);
    }
    m_queueCv.notify_one();
}

void FrameSink::EncodeThreadMain()
{
    // Every frame waits on this thread (encode + hand-off to the sender): ahead of the game's own threads.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    SetThreadDescription(GetCurrentThread(), L"FragmentsVR encoder");
    EncodedFrame frame;
    while (m_running) {
        int idx = -1;
        {
            std::unique_lock l(m_queueMutex);
            m_queueCv.wait_for(l, std::chrono::milliseconds(500), [&] { return !m_queue.empty() || !m_running; });
            if (!m_running)
                break;
            if (!m_queue.empty()) {
                // Only the newest frame matters; anything older is already late.
                idx = m_queue.back();
                m_queue.pop_back();
                for (int stale : m_queue) {
                    m_slots[stale].state = SlotFree;
                    ++m_droppedStale;
                }
                m_queue.clear();
            }
        }

        if (idx >= 0) {
            Slot& slot = m_slots[idx];
            slot.state = SlotEncoding;

            // Wait for the GPU to finish copying SteamVR's frame into the slot.
            if (m_copyFence) {
                // Asleep until the GPU gets there (usually it already has).
                while (m_copyFence->GetCompletedValue() < slot.copyFenceValue && m_running) {
                    if (SUCCEEDED(m_copyFence->SetEventOnCompletion(slot.copyFenceValue, m_copyFenceEvent)))
                        WaitForSingleObject(m_copyFenceEvent, 100);
                    else
                        SwitchToThread(); // (never encode a half-copied frame)
                }
            } else {
                while (m_context->GetData(slot.copyDone.Get(), nullptr, 0, 0) == S_FALSE && m_running)
                    SwitchToThread();
            }

            if (const uint32_t bitrate = m_pendingBitrate.exchange(0)) {
                m_targetBitrate = bitrate;
                m_encoder->SetBitrate(static_cast<uint32_t>(std::min(4.0e9, bitrate * m_budgetScale)));
            }
            UpdateFrameBudget(slot.presentTime);
            const bool keyframe = m_keyframeRequested.exchange(false);
            const double t0 = VsyncClock::Now();
            const bool ok = m_encoder->Encode(slot.texture.Get(), slot.frameId, keyframe, frame);
            const double t1 = VsyncClock::Now();
            const double presentTime = slot.presentTime;
            frame.trackingTimeUs = slot.trackingTimeUs;
            std::memcpy(frame.foveaCenter, slot.foveaCenter, sizeof(frame.foveaCenter));
            slot.state = SlotFree;

            if (ok) {
                const auto encodeUs = static_cast<uint64_t>((t1 - t0) * 1e6);
                ++m_encoded;
                m_encodedBytes += frame.data.size();
                if (frame.isKeyframe)
                    ++m_keyframes;
                m_encodeMicrosTotal += encodeUs;
                AtomicMax(m_encodeMicrosMax, encodeUs);
                m_latencyMicrosTotal += static_cast<uint64_t>((t1 - presentTime) * 1e6);

                {
                    std::lock_guard l(m_callbackMutex);
                    if (m_callback)
                        m_callback(frame);
                }
                HandleRecording(frame);
            } else {
                m_keyframeRequested = true; // recover cleanly on the next frame
            }
        }

        LogStatsIfDue();
    }
}

std::string FrameSink::StartRecording(double seconds)
{
    if (m_encoderFailed) // (m_encoder itself belongs to the present/encoder threads)
        return "error: encoder isn't running (is SteamVR showing anything yet?)";
    if (m_paused)
        return "error: nothing is being encoded right now (no headset connected, or it's in its own menu)";
    seconds = std::clamp(seconds, 0.5, 120.0);

    std::filesystem::path dir = m_config.recordDir.empty() ? DefaultRecordDir()
                                                           : std::filesystem::path(m_config.recordDir);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);

    char name[64];
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_s(&tm, &now);
    std::strftime(name, sizeof(name), "capture_%Y%m%d_%H%M%S.h265", &tm);
    const std::filesystem::path path = dir / name;

    std::lock_guard l(m_recordMutex);
    if (m_recordFile)
        return "error: already recording to " + m_recordPath;
    if (_wfopen_s(&m_recordFile, path.c_str(), L"wb") != 0 || !m_recordFile) {
        m_recordFile = nullptr;
        return "error: can't create " + path.string();
    }
    m_recordPath = path.string();
    m_recordEnd = VsyncClock::Now() + seconds;
    m_recordStarted = false;
    m_recordFrames = 0;
    m_recordBytes = 0;
    m_keyframeRequested = true; // the file must start with a keyframe to be playable

    Log("recording %.1f s to %s", seconds, m_recordPath.c_str());
    return m_recordPath;
}

void FrameSink::HandleRecording(const EncodedFrame& frame)
{
    std::lock_guard l(m_recordMutex);
    if (!m_recordFile)
        return;

    if (!m_recordStarted) {
        if (!frame.isKeyframe)
            return;
        m_recordStarted = true;
    }
    fwrite(frame.data.data(), 1, frame.data.size(), m_recordFile);
    ++m_recordFrames;
    m_recordBytes += frame.data.size();

    if (VsyncClock::Now() >= m_recordEnd) {
        fclose(m_recordFile);
        m_recordFile = nullptr;
        Log("recording finished: %llu frames, %.1f MB -> %s", static_cast<unsigned long long>(m_recordFrames),
            m_recordBytes / (1024.0 * 1024.0), m_recordPath.c_str());
    }
}

std::string FrameSink::StatusLine()
{
    std::lock_guard l(m_statsMutex);
    return m_lastStatus;
}

void FrameSink::LogStatsIfDue()
{
    const double now = VsyncClock::Now();
    const double elapsed = now - m_statsStart;
    if (elapsed < 2.0)
        return;

    const uint64_t encoded = m_encoded.exchange(0);
    const uint64_t presented = m_presented.exchange(0);
    const uint64_t bytes = m_encodedBytes.exchange(0);
    const uint64_t keyframes = m_keyframes.exchange(0);
    const uint64_t encodeUs = m_encodeMicrosTotal.exchange(0);
    const uint64_t encodeMaxUs = m_encodeMicrosMax.exchange(0);
    const uint64_t latencyUs = m_latencyMicrosTotal.exchange(0);
    const uint64_t dropBusy = m_droppedBusy.exchange(0);
    const uint64_t dropStale = m_droppedStale.exchange(0);
    const uint64_t dropMutex = m_droppedMutex.exchange(0);
    m_skippedTotal += dropBusy + dropStale + dropMutex;
    m_statsStart = now;

    char line[384];
    if (encoded == 0) {
        snprintf(line, sizeof(line), "%.1f fps presented, encoder idle%s", presented / elapsed,
            m_encoderFailed ? " (unavailable)" : "");
    } else {
        snprintf(line, sizeof(line),
            "%.1f fps presented, %.1f fps encoded, %.1f Mbps, encode %.2f ms avg / %.2f ms max, "
            "present->encoded %.2f ms, %llu keyframes, dropped %llu busy / %llu stale / %llu mutex",
            presented / elapsed, encoded / elapsed, bytes * 8.0 / elapsed / 1e6,
            encodeUs / 1000.0 / encoded, encodeMaxUs / 1000.0, latencyUs / 1000.0 / encoded,
            static_cast<unsigned long long>(keyframes), static_cast<unsigned long long>(dropBusy),
            static_cast<unsigned long long>(dropStale), static_cast<unsigned long long>(dropMutex));
    }
    if (++m_windowsSinceLog >= 5) { // log every ~10 s, update the panel every ~2 s
        Log("%s", line);
        m_windowsSinceLog = 0;
    }
    std::lock_guard l(m_statsMutex);
    m_lastStatus = line;
    m_lastEncodeMs = encoded ? encodeUs / 1000.0 / encoded : 0.0;
    m_lastEncodeFps = encoded / elapsed;
    m_lastPresentFps = presented / elapsed;
    m_lastKeyframes = keyframes;
    m_lastFrameWaitMs = encoded ? std::max(0.0, (latencyUs - static_cast<double>(encodeUs)) / 1000.0 / encoded) : 0.0;
    m_lastSkipped = dropBusy + dropStale;
}

void FrameSink::UpdateFrameBudget(double presentTime)
{
    const double prev = m_lastFramePresent;
    m_lastFramePresent = presentTime;
    if (prev <= 0.0 || m_targetBitrate == 0)
        return;
    const double gap = presentTime - prev;
    if (gap <= 0.0 || gap > 0.5) { // a pause or a hitch isn't a frame rate: start over
        m_intervalCount = 0;
        return;
    }
    m_intervals[m_intervalPos] = gap;
    m_intervalPos = (m_intervalPos + 1) % 5;
    if (m_intervalCount < 5)
        ++m_intervalCount;
    if (m_intervalCount < 5)
        return;

    // Median of the last 5 gaps: one late frame doesn't count as the game slowing down.
    double sorted[5];
    std::memcpy(sorted, m_intervals, sizeof(sorted));
    std::sort(sorted, sorted + 5);
    const double refresh = std::max(30.0f, m_config.refreshRate);
    const double wanted = std::clamp(sorted[2] * refresh, 1.0, kMaxBudgetScale);

    const double now = VsyncClock::Now();
    bool apply = false;
    if (wanted < m_budgetScale * 0.9 || (wanted < m_budgetScale && wanted <= 1.05)) {
        // The game sped up: shrink at once, or the bigger frames would overrun the link.
        apply = true;
        m_scaleUpSince = 0.0;
    } else if (wanted > m_budgetScale * 1.1) {
        // Slowed down: only after it holds for half a second.
        if (m_scaleUpSince == 0.0)
            m_scaleUpSince = now;
        apply = now - m_scaleUpSince >= 0.5;
    } else {
        m_scaleUpSince = 0.0;
    }
    if (!apply)
        return;

    m_budgetScale = wanted <= 1.05 ? 1.0 : wanted;
    m_scaleUpSince = 0.0;
    m_lastBudgetScale = static_cast<float>(m_budgetScale);
    m_encoder->SetBitrate(static_cast<uint32_t>(std::min(4.0e9, m_targetBitrate * m_budgetScale)));
    if (now - m_lastBudgetLog >= 10.0) {
        m_lastBudgetLog = now;
        Log("frame budget: game at %.0f fps, each frame gets %.1fx the bits (link stays at %.0f Mbps)",
            1.0 / sorted[2], m_budgetScale, m_targetBitrate / 1e6);
    }
}

double FrameSink::LastEncodeMs()
{
    std::lock_guard l(m_statsMutex);
    return m_lastEncodeMs;
}

std::string FrameSink::StatsLines()
{
    std::lock_guard l(m_statsMutex);
    char b[448];
    snprintf(b, sizeof(b),
        "renderFps=%.1f\nencodeFps=%.1f\nencodeMs=%.2f\nkeyframes=%llu\nencoder=%d\nencoderName=%s\nframeWaitMs=%.1f\nframesSkipped=%llu\ngpuPriority=%s\nframeBudgetScale=%.2f\nframesSkippedTotal=%llu\n",
        m_lastPresentFps, m_lastEncodeFps, m_lastEncodeMs, static_cast<unsigned long long>(m_lastKeyframes), m_encoderFailed ? 0 : 1,
        m_encoderName.load(), m_lastFrameWaitMs, static_cast<unsigned long long>(m_lastSkipped), m_gpuPriority,
        m_lastBudgetScale.load(), static_cast<unsigned long long>(m_skippedTotal.load()));
    return b;
}

} // namespace fvr
