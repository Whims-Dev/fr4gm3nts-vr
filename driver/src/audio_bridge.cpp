#include "audio_bridge.h"

#include "log.h"

#include <xmmintrin.h>

#include <windows.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace fvr {

struct SampleFormat
{
    bool isFloat = true;
    uint32_t bits = 32;
    uint32_t channels = 2;
    uint32_t rate = 48000;
    uint32_t blockAlign = 8;
};

namespace {

// PKEY_Device_FriendlyName, spelled out so this file doesn't need INITGUID tricks.
const PROPERTYKEY kFriendlyName = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14 };

constexpr uint32_t kGameFramesPerPacket = 240; // 5 ms stereo at 48 kHz = 960 bytes
constexpr double kMicTargetSeconds = 0.03;     // jitter buffer before playing
constexpr double kMicMaxSeconds = 0.15;        // trim back to target above this

std::string Utf8(const std::wstring& w)
{
    if (w.empty())
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n - 1 : 0), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

// Finds an active endpoint whose friendly name contains `needle`; returns its ID.
std::wstring FindEndpoint(EDataFlow flow, const wchar_t* needle, std::wstring* nameOut = nullptr)
{
    ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))))
        return {};
    ComPtr<IMMDeviceCollection> list;
    if (FAILED(en->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &list)))
        return {};
    UINT count = 0;
    list->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> dev;
        ComPtr<IPropertyStore> props;
        if (FAILED(list->Item(i, &dev)) || FAILED(dev->OpenPropertyStore(STGM_READ, &props)))
            continue;
        PROPVARIANT name;
        PropVariantInit(&name);
        std::wstring friendly;
        if (SUCCEEDED(props->GetValue(kFriendlyName, &name)) && name.vt == VT_LPWSTR)
            friendly = name.pwszVal;
        PropVariantClear(&name);
        if (friendly.find(needle) == std::wstring::npos)
            continue;
        LPWSTR id = nullptr;
        if (FAILED(dev->GetId(&id)))
            continue;
        std::wstring result = id;
        CoTaskMemFree(id);
        if (nameOut)
            *nameOut = friendly;
        return result;
    }
    return {};
}

// Is one of the Steam endpoints we use turned off in Sound settings? (Playback side of both
// devices, recording side of the mic; Steam's speakers have other recording endpoints we ignore.)
bool SteamEndpointDisabled()
{
    ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))))
        return false;
    for (const auto& [flow, needle] : { std::pair{ eRender, L"Steam Streaming" }, std::pair{ eCapture, L"Steam Streaming Microphone" } }) {
        ComPtr<IMMDeviceCollection> list;
        UINT count = 0;
        if (FAILED(en->EnumAudioEndpoints(flow, DEVICE_STATE_DISABLED, &list)) || FAILED(list->GetCount(&count)))
            continue;
        for (UINT i = 0; i < count; ++i) {
            ComPtr<IMMDevice> dev;
            ComPtr<IPropertyStore> props;
            if (FAILED(list->Item(i, &dev)) || FAILED(dev->OpenPropertyStore(STGM_READ, &props)))
                continue;
            PROPVARIANT name;
            PropVariantInit(&name);
            const bool steam = SUCCEEDED(props->GetValue(kFriendlyName, &name)) && name.vt == VT_LPWSTR && wcsstr(name.pwszVal, needle) != nullptr;
            PropVariantClear(&name);
            if (steam)
                return true;
        }
    }
    return false;
}

ComPtr<IMMDevice> OpenEndpoint(const std::wstring& id)
{
    ComPtr<IMMDeviceEnumerator> en;
    ComPtr<IMMDevice> dev;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))))
        en->GetDevice(id.c_str(), &dev);
    return dev;
}

// IPolicyConfig: the undocumented interface the Sound control panel uses to set an endpoint's
// "Default Format" (EarTrumpet and SoundSwitch use the same one). Only the first methods are declared;
// the vtable order up to SetDeviceFormat is what matters.
MIDL_INTERFACE("f8679f50-850a-41cf-9c72-430f290290c8")
IPolicyConfig : public IUnknown
{
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR id, WAVEFORMATEX** format) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR id, INT useDefault, WAVEFORMATEX** format) = 0;
    virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR id) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR id, WAVEFORMATEX* endpointFormat, WAVEFORMATEX* mixFormat) = 0;
};
const CLSID kPolicyConfigClient = { 0x870af99c, 0x171d, 0x4f9e, { 0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9 } };

// The shared-mode mix format: float32 almost always, PCM16/32 handled too.
SampleFormat Describe(const WAVEFORMATEX* f)
{
    SampleFormat s;
    s.channels = f->nChannels;
    s.rate = f->nSamplesPerSec;
    s.bits = f->wBitsPerSample;
    s.blockAlign = f->nBlockAlign;
    s.isFloat = f->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
    if (f->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(f);
        s.isFloat = ext->SubFormat.Data1 == 3; // KSDATAFORMAT_SUBTYPE_IEEE_FLOAT
    }
    return s;
}

std::string FormatName(const SampleFormat& f);

