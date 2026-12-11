// The soundboard engine: folder scan, Media Foundation decode, loudness leveling, and a small
// WASAPI mixer that plays into the Steam virtual mic and (optionally) your own headset.

#include "soundboard.h"

#include <windows.h>
#include <audioclient.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mmdeviceapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <cmath>
#include <fstream>
#include <map>
#include <sstream>

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

namespace sb {

namespace {

constexpr float kTargetDb = -14.0f;   // gated RMS every sound is leveled to (about as loud as a voice speaking up)
constexpr float kLimiterRoomDb = 9.0f; // leveling may push a sound's peaks this far past full scale: the limiter takes them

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
constexpr int kColors = 6;
// kFriendlyName (its header doesn't build with WIN32_LEAN_AND_MEAN).
const PROPERTYKEY kFriendlyName = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14 };

fs::path DocumentsFolder()
{
    PWSTR p = nullptr;
    fs::path out;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &p)))
        out = p;
    CoTaskMemFree(p);
    return out;
}

std::string Utf8(const std::wstring& w)
{
    if (w.empty())
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n - 1 : 0), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

bool Supported(const fs::path& p)
{
    std::wstring e = p.extension().wstring();
    std::transform(e.begin(), e.end(), e.begin(), ::towlower);
    return e == L".mp3" || e == L".wav" || e == L".m4a" || e == L".aac" || e == L".flac" || e == L".wma";
}

// A file's audio, decoded a piece at a time as stereo float at `rate` (Media Foundation reads
// anything Windows plays, including the sound in videos; linear resampling).
class Reader
{
public:
    bool Open(const fs::path& path, int rate)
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
        m_step = m_srcRate ? static_cast<double>(m_srcRate) / rate : 1.0;
        return m_srcRate && m_ch;
    }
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

// Perceived loudness: RMS over 100 ms blocks, leaving out silence (blocks under -60 dBFS
// and blocks 20 dB below the rest), like a simplified LUFS gate. Also the sample peak and the
// length. One pass through the file, a piece at a time (any length, little memory).
bool MeasureFile(const fs::path& path, int rate, float* loudnessDb, float* peakDb, float* seconds, float* headSec, float* tailSec,
    const std::atomic<bool>& running)
{
    Reader r;
    if (!r.Open(path, rate))
        return false;
    const int block = rate / 10;
    std::vector<float> buf(static_cast<size_t>(block) * 2);
    std::vector<double> powers;
    std::vector<float> slicePeaks; // per 10 ms, for the silence at the ends
    const size_t slice = static_cast<size_t>(rate / 100);
    float peak = 0;
    size_t frames = 0;
    for (;;) {
        if (!running)
            return false;
        const int n = r.Read(buf.data(), block);
        if (n <= 0)
            break;
        double sum = 0;
        for (int i = 0; i < n * 2; ++i) {
            sum += static_cast<double>(buf[i]) * buf[i];
            peak = std::max(peak, std::fabs(buf[i]));
            const size_t at = (frames + static_cast<size_t>(i / 2)) / slice;
            if (at >= slicePeaks.size())
                slicePeaks.resize(at + 1, 0.0f);
            slicePeaks[at] = std::max(slicePeaks[at], std::fabs(buf[i]));
        }
        powers.push_back(sum / (n * 2));
        frames += static_cast<size_t>(n);
        if (n < block)
            break;
    }
    if (frames == 0)
        return false;
    auto meanAbove = [&](double gate) {
        double sum = 0;
        int n = 0;
        for (double p : powers)
            if (p > gate) {
                sum += p;
                ++n;
            }
        return n ? sum / n : 0.0;
    };
    const double abs = meanAbove(1e-6); // -60 dBFS
    const double rel = abs > 0 ? meanAbove(abs * 0.01) : 0; // 20 dB below
    *loudnessDb = rel > 0 ? static_cast<float>(10 * std::log10(rel)) : -100.0f;
    *peakDb = peak > 0 ? 20 * std::log10(peak) : -100.0f;
    *seconds = static_cast<float>(frames) / rate;
    // Silence: 10 ms slices quieter than -50 dBFS and 40 dB under the loudest moment. A little
    // is kept before the sound (20 ms) and after it (80 ms, for the fade-out).
    const float quiet = std::max(0.00316f, peak * 0.01f);
    size_t first = slicePeaks.size(), last = 0;
    for (size_t i = 0; i < slicePeaks.size(); ++i)
        if (slicePeaks[i] > quiet) {
            first = std::min(first, i);
            last = i;
        }
    if (first >= slicePeaks.size()) { // nothing above it: nothing to trim
        *headSec = *tailSec = 0;
    } else {
        *headSec = std::max(0.0f, first * 0.01f - 0.02f);
        *tailSec = std::max(0.0f, *seconds - ((last + 1) * 0.01f + 0.08f));
    }
    return true;
}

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

