#pragma once

// Sound files in and sound out, shared by the soundboard and the add-ons' stem player (stems.cpp):
// a file decoded a piece at a time, a WASAPI output, and a peak limiter.

#include <windows.h>
#include <audioclient.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace sb {

using Microsoft::WRL::ComPtr;

// A peak limiter for the mixed sound: instant attack (the gain is worked out from the sample
// itself, so nothing gets through), 150 ms release. Loud moments are turned down smoothly
// instead of clipping.
struct Limiter
{
    float env = 0;
    void Run(float* x, int frames, int rate)
    {
        const float ceiling = 0.89f; // -1 dBFS
        const float release = std::exp(-1.0f / (0.15f * static_cast<float>(rate)));
        for (int i = 0; i < frames; ++i) {
            const float peak = std::max(std::fabs(x[i * 2]), std::fabs(x[i * 2 + 1]));
            env = std::max(peak, env * release);
            if (env > ceiling) {
                const float g = ceiling / env;
                x[i * 2] *= g;
                x[i * 2 + 1] *= g;
            }
        }
    }
};

// kFriendlyName (its header doesn't build with WIN32_LEAN_AND_MEAN).
inline const PROPERTYKEY kFriendlyName = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14 };

// A file's audio, decoded a piece at a time as stereo float at `rate` (Media Foundation reads
// anything Windows plays, including the sound in videos; linear resampling;
// rate 0 = the file's own).
class Reader
{
public:
    bool Open(const std::filesystem::path& path, int rate)
    {
        m_rate = rate;
        if (FAILED(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &m_reader)))
            return false;
        m_stream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
        m_reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
        m_reader->SetStreamSelection(m_stream, TRUE);
        ComPtr<IMFMediaType> want;
        MFCreateMediaType(&want);
        want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        want->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
        if (FAILED(m_reader->SetCurrentMediaType(m_stream, nullptr, want.Get())))
            return false;
        ComPtr<IMFMediaType> got;
        if (FAILED(m_reader->GetCurrentMediaType(m_stream, &got)))
            return false;
        m_srcRate = MFGetAttributeUINT32(got.Get(), MF_MT_AUDIO_SAMPLES_PER_SECOND, 0);
        m_ch = MFGetAttributeUINT32(got.Get(), MF_MT_AUDIO_NUM_CHANNELS, 0);
        if (m_rate <= 0)
            m_rate = rate = static_cast<int>(m_srcRate); // (0 = as the file is)
        m_step = m_srcRate ? static_cast<double>(m_srcRate) / rate : 1.0;
        return m_srcRate && m_ch;
    }
    int Rate() const { return m_rate; }
    // Length from the file's header (seconds; 0 = not known).
    double Seconds() const
    {
        PROPVARIANT v;
        PropVariantInit(&v);
        double s = 0;
        if (m_reader && SUCCEEDED(m_reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &v)) &&
            v.vt == VT_UI8)
            s = static_cast<double>(v.uhVal.QuadPart) / 1e7;
        PropVariantClear(&v);
        return s;
    }
    // Up to `frames` stereo frames into out; fewer only at the end (0 = ended or failed).
    int Read(float* out, int frames)
    {
        int n = 0;
        while (n < frames) {
            const size_t a = static_cast<size_t>(m_pos);
            if (a + 1 >= m_native.size() / m_ch && !m_ended) { // need more of the file
                if (!More())
                    m_ended = true;
                continue;
            }
            const size_t have = m_native.size() / m_ch;
            if (a >= have)
                break; // the end
            const size_t b = std::min(a + 1, have - 1);
            const float t = static_cast<float>(m_pos - a);
            for (int c = 0; c < 2; ++c) {
                const UINT32 sc = std::min<UINT32>(static_cast<UINT32>(c), m_ch - 1);
                const float va = m_native[a * m_ch + sc], vb = m_native[b * m_ch + sc];
                out[n * 2 + c] = va + (vb - va) * t;
            }
            ++n;
            m_pos += m_step;
        }
        // Drop what's behind us (keep the frame the next one interpolates from).
        const size_t done = static_cast<size_t>(m_pos);
        if (done > 4096) {
            m_native.erase(m_native.begin(), m_native.begin() + static_cast<std::ptrdiff_t>(done * m_ch));
            m_pos -= static_cast<double>(done);
        }
        return n;
    }
    // Carry on from `seconds` in (the next Read starts there).
    void Seek(double seconds)
    {
        PROPVARIANT v;
        PropVariantInit(&v);
        v.vt = VT_I8;
        v.hVal.QuadPart = static_cast<LONGLONG>(std::max(0.0, seconds) * 1e7);
        m_reader->SetCurrentPosition(GUID_NULL, v);
        m_native.clear();
        m_pos = 0;
        m_ended = false;
    }

