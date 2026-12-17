#include "audio.h"

#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <xmmintrin.h>

using Microsoft::WRL::ComPtr;

namespace {

std::string Narrow(const wchar_t* w)
{
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1)
        WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

ComPtr<IMMDeviceEnumerator> Enumerator()
{
    ComPtr<IMMDeviceEnumerator> e;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&e));
    return e;
}

// Float at 48 kHz, `channels` wide; WASAPI converts from the device's own format (AUTOCONVERTPCM).
WAVEFORMATEXTENSIBLE FloatFormat(int channels)
{
    WAVEFORMATEXTENSIBLE f{};
    f.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    f.Format.nChannels = static_cast<WORD>(channels);
    f.Format.nSamplesPerSec = Audio::kRate;
    f.Format.wBitsPerSample = 32;
    f.Format.nBlockAlign = static_cast<WORD>(4 * channels);
    f.Format.nAvgBytesPerSec = f.Format.nSamplesPerSec * f.Format.nBlockAlign;
    f.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    f.Samples.wValidBitsPerSample = 32;
    f.dwChannelMask = channels == 1 ? SPEAKER_FRONT_CENTER : SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    f.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
    return f;
}

ComPtr<IMMDevice> OpenDevice(const std::wstring& id, bool capture)
{
    ComPtr<IMMDeviceEnumerator> e = Enumerator();
    ComPtr<IMMDevice> d;
    if (!e)
        return d;
    if (!id.empty())
        e->GetDevice(id.c_str(), &d);
    if (!d)
        e->GetDefaultAudioEndpoint(capture ? eCapture : eRender, eConsole, &d);
    return d;
}

void FallPeak(std::atomic<float>& peak, float block)
{
    peak = std::max(block, peak.load() * 0.85f);
}

} // namespace

std::vector<AudioDevice> Audio::Devices(bool capture)
{
    std::vector<AudioDevice> out;
    ComPtr<IMMDeviceEnumerator> e = Enumerator();
    ComPtr<IMMDeviceCollection> list;
    if (!e || FAILED(e->EnumAudioEndpoints(capture ? eCapture : eRender, DEVICE_STATE_ACTIVE, &list)))
        return out;
    UINT n = 0;
    list->GetCount(&n);
    for (UINT i = 0; i < n; ++i) {
        ComPtr<IMMDevice> d;
        ComPtr<IPropertyStore> props;
        LPWSTR id = nullptr;
        if (FAILED(list->Item(i, &d)) || FAILED(d->GetId(&id)))
            continue;
        AudioDevice dev{ id, "" };
        CoTaskMemFree(id);
        PROPVARIANT name;
        PropVariantInit(&name);
        if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &props)) && SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &name)) && name.vt == VT_LPWSTR)
            dev.name = Narrow(name.pwszVal);
        PropVariantClear(&name);
        out.push_back(std::move(dev));
    }
    std::sort(out.begin(), out.end(), [](const AudioDevice& a, const AudioDevice& b) { return a.name < b.name; });
    return out;
}

std::wstring Audio::DefaultDevice(bool capture)
{
    ComPtr<IMMDevice> d = OpenDevice(L"", capture);
    LPWSTR id = nullptr;
    std::wstring s;
    if (d && SUCCEEDED(d->GetId(&id))) {
        s = id;
        CoTaskMemFree(id);
    }
    return s;
}

bool Audio::Start(const std::wstring& mic, const std::wstring& out)
{
    Stop();
    m_quit = false;
    m_error.clear();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_liveFx.Init(static_cast<float>(kRate));
        m_playFx.Init(static_cast<float>(kRate));
        m_liveFx.Set(m_params);
        m_playFx.Set(m_params);
        m_liveRead = m_liveFill = 0;
    }
    m_micOk = m_outOk = false;
    m_micThread = std::thread([this, mic] { MicThread(mic); });
    m_outThread = std::thread([this, out] { OutThread(out); });
    for (int i = 0; i < 100 && !(m_micOk && m_outOk) && m_error.empty(); ++i) // up to a second for both to open
        Sleep(10);
    return m_micOk && m_outOk;
}

void Audio::Stop()
{
    m_quit = true;
    if (m_micThread.joinable())
        m_micThread.join();
    if (m_outThread.joinable())
        m_outThread.join();
    m_recording = false;
}

void Audio::SetVoice(const voicefx::Params& p)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_params = p;
    m_liveFx.Set(p);
    m_playFx.Set(p);
}

void Audio::StartRecording()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_playing = false;
    m_rec.clear();
    m_rec.reserve(static_cast<size_t>(kRate) * 10);
    m_pos = 0;
    m_recording = true;
}

void Audio::StopRecording()
{
    m_recording = false;
}

void Audio::Play(size_t from)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_rec.empty())
        return;
    m_playFx.Init(static_cast<float>(kRate)); // no echo or reverb left over from before
    m_playFx.Set(m_params);
    m_pos = std::min(from, m_rec.size() - 1);
    m_playing = true;
}

void Audio::Seek(size_t at)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_rec.empty())
        m_pos = std::min(at, m_rec.size() - 1);
}

size_t Audio::Length()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_rec.size();
}

void Audio::SetRecording(std::vector<float> samples)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_recording = m_playing = false;
    if (samples.size() > kMaxRecord)
        samples.resize(kMaxRecord);
    m_rec = std::move(samples);
    m_pos = 0;
}

std::vector<float> Audio::CopyRecording()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_rec;
}