ComPtr<IMMDevice> FindRender(const wchar_t* needle)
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

// Voices of browser files are keyed apart from board sounds (whose key is the bare file name).
std::string FileKey(const fs::path& p)
{
    return "\x01" + Utf8(p.wstring());
}

} // namespace

// A file being played: its own thread decodes up to half a second ahead; the mixer takes what's
// ready (a slow start is a moment of silence, never a stall of the other sounds).
class Board::Stream
{
public:
    Stream(fs::path path, int rate, double startSec = 0) : m_path(std::move(path)), m_rate(rate), m_seekTo(startSec > 0 ? startSec : -1)
    {
        m_thread = std::thread([this] { Run(); });
    }
    ~Stream()
    {
        m_stop = true;
        m_cv.notify_all();
        if (m_thread.joinable())
            m_thread.join();
    }
    // Up to `frames` frames (fewer if not decoded yet).
    int Pull(float* out, int frames)
    {
        std::lock_guard l(m_mutex);
        const int n = std::min(frames, static_cast<int>(m_buf.size() / 2));
        std::copy(m_buf.begin(), m_buf.begin() + n * 2, out);
        m_buf.erase(m_buf.begin(), m_buf.begin() + n * 2);
        m_cv.notify_all();
        return n;
    }
    bool Started() const { return m_started; } // some audio is ready (or it failed)
    bool Done() const
    {
        std::lock_guard l(m_mutex);
        return m_ended && m_buf.empty();
    }
    bool Failed() const { return m_failed; }
    double Seconds() const { return m_seconds; } // from the file's header, once open (0 = not known)
    // Jump to `seconds` in: what was decoded ahead is dropped, and the rest comes from there.
    void Seek(double seconds)
    {
        std::lock_guard l(m_mutex);
        m_buf.clear();
        m_seekTo = seconds;
        ++m_gen;
        m_ended = false;
        m_cv.notify_all();
    }

private:
    void Run()
    {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        MFStartup(MF_VERSION, MFSTARTUP_LITE);
        {
            Reader r;
            if (!r.Open(m_path, m_rate)) {
                m_failed = true;
            } else {
                m_seconds = r.Seconds();
                const size_t ahead = static_cast<size_t>(m_rate / 2) * 2;
                std::vector<float> chunk(2048 * 2);
                // Decoding half a second ahead; at the file's end it waits (a seek can still
                // bring it back) until it's stopped.
                while (!m_stop) {
                    double seek = -1;
                    uint64_t gen = 0;
                    {
                        std::unique_lock l(m_mutex);
                        m_cv.wait(l, [&] { return m_stop || m_seekTo >= 0 || (!m_ended && m_buf.size() < ahead); }); // (a start part way in is the first seek)
                        if (m_stop)
                            break;
                        seek = m_seekTo;
                        m_seekTo = -1;
                        gen = m_gen;
                    }
                    if (seek >= 0) {
                        r.Seek(seek);
                        continue;
                    }
                    const int n = r.Read(chunk.data(), 2048);
                    std::lock_guard l(m_mutex);
                    if (gen != m_gen)
                        continue; // a seek came while this was read: it's from before
                    m_buf.insert(m_buf.end(), chunk.begin(), chunk.begin() + n * 2);
                    m_started = true;
                    if (n < 2048)
                        m_ended = true;
                }
            }
        }
        {
            std::lock_guard l(m_mutex);
            m_ended = true;
            m_started = true;
        }
        MFShutdown();
        CoUninitialize();
    }

    fs::path m_path;
    int m_rate;
    std::thread m_thread;
    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    std::deque<float> m_buf;
    std::atomic<bool> m_stop{ false }, m_started{ false }, m_failed{ false };
    std::atomic<double> m_seconds{ 0 };
    bool m_ended = false;
    double m_seekTo = -1; // a seek waiting for the decoder (m_mutex)
    uint64_t m_gen = 0;   // seeks so far (m_mutex)
};

Board::Voice Board::StartSound(const Entry& e, bool toMic, bool toMe) const
{
    const bool trim = e.info.trimmed && e.info.headSec >= 0;
    Voice v = StartVoice(e.path, e.info.file, e.info.Length() * kRate, toMic, toMe, 1.0f, trim ? e.info.headSec : 0.0);
    v.stopAtTotal = trim;
    return v;
}