private:
    bool More()
    {
        for (int tries = 0; tries < 64; ++tries) {
            DWORD flags = 0;
            ComPtr<IMFSample> sample;
            if (FAILED(m_reader->ReadSample(m_stream, 0, nullptr, &flags, nullptr, &sample)) || (flags & MF_SOURCE_READERF_ENDOFSTREAM))
                return false;
            if (!sample)
                continue;
            ComPtr<IMFMediaBuffer> buf;
            if (FAILED(sample->ConvertToContiguousBuffer(&buf)))
                return false;
            BYTE* data = nullptr;
            DWORD len = 0;
            if (SUCCEEDED(buf->Lock(&data, nullptr, &len))) {
                const float* f = reinterpret_cast<const float*>(data);
                m_native.insert(m_native.end(), f, f + len / sizeof(float));
                buf->Unlock();
            }
            if (len)
                return true;
        }
        return false;
    }

    ComPtr<IMFSourceReader> m_reader;
    DWORD m_stream = 0;
    UINT32 m_srcRate = 0, m_ch = 0;
    int m_rate = 0;
    double m_step = 1, m_pos = 0;
    std::vector<float> m_native; // interleaved, not yet used
    bool m_ended = false;
};

// One WASAPI output: shared mode, stereo float at the board's rate (Windows converts).
struct Output
{
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    UINT32 bufferFrames = 0;

    bool Open(IMMDevice* dev, int rate)
    {
        Close();
        if (!dev || FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.GetAddressOf()))))
            return false;
        WAVEFORMATEX f{};
        f.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        f.nChannels = 2;
        f.nSamplesPerSec = static_cast<DWORD>(rate);
        f.wBitsPerSample = 32;
        f.nBlockAlign = 8;
        f.nAvgBytesPerSec = f.nSamplesPerSec * f.nBlockAlign;
        const DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 1000000 /* 100 ms */, 0, &f, nullptr)) ||
            FAILED(client->GetBufferSize(&bufferFrames)) ||
            FAILED(client->GetService(IID_PPV_ARGS(&render))) || FAILED(client->Start())) {
            Close();
            return false;
        }
        return true;
    }
    void Close()
    {
        if (client)
            client->Stop();
        render.Reset();
        client.Reset();
        bufferFrames = 0;
    }
    bool Ok() const { return client != nullptr; }
    // Frames that can be written to keep about `target` frames queued; -1 if the device went away.
    int Room(UINT32 target)
    {
        UINT32 pad = 0;
        if (FAILED(client->GetCurrentPadding(&pad)))
            return -1;
        const UINT32 cap = std::min(target, bufferFrames);
        return pad >= cap ? 0 : static_cast<int>(cap - pad);
    }
    bool Write(const float* s, UINT32 frames)
    {
        if (!frames)
            return true;
        BYTE* p = nullptr;
        if (FAILED(render->GetBuffer(frames, &p)))
            return false;
        memcpy(p, s, frames * 8);
        return SUCCEEDED(render->ReleaseBuffer(frames, 0));
    }
};

inline ComPtr<IMMDevice> FindRender(const wchar_t* needle)
{
    ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))))
        return nullptr;
    ComPtr<IMMDevice> dev;
    if (!needle) {
        en->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
        return dev;
    }
    ComPtr<IMMDeviceCollection> list;
    if (FAILED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &list)))
        return nullptr;
    UINT count = 0;
    list->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> d;
        ComPtr<IPropertyStore> props;
        if (FAILED(list->Item(i, &d)) || FAILED(d->OpenPropertyStore(STGM_READ, &props)))
            continue;
        PROPVARIANT name;
        PropVariantInit(&name);
        bool match = SUCCEEDED(props->GetValue(kFriendlyName, &name)) && name.vt == VT_LPWSTR &&
            std::wstring(name.pwszVal).find(needle) != std::wstring::npos;
        PropVariantClear(&name);
        if (match)
            return d;
    }
    return nullptr;
}

} // namespace sb