// An endpoint's "Default Format" in words, with the valid bits when they differ (24 in 32).
std::string DeviceFormatName(const WAVEFORMATEX* f)
{
    std::string s = FormatName(Describe(f));
    if (f->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        const WORD valid = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(f)->Samples.wValidBitsPerSample;
        if (valid && valid != f->wBitsPerSample)
            s += " (" + std::to_string(valid) + " valid)";
    }
    return s;
}

// Steam's virtual mic passes the bytes from its playback side ("Speakers (Steam Streaming
// Microphone)") to its recording side as they are, so the two "Default Format"s must be identical:
// rate, channels AND bit depth. A different rate makes the voice slowed and deep; a different bit
// depth (seen: recording side 24 bit) makes it delayed, slowed and chopped like a noise gate. Gives
// the recording side the playback side's exact format. Logs both whenever they change.
// Returns false when they differ and couldn't be matched.
bool MatchMicFormats(const std::wstring& renderId, const std::wstring& recordingId, bool quiet)
{
    ComPtr<IPolicyConfig> policy;
    if (FAILED(CoCreateInstance(kPolicyConfigClient, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&policy)))) {
        if (!quiet)
            Log("audio: can't check the virtual microphone's formats");
        return true;
    }
    bool ok = true;
    WAVEFORMATEX *play = nullptr, *rec = nullptr, *playMix = nullptr;
    if (SUCCEEDED(policy->GetDeviceFormat(renderId.c_str(), 0, &play)) &&
        SUCCEEDED(policy->GetDeviceFormat(recordingId.c_str(), 0, &rec)) &&
        SUCCEEDED(policy->GetMixFormat(renderId.c_str(), &playMix))) {
        static std::string s_lastSeen;   // both sides as last logged: log again only when it changes
        static bool s_failedOnce = false; // log a failure to match once, not every 2 s
        const std::string playName = DeviceFormatName(play), recName = DeviceFormatName(rec);
        const std::string seen = "playback side " + playName + ", recording side " + recName;
        if (playName == recName) {
            if (!quiet || seen != s_lastSeen)
                Log("audio: virtual microphone sides match (%s)", playName.c_str());
            s_failedOnce = false;
        } else {
            const HRESULT hr = policy->SetDeviceFormat(recordingId.c_str(), play, playMix);
            if (SUCCEEDED(hr) || !s_failedOnce)
                Log("audio: virtual microphone %s: %s (0x%08lx)", seen.c_str(),
                    SUCCEEDED(hr) ? "gave the recording side the playback side's format"
                                  : "COULD NOT match them, the voice will sound slowed or choppy",
                    static_cast<unsigned long>(hr));
            s_failedOnce = FAILED(hr);
            ok = SUCCEEDED(hr);
        }
        s_lastSeen = seen;
    } else if (!quiet) {
        Log("audio: can't read the virtual microphone's formats");
    }
    CoTaskMemFree(play);
    CoTaskMemFree(rec);
    CoTaskMemFree(playMix);
    return ok;
}

float ReadSample(const BYTE* frame, const SampleFormat& f, uint32_t ch)
{
    if (f.isFloat)
        return reinterpret_cast<const float*>(frame)[ch];
    if (f.bits == 16)
        return reinterpret_cast<const int16_t*>(frame)[ch] / 32768.0f;
    if (f.bits == 32)
        return static_cast<float>(reinterpret_cast<const int32_t*>(frame)[ch] / 2147483648.0);
    return 0.0f;
}

void WriteSample(BYTE* frame, const SampleFormat& f, uint32_t ch, float v)
{
    v = std::clamp(v, -1.0f, 1.0f);
    if (f.isFloat)
        reinterpret_cast<float*>(frame)[ch] = v;
    else if (f.bits == 16)
        reinterpret_cast<int16_t*>(frame)[ch] = static_cast<int16_t>(v * 32767.0f);
    else if (f.bits == 32)
        reinterpret_cast<int32_t*>(frame)[ch] = static_cast<int32_t>(v * 2147483647.0);
}

int16_t ToInt16(float v)
{
    return static_cast<int16_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f));
}

std::string FormatName(const SampleFormat& f)
{
    char b[64];
    snprintf(b, sizeof(b), "%u Hz %u ch %s%u", f.rate, f.channels, f.isFloat ? "float" : "int", f.bits);
    return b;
}

} // namespace

bool AudioBridge::Start(PacketSender sendAudio, DevicesChanged onDevices)
{
    m_send = std::move(sendAudio);
    m_onDevices = std::move(onDevices);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    m_micRing.assign(proto::kAudioRate, 0); // 1 s of mono
    m_running = true;
    FindSteamDevices(false); // the IDs SteamVR gets when it activates the headset
    m_captureThread = std::thread(&AudioBridge::CaptureThread, this);
    m_monitorRing.assign(48000, 0.0f); // (1 s at 48 kHz: plenty, it's kept to ~60 ms)
    m_monitorThread = std::thread(&AudioBridge::MonitorThread, this);
    return true;
}