Board::Voice Board::StartVoice(const fs::path& p, const std::string& key, double total, bool toMic, bool toMe, float gain, double startSec) const
{
    Voice v;
    v.stream = std::make_shared<Stream>(p, kRate, startSec);
    v.startSec = startSec;
    v.file = key;
    v.total = total;
    v.toMic = toMic;
    v.toMe = toMe;
    v.gain = gain;
    return v;
}

// (Voices are moved into `dead` and destroyed after the lock is let go: stopping a stream waits
// for its thread.)
#define FVR_TAKE_VOICES(pred)                                                        \
    for (auto it = m_voices.begin(); it != m_voices.end();) {                        \
        if (pred(*it)) {                                                             \
            dead.push_back(std::move(*it));                                          \
            it = m_voices.erase(it);                                                 \
        } else {                                                                     \
            ++it;                                                                    \
        }                                                                            \
    }

void Board::PreviewFile(const fs::path& p)
{
    std::vector<Voice> dead;
    std::lock_guard l(m_mutex);
    const std::string key = FileKey(p);
    const bool busy = std::any_of(m_voices.begin(), m_voices.end(), [&](const Voice& v) { return v.file == key; });
    FVR_TAKE_VOICES([](const Voice& v) { return !v.toMic; }) // one preview at a time
    if (busy) {
        m_fileWanted.clear();
    } else { // at the file's own loudness (leveling needs the whole file read first)
        m_fileWanted = p;
        m_voices.push_back(StartVoice(p, key, 0, false, true, 1.0f));
    }
    Bump();
}

void Board::AddFile(const fs::path& p)
{
    std::lock_guard l(m_mutex);
    m_jobs.push_back({ Job::Add, p });
}

void Board::RemoveSound(int index)
{
    std::vector<Voice> dead;
    std::lock_guard l(m_mutex);
    if (index < 0 || index >= static_cast<int>(m_entries.size()))
        return;
    const std::string file = m_entries[index].info.file;
    FVR_TAKE_VOICES([&](const Voice& v) { return v.file == file; })
    m_jobs.push_back({ Job::Remove, m_entries[index].path });
    Bump();
}

void Board::RemoveFile(const fs::path& p)
{
    const std::string name = Utf8(p.filename().wstring());
    int index = -1;
    {
        std::lock_guard l(m_mutex);
        for (int i = 0; i < static_cast<int>(m_entries.size()); ++i)
            if (_stricmp(m_entries[i].info.file.c_str(), name.c_str()) == 0)
                index = i;
    }
    RemoveSound(index);
}

bool Board::HasFile(const fs::path& p) const
{
    const std::string name = Utf8(p.filename().wstring());
    std::lock_guard l(m_mutex);
    return std::any_of(m_entries.begin(), m_entries.end(), [&](const Entry& e) { return _stricmp(e.info.file.c_str(), name.c_str()) == 0; });
}

std::string Board::TakeMessage()
{
    std::lock_guard l(m_mutex);
    std::string m;
    m.swap(m_message);
    return m;
}

// Board thread: copies into the folder, removals.
void Board::RunJobs()
{
    for (;;) {
        WriteIni(); // (between jobs: a copy or a measurement can take a while)
        Job job;
        {
            std::lock_guard l(m_mutex);
            if (m_jobs.empty())
                return;
            job = m_jobs.front();
            m_jobs.erase(m_jobs.begin());
        }
        const std::string name = Utf8(job.path.filename().wstring());
        if (job.kind == Job::Add) {
            std::error_code ec;
            fs::create_directories(m_folder, ec);
            fs::path dest = m_folder / job.path.filename();
            if (fs::exists(dest, ec)) {
                if (fs::file_size(dest, ec) == fs::file_size(job.path, ec)) {
                    std::lock_guard l(m_mutex);
                    m_message = name + " is already on the board";
                    continue;
                }
                for (int n = 2; fs::exists(dest, ec); ++n) // same name, different sound
                    dest = m_folder / (job.path.stem().wstring() + L" (" + std::to_wstring(n) + L")" + job.path.extension().wstring());
            }
            const bool ok = fs::copy_file(job.path, dest, ec) && !ec;
            m_rescan = true;
            std::lock_guard l(m_mutex);
            m_message = ok ? "Added " + Utf8(dest.stem().wstring()) : "Couldn't copy " + name;
        } else if (job.kind == Job::Measure) { // a sound measured before silence was: measured again, then trimmed
            float loud = -100, peak = -100, secs = 0, head = -1, tail = -1;
            const bool ok = MeasureFile(job.path, kRate, &loud, &peak, &secs, &head, &tail, m_running);
            std::lock_guard l(m_mutex);
            for (Entry& e : m_entries)
                if (e.path == job.path) {
                    e.info.trimming = false;
                    if (ok) {
                        e.info.headSec = head;
                        e.info.tailSec = tail;
                        e.info.seconds = secs;
                        e.info.trimmed = e.trimWanted && e.info.Trimmable();
                    }
                    e.trimWanted = false;
                }
            Save();
            Bump();
        } else if (job.kind == Job::Remove) { // to the Recycle Bin, so it can be brought back
            std::wstring from = job.path.wstring();
            from.push_back(L'\0'); // the list ends with an extra 0
            SHFILEOPSTRUCTW op{};
            op.wFunc = FO_DELETE;
            op.pFrom = from.c_str();
            op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
            const bool ok = SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted;
            m_rescan = true;
            std::lock_guard l(m_mutex);
            m_message = ok ? "Removed " + Utf8(job.path.stem().wstring()) + " (it's in the Recycle Bin)" : "Couldn't remove " + name;
        }
    }
}

