#pragma once

// What's playing on the PC (Spotify, a browser, any app that shows up in Windows' media
// flyout) and its play/pause/skip buttons, through Windows' media session API. Runs on
// its own thread: Windows' calls can take a moment and the panel must never wait on them.

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace media {

struct NowPlaying
{
    bool available = false;         // some app has a media session
    std::string title, artist, app; // app: "Spotify", "Chrome"...
    bool playing = false;
    bool canPrevious = false, canNext = false, canPlayPause = false;

    bool operator==(const NowPlaying&) const = default;
};

enum class Command { Previous, PlayPause, Next };

class Player
{
public:
    void Start();
    void Stop();
    ~Player() { Stop(); }

    NowPlaying Get() const;
    uint64_t Version() const { return m_version; } // bumps whenever Get() changes
    void Send(Command c);

    // For screenshots: fixed content, no thread.
    void SetDemo(const NowPlaying& np);

    // Where to report what happens (commands sent, Windows' answers, errors). Set before Start.
    std::function<void(const std::string&)> log;

private:
    void Run();
    mutable std::mutex m_mutex;
    NowPlaying m_now;
    std::vector<Command> m_commands;
    std::atomic<uint64_t> m_version{ 1 };
    std::atomic<bool> m_stop{ false };
    std::thread m_thread;
};

} // namespace media