void AudioBridge::FindSteamDevices(bool tellHeadset)
{
    std::wstring gameName, micName, recName;
    const bool hadGame = !m_gameRenderId.empty(), hadMic = !m_micRenderId.empty();
    if (!hadGame) {
        m_gameRenderId = FindEndpoint(eRender, L"Steam Streaming Speakers", &gameName);
        if (!m_gameRenderId.empty())
            Log("audio: game sound through '%s'", Utf8(gameName).c_str());
    }
    if (!hadMic) {
        const std::wstring render = FindEndpoint(eRender, L"Steam Streaming Microphone", &micName);
        const std::wstring recording = FindEndpoint(eCapture, L"Steam Streaming Microphone", &recName);
        if (!render.empty() && !recording.empty()) {
            m_micRenderId = render;
            m_recordingId = Utf8(recording);
            Log("audio: headset mic into '%s' (apps hear '%s')", Utf8(micName).c_str(), Utf8(recName).c_str());
            if (m_running) {
                m_micThread = std::thread(&AudioBridge::MicThread, this);
                m_micStarted = true;
            }
        }
    }
    m_playbackId = Utf8(m_gameRenderId);
    const bool changed = hadGame != !m_gameRenderId.empty() || hadMic != !m_micRenderId.empty();
    const bool missing = m_gameRenderId.empty() || m_micRenderId.empty();
    const bool off = missing && SteamEndpointDisabled();
    if (off != m_steamAudioOff.exchange(off) && off)
        Log("audio: some of Steam's audio devices are turned off in Sound settings");
    if (!tellHeadset) {
        if (m_gameRenderId.empty())
            Log("audio: 'Steam Streaming Speakers' not found - game sound from the PC's default output for now");
        if (m_micRenderId.empty())
            Log("audio: Steam's virtual microphone not found - no headset mic until it's added (the installer does)");
    } else if (changed && m_onDevices) {
        m_onDevices(m_playbackId, m_recordingId);
    }
}

void AudioBridge::Stop()
{
    m_running = false;
    if (m_monitorThread.joinable())
        m_monitorThread.join();
    if (m_captureThread.joinable())
        m_captureThread.join(); // after this nothing starts the mic thread
    if (m_micThread.joinable())
        m_micThread.join();
}

// ---- game audio: loopback-capture Steam Streaming Speakers (else the PC's default output), send to the headset ----

