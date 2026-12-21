#pragma once

// The soundboard: sounds from Documents\FragmentsVR\Sounds played into the Steam virtual mic
// (the same playback endpoint the driver writes your voice to; Windows mixes the two), and
// optionally to your own headset too. Sounds are streamed from disk as they play (Media
// Foundation; any length); each one's loudness is measured once, when it's added, and saved in
// soundboard.ini. All of it runs on the board's own threads; the panel only reads snapshots.

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace sb {

struct SoundInfo
{
    std::string name;          // file name without the extension
    std::string file;          // file name with it (the key in soundboard.ini)
    float seconds = 0;
    float loudnessDb = -100;   // perceived loudness (gated RMS), dBFS, before the gain
    bool measuring = false;    // loudness not known yet (being measured)
    float gainDb = 0;          // the slider
    enum Level { New, Leveled, ByHand } level = New;
    bool failed = false;       // couldn't decode
    int color = 0;             // pad dot, index into the panel's palette
    // Silence at the front and back (seconds; -1 = not measured yet: sounds measured before
    // this was), and whether it's left out when playing ("trimmed": the file isn't changed).
    float headSec = -1, tailSec = -1;
    bool trimmed = false;
    bool trimming = false;     // being measured for a trim
    static constexpr float kMinTrim = 0.15f; // less silence than this isn't worth trimming
    bool Trimmable() const { return headSec < 0 || headSec + tailSec >= kMinTrim; } // (not known yet counts)
    float Length() const { return trimmed && headSec >= 0 ? std::max(0.05f, seconds - headSec - tailSec) : seconds; } // as it plays
};

struct PlayState
{
    int index = -1;            // board sound playing into the mic, -1 = none
    bool paused = false;       // ...and it's paused
    float progress = 0;        // 0..1
    int previewIndex = -1;     // sound playing for you only (Audio page preview)
    float previewProgress = 0;
    std::filesystem::path file; // a file from the browser playing for you, empty = none
    bool fileLoading = false;   // ...still being read
    float fileProgress = 0;
};

class Board
{
public:
    void Start();
    void Stop();
    ~Board() { Stop(); }

    std::filesystem::path Folder() const { return m_folder; }

    // UI thread. Indexes refer to List() as of the same Version().
    std::vector<SoundInfo> List() const;
    uint64_t Version() const { return m_version; }
    PlayState State() const;
    bool MicFound() const { return m_micFound; }
    bool Running() const { return m_running; }

    void Play(int index);    // into the mic (and to you with "Hear it too"); pressing the playing one stops it
    void Preview(int index); // to you only
    void StopAll();
    void TogglePause();               // the sound playing into the mic: pause / carry on
    void SeekPlaying(float fraction); // the sound playing into the mic, from that far in (0..1)

    // The panel's file browser. Work runs on the board's own thread; Message() says how it went.
    void PreviewFile(const std::filesystem::path& p);    // to you only; the same file again stops it
    void AddFile(const std::filesystem::path& p);        // copied into the sounds folder
    void RemoveSound(int index);                         // its file goes to the Recycle Bin
    void RemoveFile(const std::filesystem::path& p);     // the same, by its file in the sounds folder
    bool HasFile(const std::filesystem::path& p) const;  // already on the board (same name and size)
    std::string TakeMessage();                           // "Added X", "" = nothing new

    float Volume() const { return m_volume; }
    void SetVolume(float v);
    bool HearToo() const { return m_hearToo; }
    void SetHearToo(bool on);
    bool AutoLevel() const { return m_autoLevel; }
    void SetAutoLevel(bool on);
    void SetGainDb(int index, float db); // by hand
    void Level(int index);
    void LevelAll();
    void SetTrimmed(int index, bool on); // leave out the silence at the front and back (measured first if need be)
    void TrimAll();

    static constexpr float kMinDb = -30.0f, kMaxDb = 12.0f;

    class Stream; // a file being played: decoded a little ahead on its own thread (soundboard.cpp)

private:
    struct Entry
    {
        SoundInfo info;
        std::filesystem::path path;
        float peakDb = -100;
        uintmax_t size = 0;
        long long time = 0; // last write time (file_time_type ticks)
        bool trimWanted = false; // trimmed once its silence is measured
    };
    struct Voice
    {
        std::shared_ptr<Stream> stream;
        std::string file;
        double pos = 0;          // frames played, at kRate
        double total = 0;        // frames to play (0 = not known)
        double startSec = 0;     // where in the file it starts (a trimmed sound: after its silence)
        bool stopAtTotal = false; // (a trimmed sound: stops there, before the silence at its end)
        bool toMic = true, toMe = false;
        bool paused = false; // (the mic sound: kept where it is, silent)
        float gain = 1; // for a browser file (board sounds use their slider)
    };
    struct Job { enum { Preview, Add, Remove, Measure } kind; std::filesystem::path path; };

    void AudioWorker();
    void ScanWorker();
    void Scan();
    void Load();
    void Save() const; // caller holds m_mutex: only puts the text together (the audio thread waits on m_mutex)
    void WriteIni();   // writes what Save put together, outside m_mutex (scan thread, Stop)
    void LevelLocked(Entry& e) const;
    Voice StartVoice(const std::filesystem::path& p, const std::string& key, double total, bool toMic, bool toMe, float gain, double startSec = 0) const;
    Voice StartSound(const Entry& e, bool toMic, bool toMe) const; // a board sound (trimmed if it is)
    void Bump() { ++m_version; m_mixWake.notify_all(); } // (wakes the idle mixer for a new sound)
    void RemoveLocked(int index, std::vector<Voice>& dead); // RemoveSound / RemoveFile, m_mutex held
    void RunJobs();

    static constexpr int kRate = 48000;

    std::filesystem::path m_folder, m_ini;
    std::thread m_audioThread, m_scanThread;
    std::atomic<bool> m_running{ false };
    mutable std::mutex m_mutex;
    std::condition_variable m_mixWake; // (m_mutex) the mixer sleeps on it while nothing plays
    mutable std::string m_iniText;   // (m_mutex) soundboard.ini as Save last put it together
    mutable bool m_iniDirty = false; // (m_mutex) not written yet
    std::mutex m_iniWriteMutex;      // one write at a time
    std::vector<Entry> m_entries; // sorted by name
    std::vector<Voice> m_voices;
    std::atomic<uint64_t> m_version{ 1 };
    std::atomic<bool> m_micFound{ false };
    float m_volume = 0.8f;
    bool m_hearToo = true;
    bool m_autoLevel = true;
    struct Saved
    {
        std::string file;
        float gainDb = 0;
        int level = 0;
        bool measured = false; // loudness etc. below are known (for this size and time)
        float loudnessDb = -100, peakDb = -100, seconds = 0;
        float headSec = -1, tailSec = -1;
        bool trimmed = false;
        uintmax_t size = 0;
        long long time = 0;
    };
    std::vector<Saved> m_saved; // from soundboard.ini, for files not loaded yet
    std::vector<Job> m_jobs;
    std::atomic<bool> m_rescan{ false };
    std::filesystem::path m_fileWanted;  // browser preview asked for (latest wins)
    std::string m_message;
};

} // namespace sb