void Board::Start()
{
    if (m_running)
        return;
    const fs::path docs = DocumentsFolder() / "FragmentsVR";
    m_folder = docs / "Sounds";
    m_ini = docs / "soundboard.ini";
    std::error_code ec;
    fs::create_directories(m_folder, ec);
    Load();
    m_running = true;
    m_scanThread = std::thread([this] { ScanWorker(); });
    m_audioThread = std::thread([this] { AudioWorker(); });
}

void Board::Stop()
{
    WriteIni(); // first: the threads below can take a while to finish
    m_running = false;
    if (m_scanThread.joinable())
        m_scanThread.join();
    if (m_audioThread.joinable())
        m_audioThread.join();
    WriteIni(); // a change in the last moment
    std::vector<Voice> dead;
    std::lock_guard l(m_mutex);
    dead.swap(m_voices);
}

std::vector<SoundInfo> Board::List() const
{
    std::lock_guard l(m_mutex);
    std::vector<SoundInfo> out;
    out.reserve(m_entries.size());
    for (const Entry& e : m_entries)
        out.push_back(e.info);
    return out;
}

PlayState Board::State() const
{
    std::lock_guard l(m_mutex);
    PlayState s;
    for (const Voice& v : m_voices) {
        const double total = v.total > 0 ? v.total : v.stream->Seconds() * kRate;
        const float p = total > 0 ? static_cast<float>(std::min(1.0, v.pos / total)) : 0.0f;
        if (!v.file.empty() && v.file[0] == '\x01') {
            s.file = m_fileWanted;
            s.fileLoading = !v.stream->Started();
            s.fileProgress = p;
            continue;
        }
        for (size_t i = 0; i < m_entries.size(); ++i) {
            if (m_entries[i].info.file != v.file)
                continue;
            if (v.toMic) {
                s.index = static_cast<int>(i);
                s.progress = p;
                s.paused = v.paused;
            } else {
                s.previewIndex = static_cast<int>(i);
                s.previewProgress = p;
            }
        }
    }
    return s;
}

void Board::Play(int index)
{
    std::vector<Voice> dead;
    std::lock_guard l(m_mutex);
    if (index < 0 || index >= static_cast<int>(m_entries.size()) || m_entries[index].info.failed)
        return;
    const Entry& e = m_entries[index];
    for (Voice& v : m_voices)
        if (v.toMic && v.paused && v.file == e.info.file) { // the paused one: carry on
            v.paused = false;
            Bump();
            return;
        }
    const bool wasPlaying = std::any_of(m_voices.begin(), m_voices.end(), [&](const Voice& v) { return v.toMic && v.file == e.info.file; });
    FVR_TAKE_VOICES([](const Voice& v) { return v.toMic; }) // one sound at a time
    if (!wasPlaying)
        m_voices.push_back(StartSound(e, true, m_hearToo));
    Bump();
}

void Board::Preview(int index)
{
    std::vector<Voice> dead;
    std::lock_guard l(m_mutex);
    if (index < 0 || index >= static_cast<int>(m_entries.size()) || m_entries[index].info.failed)
        return;
    const Entry& e = m_entries[index];
    const bool wasPlaying = std::any_of(m_voices.begin(), m_voices.end(), [&](const Voice& v) { return !v.toMic && v.file == e.info.file; });
    FVR_TAKE_VOICES([](const Voice& v) { return !v.toMic; })
    if (!wasPlaying)
        m_voices.push_back(StartSound(e, false, true));
    Bump();
}