void AudioBridge::CaptureThread()
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST); // (late wake-ups = audio arriving in bursts)
    SetThreadDescription(GetCurrentThread(), L"FragmentsVR game audio");
    std::vector<int16_t> pending; // interleaved stereo
    std::vector<uint8_t> packet(sizeof(proto::AudioPacketHeader) + kGameFramesPerPacket * 4);
    auto defaultOutput = [] {
        ComPtr<IMMDeviceEnumerator> en;
        ComPtr<IMMDevice> dev;
        LPWSTR id = nullptr;
        std::wstring result;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) &&
            SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) && SUCCEEDED(dev->GetId(&id))) {
            result = id;
            CoTaskMemFree(id);
        }
        return result;
    };
    // Every 2 s: are Steam's devices there now (added while SteamVR runs), and if we're on the
    // default output, is it still the default?
    auto lastLook = std::chrono::steady_clock::now();
    // Windows sets this when captured sound is ready (each audio period, ~10 ms): no 2 ms polling.
    HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    while (m_running) {
        const std::wstring source = m_gameRenderId.empty() ? defaultOutput() : m_gameRenderId;
        m_gameSource = source.empty() ? 0 : m_gameRenderId.empty() ? 2 : 1;
        {
            std::lock_guard l(m_monitorMutex);
            m_captureSource = source;
        }
        ComPtr<IMMDevice> dev = source.empty() ? nullptr : OpenEndpoint(source);
        ComPtr<IAudioClient> client;
        ComPtr<IAudioCaptureClient> capture;
        WAVEFORMATEX* mix = nullptr;
        HRESULT hr = E_FAIL;
        bool evented = false;
        if (dev && SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client)) && SUCCEEDED(client->GetMixFormat(&mix))) {
            if (ready) {
                hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                    500000 /* 50 ms: room for a late wake-up */, 0, mix, nullptr);
                evented = SUCCEEDED(hr) && SUCCEEDED(client->SetEventHandle(ready));
                if (!evented) { // a fresh client (one Initialize each), polled as before
                    client.Reset();
                    hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client);
                }
            }
            if (!evented && client)
                hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 500000 /* 50 ms: room for a late wake-up */, 0, mix, nullptr);
            if (SUCCEEDED(hr))
                hr = client->GetService(IID_PPV_ARGS(&capture));
            if (SUCCEEDED(hr))
                hr = client->Start();
        }
        const SampleFormat fmt = mix ? Describe(mix) : SampleFormat{};
        if (mix)
            CoTaskMemFree(mix);
        if (FAILED(hr)) {
            static unsigned long long fails = 0;
            if (!source.empty() && LogThisTime(fails, 30))
                Log("audio: loopback capture failed (0x%08lx, %llu times)", static_cast<unsigned long>(hr), fails);
            m_gameSource = 0;
            for (int i = 0; i < 20 && m_running; ++i)
                Sleep(100);
            FindSteamDevices(true);
            continue;
        }
        {
            std::lock_guard l(m_formatMutex); // (StatusLine reads it on another thread)
            m_captureFormat = FormatName(fmt);
        }
        Log("audio: capturing game sound from %s (%s, %s)", m_gameRenderId.empty() ? "the PC's default output" : "Steam Streaming Speakers",
            m_captureFormat.c_str(), evented ? "event-driven" : "polled");
        pending.clear();
        bool reopen = false;
        while (m_running && !reopen) {
            // Nothing playing = no events: the timeout keeps the device checks below going.
            if (evented)
                WaitForSingleObject(ready, 20);
            else
                Sleep(2);
            UINT32 next = 0;
            // A failed call means the stream is gone (Windows audio restarted, the device was turned off or
            // its format changed): open it again, like the mic does. (2026-12-08: after an audio service
            // restart this loop kept polling a dead stream, and the headset got no game sound until SteamVR
            // restarted.)
            HRESULT streamHr = S_OK;
            while (SUCCEEDED(streamHr = capture->GetNextPacketSize(&next)) && next > 0) {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                if (FAILED(streamHr = capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr)))
                    break;
                const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
                const float volume = m_gameVolume.load();
                float blockPeak = 0.0f;
                double blockSquares = 0.0;
                for (UINT32 i = 0; i < frames; ++i) {
                    const BYTE* frame = data + static_cast<size_t>(i) * fmt.blockAlign;
                    float l = 0, r = 0;
                    if (!silent) {
                        l = ReadSample(frame, fmt, 0) * volume;
                        r = (fmt.channels > 1 ? ReadSample(frame, fmt, 1) : ReadSample(frame, fmt, 0)) * volume;
                    }
                    blockPeak = std::max({ blockPeak, std::fabs(l), std::fabs(r) });
                    blockSquares += 0.5 * (static_cast<double>(l) * l + static_cast<double>(r) * r);
                    pending.push_back(ToInt16(l));
                    pending.push_back(ToInt16(r));
                }
                m_gameLevel.Add(blockPeak, blockSquares, frames);
                capture->ReleaseBuffer(frames);
            }
            if (FAILED(streamHr)) {
                Log("audio: game sound stream lost (0x%08lx), reopening", static_cast<unsigned long>(streamHr));
                pending.clear();
                for (int i = 0; i < 5 && m_running; ++i) // give Windows audio a moment to come back
                    Sleep(100);
                FindSteamDevices(true); // device ids can change when it does
                break;
            }

            size_t offset = 0;
            while (pending.size() - offset >= kGameFramesPerPacket * 2) {
                proto::AudioPacketHeader h{};
                h.type = static_cast<uint8_t>(proto::StreamType::Audio);
                h.channels = 2;
                h.frames = kGameFramesPerPacket;
                h.sequence = m_sequence++;
                h.sampleRate = fmt.rate;
                std::memcpy(packet.data(), &h, sizeof(h));
                std::memcpy(packet.data() + sizeof(h), pending.data() + offset, kGameFramesPerPacket * 4);
                if (m_send)
                    m_send(packet.data(), packet.size());
                ++m_packetsSent;
                offset += kGameFramesPerPacket * 2;
            }
            pending.erase(pending.begin(), pending.begin() + static_cast<ptrdiff_t>(offset));

            const auto now = std::chrono::steady_clock::now();
            if (now - lastLook > std::chrono::seconds(2)) {
                lastLook = now;
                const bool hadSpeakers = !m_gameRenderId.empty();
                if (m_gameRenderId.empty() || m_micRenderId.empty())
                    FindSteamDevices(true);
                // Steam's speakers just appeared, or the default output changed: capture the new one.
                reopen = (!hadSpeakers && !m_gameRenderId.empty()) || (m_gameRenderId.empty() && defaultOutput() != source);
            }
        }
        client->Stop();
    }
    if (ready)
        CloseHandle(ready);
    CoUninitialize();
}
// ---- microphone: play the headset mic into Steam's virtual microphone ----

void AudioBridge::OnMicPacket(const proto::AudioPacketHeader& h, const int16_t* samples)
{
    if (h.channels == 0 || h.frames == 0 || h.sampleRate < 8000)
        return;
    std::lock_guard l(m_micMutex);
    if (h.sampleRate != m_micRate) {
        m_micRate = h.sampleRate;
        m_micRead = m_micFill = 0;
        m_micPrimed = false;
    }
    const size_t cap = m_micRing.size();
    if (cap == 0) // (not started yet: the headset can connect a moment before the bridge is)
        return;
    for (uint32_t i = 0; i < h.frames; ++i) {
        if (m_micFill == cap) { // full: drop the oldest
            m_micRead = (m_micRead + 1) % cap;
            --m_micFill;
        }
        m_micRing[(m_micRead + m_micFill) % cap] = samples[static_cast<size_t>(i) * h.channels];
        ++m_micFill;
    }
    // Keep latency bounded if the PC device drains slower than the headset records.
    const size_t maxFill = static_cast<size_t>(kMicMaxSeconds * m_micRate);
    if (m_micFill > maxFill) {
        const size_t target = static_cast<size_t>(kMicTargetSeconds * m_micRate);
        m_micRead = (m_micRead + (m_micFill - target)) % cap;
        m_micFill = target;
    }
    ++m_micPackets;
    {
        // Level as others will hear it: after the gain the mic thread applies.
        const float gain = m_micGain.load();
        float peak = 0.0f;
        double squares = 0.0, rawSquares = 0.0;
        const size_t count = static_cast<size_t>(h.frames) * h.channels;
        for (size_t i = 0; i < count; ++i) {
            const double raw = samples[i] / 32768.0;
            rawSquares += raw * raw;
            m_micClipped += samples[i] >= 32700 || samples[i] <= -32700;
            const float v = std::min(std::fabs(samples[i] / 32768.0f * gain), 1.0f);
            peak = std::max(peak, v);
            squares += static_cast<double>(v) * v;
        }
        m_micLevel.Add(peak, squares, count);
        const double rawDb = 10.0 * std::log10(rawSquares / static_cast<double>(count) + 1e-10); // -100 = silence
        ++m_micLoudness[static_cast<size_t>(std::clamp(std::lround(rawDb) + 100L, 0L, 100L))];
    }
}