std::vector<float> Audio::Render(const voicefx::Params& p)
{
    std::vector<float> in = CopyRecording();
    voicefx::Processor fx;
    fx.Init(static_cast<float>(kRate));
    fx.Set(p);
    for (float& s : in)
        s = fx.Process(s);
    // The echo and reverb's tail: up to 2 s more, until it's quiet.
    for (int i = 0; i < kRate * 2; ++i) {
        const float s = fx.Process(0.0f);
        in.push_back(s);
        if (i > kRate / 10 && std::fabs(s) < 1e-4f && (i % 480) == 0)
            break;
    }
    return in;
}

void Audio::MicThread(std::wstring id)
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    _mm_setcsr(_mm_getcsr() | 0x8040); // denormals as zero (the reverb's quiet tails)
    ComPtr<IMMDevice> dev = OpenDevice(id, true);
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> capture;
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    WAVEFORMATEXTENSIBLE fmt = FloatFormat(1);
    const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    if (!dev || FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client)) ||
        FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 100000, 0, &fmt.Format, nullptr)) ||
        FAILED(client->SetEventHandle(event)) || FAILED(client->GetService(IID_PPV_ARGS(&capture))) || FAILED(client->Start())) {
        m_error = "The microphone couldn't be opened (in use by an app with exclusive control, or unplugged).";
        CloseHandle(event);
        CoUninitialize();
        return;
    }
    m_micOk = true;
    while (!m_quit) {
        if (WaitForSingleObject(event, 100) != WAIT_OBJECT_0)
            continue;
        BYTE* data = nullptr;
        UINT32 frames = 0;
        DWORD bufFlags = 0;
        while (SUCCEEDED(capture->GetBuffer(&data, &frames, &bufFlags, nullptr, nullptr)) && frames > 0) {
            const float* f = reinterpret_cast<const float*>(data);
            const bool silent = (bufFlags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
            float peak = 0;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                for (UINT32 i = 0; i < frames; ++i) {
                    const float s = silent ? 0.0f : f[i];
                    peak = std::max(peak, std::fabs(s));
                    if (m_recording) {
                        if (m_rec.size() < kMaxRecord)
                            m_rec.push_back(s);
                        else
                            m_recording = false;
                    }
                    // Live: at most ~40 ms waiting, so it never drifts late.
                    if (m_liveFill >= static_cast<size_t>(kRate / 25)) {
                        m_liveRead = (m_liveRead + 1) % m_liveRing.size();
                        --m_liveFill;
                    }
                    m_liveRing[(m_liveRead + m_liveFill) % m_liveRing.size()] = s;
                    ++m_liveFill;
                }
            }
            FallPeak(inPeak, peak);
            capture->ReleaseBuffer(frames);
        }
    }
    client->Stop();
    CloseHandle(event);
    m_micOk = false;
    CoUninitialize();
}

float Audio::NextSample()
{
    if (m_playing && !m_rec.empty()) {
        size_t pos = m_pos;
        if (pos >= m_rec.size()) {
            if (!loop) {
                m_playing = false;
                m_pos = 0;
                return 0.0f;
            }
            pos = 0;
            m_playFx.Init(static_cast<float>(kRate));
            m_playFx.Set(m_params);
        }
        const float dry = m_rec[pos];
        const float wet = m_playFx.Process(dry); // always run, so switching to Changed mid-play has its echo and reverb
        m_pos = pos + 1;
        return original ? dry : wet;
    }
    if (live) {
        float x = 0;
        if (m_liveFill > 0) {
            x = m_liveRing[m_liveRead];
            m_liveRead = (m_liveRead + 1) % m_liveRing.size();
            --m_liveFill;
        }
        const float wet = m_liveFx.Process(x);
        return liveDry ? x : wet;
    }
    return 0.0f;
}

void Audio::OutThread(std::wstring id)
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    _mm_setcsr(_mm_getcsr() | 0x8040);
    ComPtr<IMMDevice> dev = OpenDevice(id, false);
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    WAVEFORMATEXTENSIBLE fmt = FloatFormat(2);
    const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    UINT32 bufferFrames = 0;
    if (!dev || FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client)) ||
        FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 200000, 0, &fmt.Format, nullptr)) ||
        FAILED(client->SetEventHandle(event)) || FAILED(client->GetBufferSize(&bufferFrames)) || FAILED(client->GetService(IID_PPV_ARGS(&render)))) {
        m_error = "The output couldn't be opened.";
        CloseHandle(event);
        CoUninitialize();
        return;
    }
    BYTE* first = nullptr;
    if (SUCCEEDED(render->GetBuffer(bufferFrames, &first)))
        render->ReleaseBuffer(bufferFrames, AUDCLNT_BUFFERFLAGS_SILENT);
    client->Start();
    m_outOk = true;
    // Keep only ~20 ms queued in Windows (the buffer is bigger, for safety): live listening stays close to real time.
    const UINT32 target = static_cast<UINT32>(kRate / 50);
    while (!m_quit) {
        if (WaitForSingleObject(event, 100) != WAIT_OBJECT_0)
            continue;
        UINT32 padding = 0;
        if (FAILED(client->GetCurrentPadding(&padding)))
            break;
        const UINT32 want = std::max(target, static_cast<UINT32>(kRate / 100) + 32);
        if (padding >= want)
            continue;
        const UINT32 frames = std::min(want - padding, bufferFrames - padding);
        BYTE* data = nullptr;
        if (frames == 0 || FAILED(render->GetBuffer(frames, &data)))
            continue;
        float* f = reinterpret_cast<float*>(data);
        const float vol = volume;
        float peak = 0;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            for (UINT32 i = 0; i < frames; ++i) {
                const float s = NextSample() * vol;
                peak = std::max(peak, std::fabs(s));
                f[2 * i] = f[2 * i + 1] = s;
            }
        }
        FallPeak(outPeak, peak);
        render->ReleaseBuffer(frames, 0);
    }
    client->Stop();
    CloseHandle(event);
    m_outOk = false;
    CoUninitialize();
}