void Board::TogglePause()
{
    std::lock_guard l(m_mutex);
    for (Voice& v : m_voices)
        if (v.toMic && !(!v.file.empty() && v.file[0] == '\x01'))
            v.paused = !v.paused;
    Bump();
}

void Board::SeekPlaying(float fraction)
{
    std::lock_guard l(m_mutex);
    for (Voice& v : m_voices) {
        if (!v.toMic || (!v.file.empty() && v.file[0] == '\x01'))
            continue;
        const double total = v.total > 0 ? v.total : v.stream->Seconds() * kRate;
        if (total <= 0)
            continue;
        v.pos = std::clamp(static_cast<double>(fraction), 0.0, 0.999) * total;
        v.stream->Seek(v.startSec + v.pos / kRate);
    }
    Bump();
}

void Board::StopAll()
{
    std::vector<Voice> dead;
    std::lock_guard l(m_mutex);
    dead.swap(m_voices);
    Bump();
}

void Board::SetVolume(float v)
{
    std::unique_lock l(m_mutex);
    m_volume = std::clamp(v, 0.0f, 1.0f);
    Save();
    Bump();
    l.unlock();
    WriteIni(); // (outside the lock the audio thread waits on)
}

void Board::SetHearToo(bool on)
{
    std::unique_lock l(m_mutex);
    m_hearToo = on;
    for (Voice& v : m_voices)
        if (v.toMic)
            v.toMe = on;
    Save();
    Bump();
    l.unlock();
    WriteIni(); // (outside the lock the audio thread waits on)
}

void Board::SetAutoLevel(bool on)
{
    std::unique_lock l(m_mutex);
    m_autoLevel = on;
    Save();
    Bump();
    l.unlock();
    WriteIni(); // (outside the lock the audio thread waits on)
}

void Board::SetGainDb(int index, float db)
{
    std::unique_lock l(m_mutex);
    if (index < 0 || index >= static_cast<int>(m_entries.size()))
        return;
    m_entries[index].info.gainDb = std::clamp(db, kMinDb, kMaxDb);
    m_entries[index].info.level = SoundInfo::ByHand;
    Save();
    Bump();
    l.unlock();
    WriteIni(); // (outside the lock the audio thread waits on)
}

void Board::LevelLocked(Entry& e) const
{
    if (e.info.measuring || e.info.loudnessDb <= -99.0f)
        return; // silent / not decoded
    float g = kTargetDb - e.info.loudnessDb;
    g = std::min(g, -1.0f - e.peakDb + kLimiterRoomDb); // (past full scale only as far as the limiter can take)
    e.info.gainDb = std::clamp(std::round(g * 2) / 2, kMinDb, kMaxDb);
    e.info.level = SoundInfo::Leveled;
}

void Board::Level(int index)
{
    std::unique_lock l(m_mutex);
    if (index < 0 || index >= static_cast<int>(m_entries.size()))
        return;
    LevelLocked(m_entries[index]);
    Save();
    Bump();
    l.unlock();
    WriteIni(); // (outside the lock the audio thread waits on)
}

void Board::LevelAll()
{
    std::unique_lock l(m_mutex);
    for (Entry& e : m_entries)
        LevelLocked(e);
    Save();
    Bump();
    l.unlock();
    WriteIni(); // (outside the lock the audio thread waits on)
}

void Board::SetTrimmed(int index, bool on)
{
    std::unique_lock l(m_mutex);
    if (index < 0 || index >= static_cast<int>(m_entries.size()))
        return;
    Entry& e = m_entries[index];
    if (on && e.info.headSec < 0 && !e.info.measuring) { // its silence isn't known: measure it first (the scan thread)
        if (!e.info.trimming) {
            e.info.trimming = true;
            e.trimWanted = true;
            m_jobs.push_back({ Job::Measure, e.path });
        }
    } else if (e.info.measuring) {
        e.trimWanted = on; // (being measured anyway)
    } else {
        e.info.trimmed = on && e.info.Trimmable();
    }
    Save();
    Bump();
    l.unlock();
    WriteIni(); // (outside the lock the audio thread waits on)
}

void Board::TrimAll()
{
    std::unique_lock l(m_mutex);
    for (Entry& e : m_entries) {
        if (e.info.failed)
            continue;
        if (e.info.measuring) {
            e.trimWanted = true;
        } else if (e.info.headSec < 0) {
            if (!e.info.trimming) {
                e.info.trimming = true;
                e.trimWanted = true;
                m_jobs.push_back({ Job::Measure, e.path });
            }
        } else {
            e.info.trimmed = e.info.Trimmable();
        }
    }
    Save();
    Bump();
    l.unlock();
    WriteIni(); // (outside the lock the audio thread waits on)
}