void AudioBridge::MicThread()
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    SetThreadDescription(GetCurrentThread(), L"FragmentsVR mic");
    // Tiny numbers as zero (flush-to-zero + denormals-are-zero): the voice's reverb and filters decay into denormals in
    // the quiet between words, and those run ~100x slower, enough to make the mic late (crackle / buzz).
    _mm_setcsr(_mm_getcsr() | 0x8040);
    const std::wstring recording = FindEndpoint(eCapture, L"Steam Streaming Microphone");
    bool firstOpen = true;
    // Reopens whenever the stream dies: changing either side's format in Sound settings (or our
    // own MatchMicFormats) invalidates it, and before this the mic then stayed silent until SteamVR
    // restarted.
    while (m_running) {
        if (!firstOpen) {
            for (int i = 0; i < 10 && m_running; ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (!m_running)
                break;
        }
        if (!recording.empty())
            m_micFormatsOk = MatchMicFormats(m_micRenderId, recording, !firstOpen);
        const bool quiet = !firstOpen;
        firstOpen = false;
        ComPtr<IMMDevice> dev = OpenEndpoint(m_micRenderId);
        ComPtr<IAudioClient> client;
        WAVEFORMATEX* mix = nullptr;
        if (!dev || FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client)) ||
            FAILED(client->GetMixFormat(&mix))) {
            if (!quiet)
                Log("audio: can't open the virtual microphone, retrying");
            continue;
        }
        const SampleFormat fmt = Describe(mix);
        {
            std::lock_guard l(m_formatMutex);
            m_micFormat = FormatName(fmt);
        }
        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 200000, 0, mix, nullptr);
        CoTaskMemFree(mix);
        ComPtr<IAudioRenderClient> render;
        UINT32 bufferFrames = 0;
        if (FAILED(hr) || FAILED(client->SetEventHandle(event)) || FAILED(client->GetBufferSize(&bufferFrames)) ||
            FAILED(client->GetService(IID_PPV_ARGS(&render))) || FAILED(client->Start())) {
            if (!quiet)
                Log("audio: virtual microphone playback failed (0x%08lx), retrying", static_cast<unsigned long>(hr));
            CloseHandle(event);
            continue;
        }
        Log("audio: virtual microphone ready (%s)", m_micFormat.c_str());
        RunMicStream(client.Get(), render.Get(), event, bufferFrames, fmt, recording);
        client->Stop();
        CloseHandle(event);
    }
    CoUninitialize();
}

void AudioBridge::LogMicLoudness(int mode)
{
    std::array<uint32_t, 101> bins;
    uint64_t clipped;
    {
        std::lock_guard l(m_micMutex);
        bins = m_micLoudness;
        clipped = m_micClipped;
        m_micLoudness.fill(0);
        m_micClipped = 0;
    }
    uint64_t total = 0;
    for (uint32_t n : bins)
        total += n;
    if (total < 500) // under 5 s of mic: nothing to say
        return;
    // The bin below which `part` of the packets from bin `from` up lie, in dBFS.
    auto level = [&bins](size_t from, double part) {
        uint64_t all = 0, seen = 0;
        for (size_t i = from; i < bins.size(); ++i)
            all += bins[i];
        for (size_t i = from; i < bins.size(); ++i) {
            seen += bins[i];
            if (seen >= static_cast<uint64_t>(all * part) + 1)
                return static_cast<int>(i) - 100;
        }
        return 0;
    };
    // Speech = clearly above the quiet parts (and never under -53, which is room noise).
    const int quiet = level(0, 0.1);
    const size_t from = static_cast<size_t>(std::clamp(std::max(quiet, -65) + 12 + 100, 0, 100));
    uint64_t speech = 0;
    for (size_t i = from; i < bins.size(); ++i)
        speech += bins[i];
    static const char* const kModes[] = { "voice call", "speech", "raw" };
    const char* name = kModes[std::clamp(mode, 0, 2)];
    if (speech < 100)
        Log("audio: mic from the headset (%s mode): no speech in %.0f s, quiet parts %d dBFS", name, total / 100.0, quiet);
    else
        Log("audio: mic from the headset (%s mode): speech %d dBFS (loudest %d), %.0f s of %.0f s, quiet parts %d dBFS, %llu clipped samples",
            name, level(from, 0.5), level(from, 0.95), speech / 100.0, total / 100.0, quiet, static_cast<unsigned long long>(clipped));
}