// soundboard.ini: volume / hearToo / autoLevel, then one line per sound:
// "sound=<gainDb>|<level>|<loudnessDb>|<peakDb>|<seconds>|<size>|<time>|<headSec>|<tailSec>|<trimmed>|<file>"
// (what was measured, for that size and time, so it's measured once), or not measured yet
// "sound=<gainDb>|<level>|<trimmed>|<file>". Older files: the measured line without the last three
// numbers (silence not known), and "sound=<gainDb>|<level>|<file>". (File names can't contain '|'.)
void Board::Load()
{
    std::ifstream f(m_ini);
    std::string line;
    while (std::getline(f, line)) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "volume")
            m_volume = std::clamp(std::strtof(v.c_str(), nullptr), 0.0f, 1.0f);
        else if (k == "hearToo")
            m_hearToo = v == "1";
        else if (k == "autoLevel")
            m_autoLevel = v == "1";
        else if (k == "sound") {
            std::vector<std::string> parts;
            size_t from = 0;
            const int bars = static_cast<int>(std::count(v.begin(), v.end(), '|'));
            for (int i = 0; i < bars; ++i) {
                const size_t bar = v.find('|', from);
                if (bar == std::string::npos)
                    break;
                parts.push_back(v.substr(from, bar - from));
                from = bar + 1;
            }
            Saved s;
            s.file = v.substr(from);
            if (parts.size() == 7 || parts.size() == 10) {
                s.measured = true;
                s.loudnessDb = std::strtof(parts[2].c_str(), nullptr);
                s.peakDb = std::strtof(parts[3].c_str(), nullptr);
                s.seconds = std::strtof(parts[4].c_str(), nullptr);
                s.size = std::strtoull(parts[5].c_str(), nullptr, 10);
                s.time = std::strtoll(parts[6].c_str(), nullptr, 10);
                if (parts.size() == 10) {
                    s.headSec = std::strtof(parts[7].c_str(), nullptr);
                    s.tailSec = std::strtof(parts[8].c_str(), nullptr);
                    s.trimmed = parts[9] == "1";
                }
            } else if (parts.size() == 3) {
                s.trimmed = parts[2] == "1";
            } else if (parts.size() != 2) {
                continue;
            }
            s.gainDb = std::strtof(parts[0].c_str(), nullptr);
            s.level = std::atoi(parts[1].c_str());
            m_saved.push_back(std::move(s));
        }
    }
}

void Board::WriteIni()
{
    std::lock_guard w(m_iniWriteMutex);
    std::string text;
    {
        std::lock_guard l(m_mutex);
        if (!m_iniDirty)
            return;
        text.swap(m_iniText);
        m_iniDirty = false;
    }
    std::ofstream f(m_ini, std::ios::trunc);
    f << text;
}

void Board::Save() const
{
    std::ostringstream f;
    f << "volume=" << m_volume << "\nhearToo=" << (m_hearToo ? 1 : 0) << "\nautoLevel=" << (m_autoLevel ? 1 : 0) << "\n";
    for (const Entry& e : m_entries) {
        const bool trimmed = e.info.trimmed || e.trimWanted;
        if (e.info.measuring || e.info.failed)
            f << "sound=" << e.info.gainDb << "|" << static_cast<int>(e.info.level) << "|" << (trimmed ? 1 : 0) << "|" << e.info.file << "\n";
        else
            f << "sound=" << e.info.gainDb << "|" << static_cast<int>(e.info.level) << "|" << e.info.loudnessDb << "|" << e.peakDb << "|"
              << e.info.seconds << "|" << e.size << "|" << e.time << "|" << e.info.headSec << "|" << e.info.tailSec << "|" << (trimmed ? 1 : 0)
              << "|" << e.info.file << "\n";
    }
    for (const Saved& s : m_saved) // files that are missing right now keep their settings
        if (std::none_of(m_entries.begin(), m_entries.end(), [&](const Entry& e) { return e.info.file == s.file; })) {
            if (s.measured)
                f << "sound=" << s.gainDb << "|" << s.level << "|" << s.loudnessDb << "|" << s.peakDb << "|" << s.seconds << "|" << s.size
                  << "|" << s.time << "|" << s.headSec << "|" << s.tailSec << "|" << (s.trimmed ? 1 : 0) << "|" << s.file << "\n";
            else
                f << "sound=" << s.gainDb << "|" << s.level << "|" << (s.trimmed ? 1 : 0) << "|" << s.file << "\n";
        }
    m_iniText = f.str();
    m_iniDirty = true; // written by WriteIni: right after the setter lets go of the lock, else by the scan thread
}