void AudioBridge::SetVoice(const voicefx::Params& p)
{
    {
        std::lock_guard l(m_voiceMutex);
        m_voiceWanted = p;
    }
    m_voiceOn = p.on;
    ++m_voiceVersion;
}

void AudioBridge::StartVoiceTest()
{
    int idle = 0;
    if (m_testState.compare_exchange_strong(idle, 1)) {
        m_testProgress = 0;
        m_testStartedMs = static_cast<int64_t>(GetTickCount64());
        Log("voice: test recording started");
    }
}

void AudioBridge::RunMicStream(IAudioClient* client, IAudioRenderClient* render, void* event, uint32_t bufferFrames,
    const SampleFormat& fmt, const std::wstring& recording)
{
    double phase = 0.0; // fractional position between ring samples (resampling)
    uint64_t voiceVersion = ~0ull;
    std::vector<float> monitor; // this buffer's samples for Hear yourself
    m_voice.Init(static_cast<float>(fmt.rate));
    const size_t testFrames = static_cast<size_t>(fmt.rate) * 5;
    auto lastFormatLook = std::chrono::steady_clock::now();
    // For the log: Windows' own level on the virtual mic (apps hear the voice through it; other programs can
    // move it) whenever it changes, and how loud the headset sends the voice.
    ComPtr<IAudioEndpointVolume> windowsLevel;
    if (ComPtr<IMMDevice> dev = recording.empty() ? nullptr : OpenEndpoint(recording))
        dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, &windowsLevel);
    auto lastLoudness = lastFormatLook;
    int loudnessMode = m_micMode.load();
    auto logLevels = [&] {
        float db = 0.0f, part = 0.0f;
        if (windowsLevel && SUCCEEDED(windowsLevel->GetMasterVolumeLevel(&db)) && SUCCEEDED(windowsLevel->GetMasterVolumeLevelScalar(&part)) &&
            std::fabs(db - m_windowsMicDb) > 0.1f) {
            m_windowsMicDb = db;
            Log("audio: Windows' level for the virtual microphone: %.0f%% (%+.1f dB)", part * 100.0f, db);
        }
        const auto now = std::chrono::steady_clock::now();
        const int mode = m_micMode.load();
        if (mode != loudnessMode || now - lastLoudness > std::chrono::minutes(5)) {
            LogMicLoudness(loudnessMode);
            loudnessMode = mode;
            lastLoudness = now;
        }
    };
    logLevels();
    while (m_running) {
        WaitForSingleObject(event, 100);
        // Someone may change the recording side's format by hand while we play: match it again.
        if (!recording.empty() && std::chrono::steady_clock::now() - lastFormatLook > std::chrono::seconds(2)) {
            lastFormatLook = std::chrono::steady_clock::now();
            m_micFormatsOk = MatchMicFormats(m_micRenderId, recording, true);
            logLevels();
        }
        UINT32 padding = 0;
        HRESULT hr = client->GetCurrentPadding(&padding);
        if (FAILED(hr)) {
            Log("audio: virtual microphone stream lost (0x%08lx), reopening", static_cast<unsigned long>(hr));
            return;
        }
        const UINT32 frames = bufferFrames - padding;
        if (frames == 0)
            continue;
        BYTE* out = nullptr;
        hr = render->GetBuffer(frames, &out);
        if (FAILED(hr)) {
            Log("audio: virtual microphone stream lost (0x%08lx), reopening", static_cast<unsigned long>(hr));
            return;
        }

        if (m_voiceVersion.load() != voiceVersion) {
            voiceVersion = m_voiceVersion.load();
            std::lock_guard l(m_voiceMutex);
            m_voice.Set(m_voiceWanted);
        }
        const bool voiceOn = m_voiceOn.load();
        const bool muted = m_micMuted.load();
        const float monitorVolume = m_monitorVolume.load();
        if (monitorVolume > 0.0f)
            monitor.assign(frames, 0.0f);
        bool testing = m_testState.load() == 1;
        if (testing && static_cast<int64_t>(GetTickCount64()) - m_testStartedMs.load() > 9000) { // no mic coming in
            std::lock_guard l(m_micMutex);
            m_testRaw.clear();
            m_testState = 0;
            testing = false;
            Log("voice: test dropped (no mic sound arrived)");
        }
        bool wroteAny = false;
        {
            std::lock_guard l(m_micMutex);
            const size_t cap = m_micRing.size();
            const double step = static_cast<double>(m_micRate) / fmt.rate;
            const float gain = m_micGain.load();
            if (!m_micPrimed && m_micFill >= static_cast<size_t>(kMicTargetSeconds * m_micRate))
                m_micPrimed = true;
            for (UINT32 i = 0; i < frames; ++i) {
                float v = 0.0f;
                if (m_micPrimed) {
                    if (m_micFill < 2) {
                        m_micPrimed = false; // ran dry: wait to refill before playing again
                        ++m_micUnderruns;
                    } else {
                        const float s0 = m_micRing[m_micRead] / 32768.0f;
                        const float s1 = m_micRing[(m_micRead + 1) % cap] / 32768.0f;
                        v = (s0 + (s1 - s0) * static_cast<float>(phase)) * gain;
                        if (testing && m_testRaw.size() < testFrames)
                            m_testRaw.push_back(v);
                        if (voiceOn)
                            v = m_voice.Process(v);
                        if (muted)
                            v = 0.0f;
                        if (monitorVolume > 0.0f)
                            monitor[i] = v * monitorVolume;
                        phase += step;
                        while (phase >= 1.0 && m_micFill > 1) {
                            phase -= 1.0;
                            m_micRead = (m_micRead + 1) % cap;
                            --m_micFill;
                        }
                        wroteAny = true;
                    }
                }
                BYTE* frame = out + static_cast<size_t>(i) * fmt.blockAlign;
                for (uint32_t ch = 0; ch < fmt.channels; ++ch)
                    WriteSample(frame, fmt, ch, v);
            }
        }
        render->ReleaseBuffer(frames, wroteAny ? 0 : AUDCLNT_BUFFERFLAGS_SILENT);
        if (monitorVolume > 0.0f) { // to Hear yourself (latest kept: past ~60 ms queued, the oldest go)
            std::lock_guard l(m_monitorMutex);
            const size_t cap = m_monitorRing.size();
            m_monitorRate = fmt.rate;
            for (float s : monitor) {
                if (m_monitorFill == cap) {
                    m_monitorRead = (m_monitorRead + 1) % cap;
                    --m_monitorFill;
                }
                m_monitorRing[(m_monitorRead + m_monitorFill) % cap] = s;
                ++m_monitorFill;
            }
            const size_t most = fmt.rate * 60 / 1000;
            if (m_monitorFill > most) {
                m_monitorRead = (m_monitorRead + (m_monitorFill - most)) % cap;
                m_monitorFill = most;
            }
        }
        if (testing) {
            m_testProgress = static_cast<float>(m_testRaw.size()) / testFrames;
            if (m_testRaw.size() >= testFrames)
                FinishVoiceTest(static_cast<int>(fmt.rate));
        }
    }
}

// The test's 5 seconds, run through the voice as it is now (on or off) on a processor of its own,
// into %TEMP%\FragmentsVR-voice-test.wav. Mic thread, outside the ring's lock (~20 ms).
void AudioBridge::FinishVoiceTest(int rate)
{
    m_testState = 2;
    voicefx::Params p;
    {
        std::lock_guard l(m_voiceMutex);
        p = m_voiceWanted;
    }
    voicefx::Processor fx;
    fx.Init(static_cast<float>(rate));
    fx.Set(p);
    std::vector<float> out(m_testRaw.size());
    for (size_t i = 0; i < out.size(); ++i)
        out[i] = fx.Process(m_testRaw[i]);
    m_testRaw.clear();
    char dir[MAX_PATH] = {};
    GetTempPathA(MAX_PATH, dir);
    const std::string file = std::string(dir) + "FragmentsVR-voice-test.wav";
    const bool ok = voicefx::WriteWav(file.c_str(), out, rate);
    {
        std::lock_guard l(m_voiceMutex);
        m_testFile = ok ? file : std::string();
    }
    Log("voice: test %s", ok ? "written" : "couldn't be written");
    ++m_testCount;
    m_testState = 0;
}

// Hear yourself: while it's on, a stream of our own plays the mic (as others hear it) into the endpoint the
// game audio is captured from; its loopback then carries it to the headset with the game. Off: no stream.
void AudioBridge::MonitorThread()
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    SetThreadDescription(GetCurrentThread(), L"FragmentsVR hear yourself");
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    while (m_running) {
        if (m_monitorVolume.load() <= 0.0f) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        std::wstring target;
        {
            std::lock_guard l(m_monitorMutex);
            target = m_captureSource;
            m_monitorRead = m_monitorFill = 0; // start fresh (no stale voice)
        }
        ComPtr<IMMDevice> dev = target.empty() ? nullptr : OpenEndpoint(target);
        ComPtr<IAudioClient> client;
        ComPtr<IAudioRenderClient> render;
        WAVEFORMATEX* mix = nullptr;
        UINT32 bufferFrames = 0;
        if (!dev || FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client)) || FAILED(client->GetMixFormat(&mix))) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            continue;
        }
        const SampleFormat fmt = Describe(mix);
        HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 200000, 0, mix, nullptr);
        CoTaskMemFree(mix);
        if (FAILED(hr) || FAILED(client->SetEventHandle(event)) || FAILED(client->GetBufferSize(&bufferFrames)) ||
            FAILED(client->GetService(IID_PPV_ARGS(&render))) || FAILED(client->Start())) {
            static unsigned long long fails = 0;
            if (LogThisTime(fails, 30))
                Log("audio: hear yourself can't play (0x%08lx, %llu times)", static_cast<unsigned long>(hr), fails);
            std::this_thread::sleep_for(std::chrono::seconds(2));
            continue;
        }
        Log("audio: hear yourself on");
        double phase = 0;
        bool primed = false;
        while (m_running && m_monitorVolume.load() > 0.0f) {
            WaitForSingleObject(event, 100);
            {
                std::lock_guard l(m_monitorMutex);
                if (m_captureSource != target)
                    break; // the game audio moved: follow it
            }
            UINT32 padding = 0;
            if (FAILED(client->GetCurrentPadding(&padding)))
                break;
            // Keep only ~20 ms queued in Windows: the rest of the delay is the trip to the headset.
            const UINT32 want = std::min<UINT32>(bufferFrames, fmt.rate / 50);
            if (padding >= want)
                continue;
            const UINT32 frames = want - padding;
            BYTE* out = nullptr;
            if (FAILED(render->GetBuffer(frames, &out)))
                break;
            bool any = false;
            {
                std::lock_guard l(m_monitorMutex);
                const size_t cap = m_monitorRing.size();
                const double step = static_cast<double>(m_monitorRate) / fmt.rate;
                if (!primed && m_monitorFill >= m_monitorRate / 100) // 10 ms in hand before starting
                    primed = true;
                for (UINT32 i = 0; i < frames; ++i) {
                    float v = 0;
                    if (primed && m_monitorFill >= 2) {
                        const float s0 = m_monitorRing[m_monitorRead], s1 = m_monitorRing[(m_monitorRead + 1) % cap];
                        v = s0 + (s1 - s0) * static_cast<float>(phase);
                        phase += step;
                        while (phase >= 1.0 && m_monitorFill > 1) {
                            phase -= 1.0;
                            m_monitorRead = (m_monitorRead + 1) % cap;
                            --m_monitorFill;
                        }
                        any = true;
                    } else {
                        primed = false;
                    }
                    BYTE* frame = out + static_cast<size_t>(i) * fmt.blockAlign;
                    for (uint32_t ch = 0; ch < fmt.channels; ++ch)
                        WriteSample(frame, fmt, ch, v);
                }
            }
            render->ReleaseBuffer(frames, any ? 0 : AUDCLNT_BUFFERFLAGS_SILENT);
        }
        client->Stop();
        Log("audio: hear yourself off");
    }
    CloseHandle(event);
    CoUninitialize();
}