void Board::ScanWorker()
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_LITE);
    auto last = std::chrono::steady_clock::now() - std::chrono::seconds(10);
    while (m_running) {
        RunJobs();
        WriteIni();
        if (m_rescan.exchange(false) || std::chrono::steady_clock::now() - last > std::chrono::seconds(2)) {
            last = std::chrono::steady_clock::now();
            Scan();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    MFShutdown();
    CoUninitialize();
}

// The folder: new sounds show up at once (playable, "measuring"), then each new or changed
// file gets its one loudness pass (and is leveled, if new sounds are leveled automatically).
// Sounds measured before (same size and time) are taken from soundboard.ini, not read again.
void Board::Scan()
{
    struct Found { fs::path path; std::string file; uintmax_t size; long long time; };
    std::vector<Found> found;
    std::error_code ec;
    for (fs::directory_iterator it(m_folder, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec) || !Supported(it->path()))
            continue;
        found.push_back({ it->path(), Utf8(it->path().filename().wstring()), it->file_size(ec),
            static_cast<long long>(it->last_write_time(ec).time_since_epoch().count()) });
    }
    struct Todo { Found f; bool fresh; }; // fresh: not on the board before (leveled when measured, if auto)
    std::vector<Todo> todo;
    {
        std::lock_guard l(m_mutex);
        bool changed = false;
        for (const Found& f : found) {
            auto e = std::find_if(m_entries.begin(), m_entries.end(), [&](const Entry& x) { return x.info.file == f.file; });
            if (e != m_entries.end()) {
                if (e->size != f.size || e->time != f.time) { // the file changed: measure it again
                    e->size = f.size;
                    e->time = f.time;
                    e->path = f.path;
                    e->info.measuring = true;
                    e->info.failed = false;
                    todo.push_back({ f, false });
                    changed = true;
                }
                continue;
            }
            Entry n;
            n.path = f.path;
            n.size = f.size;
            n.time = f.time;
            n.info.file = f.file;
            n.info.name = Utf8(f.path.stem().wstring());
            unsigned h = 2166136261u;
            for (char c : f.file)
                h = (h ^ static_cast<unsigned char>(c)) * 16777619u;
            n.info.color = static_cast<int>(h % kColors);
            auto saved = std::find_if(m_saved.begin(), m_saved.end(), [&](const Saved& s) { return s.file == f.file; });
            if (saved != m_saved.end()) {
                n.info.gainDb = saved->gainDb;
                n.info.level = static_cast<SoundInfo::Level>(std::clamp(saved->level, 0, 2));
                n.trimWanted = saved->trimmed; // (trimmed once measured)
            }
            if (saved != m_saved.end() && saved->measured && saved->size == f.size && saved->time == f.time) {
                n.info.loudnessDb = saved->loudnessDb;
                n.peakDb = saved->peakDb;
                n.info.seconds = saved->seconds;
                n.info.headSec = saved->headSec;
                n.info.tailSec = saved->tailSec;
                if (n.info.level == SoundInfo::Leveled)
                    LevelLocked(n); // (leveled sounds follow the target, also when it changes)
                if (n.info.headSec >= 0) {
                    n.info.trimmed = saved->trimmed;
                    n.trimWanted = false;
                }
            } else {
                n.info.measuring = true;
                todo.push_back({ f, saved == m_saved.end() });
            }
            m_entries.push_back(std::move(n));
            changed = true;
        }
        const size_t before = m_entries.size();
        std::erase_if(m_entries, [&](const Entry& e) {
            return std::none_of(found.begin(), found.end(), [&](const Found& f) { return f.file == e.info.file; });
        });
        changed |= m_entries.size() != before;
        if (changed) {
            std::sort(m_entries.begin(), m_entries.end(), [](const Entry& a, const Entry& b) {
                return _stricmp(a.info.name.c_str(), b.info.name.c_str()) < 0;
            });
            Save();
            Bump();
        }
    }
    for (const Todo& t : todo) { // outside the lock: a long file takes a while
        WriteIni(); // (changes made meanwhile don't wait for the whole scan)
        if (!m_running)
            return;
        float loud = -100, peak = -100, secs = 0, head = -1, tail = -1;
        const bool ok = MeasureFile(t.f.path, kRate, &loud, &peak, &secs, &head, &tail, m_running);
        if (!m_running)
            return;
        std::lock_guard l(m_mutex);
        auto e = std::find_if(m_entries.begin(), m_entries.end(), [&](const Entry& x) { return x.info.file == t.f.file; });
        if (e == m_entries.end() || e->size != t.f.size || e->time != t.f.time)
            continue; // gone or changed again meanwhile (the next scan has it)
        e->info.measuring = false;
        e->info.failed = !ok;
        e->info.loudnessDb = loud;
        e->peakDb = peak;
        e->info.seconds = secs;
        e->info.headSec = head;
        e->info.tailSec = tail;
        if (ok && e->trimWanted)
            e->info.trimmed = true;
        e->trimWanted = false;
        if (ok && m_autoLevel && (t.fresh || e->info.level != SoundInfo::ByHand))
            LevelLocked(*e);
        Save();
        Bump();
    }
}

void Board::AudioWorker()
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Output mic, me;
    auto idleSince = std::chrono::steady_clock::now();
    auto lastMicLook = idleSince - std::chrono::seconds(10);
    const UINT32 target = kRate * 50 / 1000; // keep ~50 ms queued
    std::vector<float> micMix, meMix, part;
    Limiter micLimiter, meLimiter;
    while (m_running) {
        bool wantMic = false, wantMe = false;
        {
            std::lock_guard l(m_mutex);
            for (const Voice& v : m_voices) {
                wantMic |= v.toMic;
                wantMe |= v.toMe;
            }
        }
        const auto now = std::chrono::steady_clock::now();
        if (now - lastMicLook > std::chrono::seconds(5) && !mic.Ok()) {
            lastMicLook = now;
            m_micFound = FindRender(L"Steam Streaming Microphone") != nullptr;
        }
        if (!wantMic && !wantMe) {
            if (now - idleSince > std::chrono::seconds(3)) { // let go of the devices when idle
                mic.Close();
                me.Close();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        idleSince = now;
        if (wantMic && !mic.Ok()) {
            mic.Open(FindRender(L"Steam Streaming Microphone").Get(), kRate);
            m_micFound = mic.Ok();
        }
        if (wantMe && !me.Ok())
            me.Open(FindRender(nullptr).Get(), kRate);

        // The mic sets the pace when it's open; else your own output.
        Output* master = mic.Ok() ? &mic : (me.Ok() ? &me : nullptr);
        int n = master ? master->Room(target) : static_cast<int>(kRate / 100);
        if (n < 0) { // device went away: reopen next time round
            mic.Close();
            me.Close();
            continue;
        }
        if (n > 0) {
            micMix.assign(static_cast<size_t>(n) * 2, 0.0f);
            meMix.assign(static_cast<size_t>(n) * 2, 0.0f);
            part.resize(static_cast<size_t>(n) * 2);
            std::vector<Voice> dead;
            {
                std::lock_guard l(m_mutex);
                const float vol = m_volume * m_volume;
                for (Voice& v : m_voices) {
                    float g = v.gain;
                    for (const Entry& e : m_entries)
                        if (e.info.file == v.file)
                            g = std::pow(10.0f, e.info.gainDb / 20.0f);
                    const float gain = vol * g;
                    if (v.paused)
                        continue;
                    const int want = v.stopAtTotal ? std::clamp(static_cast<int>(v.total - v.pos), 0, n) : n;
                    const int got = want > 0 ? v.stream->Pull(part.data(), want) : 0; // (not ready yet: silence for now)
                    for (int i = 0; i < got * 2; ++i) {
                        const float x = part[i] * gain;
                        if (v.toMic)
                            micMix[i] += x;
                        if (v.toMe)
                            meMix[i] += x;
                    }
                    v.pos += got;
                }
                const size_t before = m_voices.size();
                FVR_TAKE_VOICES([](const Voice& v) { return v.stream->Done() || (v.stopAtTotal && v.pos >= v.total - 1); })
                if (m_voices.size() != before)
                    Bump();
            }
            micLimiter.Run(micMix.data(), n, kRate);
            meLimiter.Run(meMix.data(), n, kRate);
            if (mic.Ok() && !mic.Write(micMix.data(), static_cast<UINT32>(n)))
                mic.Close();
            if (me.Ok()) {
                const int room = (&me == master) ? n : me.Room(target);
                if (room < 0 || !me.Write(meMix.data(), static_cast<UINT32>(std::min(room, n))))
                    me.Close();
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    mic.Close();
    me.Close();
    CoUninitialize();
}

} // namespace sb