std::string AudioBridge::LevelLines()
{
    auto take = [](LevelMeter& m, float* rmsDb, float* peakDb) {
        float peak;
        double squares;
        uint64_t n;
        {
            std::lock_guard l(m.mutex);
            peak = m.peak;
            squares = m.sumSquares;
            n = m.samples;
            m.peak = 0.0f;
            m.sumSquares = 0.0;
            m.samples = 0;
        }
        const double rms = n ? std::sqrt(squares / n) : 0.0;
        *rmsDb = rms > 1e-5 ? static_cast<float>(20.0 * std::log10(rms)) : -100.0f;
        *peakDb = peak > 1e-5f ? 20.0f * std::log10(peak) : -100.0f;
    };
    float micRms, micPeak, gameRms, gamePeak;
    take(m_micLevel, &micRms, &micPeak);
    take(m_gameLevel, &gameRms, &gamePeak);
    char b[160];
    snprintf(b, sizeof(b), "micRms=%.1f\nmicPeak=%.1f\ngameRms=%.1f\ngamePeak=%.1f\n", micRms, micPeak, gameRms, gamePeak);
    return b;
}

std::string AudioBridge::StatsLines()
{
    // "Active" = data moved since the panel last asked (it asks every ~0.5 s).
    const uint64_t game = m_packetsSent.load(), mic = m_micPackets.load();
    char b[160];
    // gameSource: 0 none, 1 Steam Streaming Speakers, 2 the PC's default output. micDevice: Steam's virtual mic exists.
    // steamAudioOff: some of Steam's endpoints are turned off in Sound settings. micFormats: 0 = its two sides differ.
    snprintf(b, sizeof(b), "gameAudio=%d\nmic=%d\ngameSource=%d\nmicDevice=%d\nsteamAudioOff=%d\nmicFormats=%d\n",
        game != m_statsGame ? 1 : 0, mic != m_statsMic ? 1 : 0, m_gameSource.load(), m_micStarted.load() ? 1 : 0,
        m_steamAudioOff.load() ? 1 : 0, m_micFormatsOk.load() ? 1 : 0);
    m_statsGame = game;
    m_statsMic = mic;
    std::string lines = b;
    {
        std::lock_guard l(m_voiceMutex);
        snprintf(b, sizeof(b), "voice=1\nhearSelf=1\nvoiceTest=%d\nvoiceTestProgress=%.2f\nvoiceTestCount=%d\n", m_testState.load(), m_testProgress.load(),
            m_testCount.load());
        lines += b;
        lines += "voiceTestFile=" + m_testFile + "\n";
    }
    return lines;
}

std::string AudioBridge::StatusLine()
{
    std::string game, mic;
    {
        std::lock_guard l(m_formatMutex); // (the audio threads set them as their streams reopen)
        game = m_captureFormat;
        mic = m_micFormat;
    }
    char line[256];
    snprintf(line, sizeof(line), "audio: game %s, %llu packets sent; mic %s, %llu packets in, %llu underruns",
        game.empty() ? "off" : game.c_str(), static_cast<unsigned long long>(m_packetsSent.load()),
        mic.empty() ? "off" : mic.c_str(), static_cast<unsigned long long>(m_micPackets.load()),
        static_cast<unsigned long long>(m_micUnderruns.load()));
    return line;
}

} // namespace fvr
