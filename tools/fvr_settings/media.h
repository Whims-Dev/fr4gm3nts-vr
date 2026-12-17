#pragma once

// What's playing on the PC (Spotify, a browser, any app that shows up in Windows' media
// flyout) and its play/pause/skip buttons, through Windows' media session API. Runs on
// its own thread: Windows' calls can take a moment and the panel must never wait on them.

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace media {

// The cover, cropped square and scaled to kArtSize, RGBA (0xAABBGGRR).
constexpr int kArtSize = 128;
struct Art
{
    std::vector<uint32_t> pixels; // kArtSize * kArtSize
};

// Any picture (JPEG, PNG...) from its file's bytes, scaled to fill w x h with the middle kept,
// RGBA (0xAABBGGRR). Null when it won't decode. (Any thread.)
struct Picture
{
    int width = 0, height = 0;
    int sourceWidth = 0, sourceHeight = 0; // the image's own size, before scaling
    std::vector<uint32_t> pixels;
    // An animated GIF (DecodeAnimation): every frame, composed, at width x height (pixels is the first),
    // and how long each one shows. Empty for a still picture.
    std::vector<std::vector<uint32_t>> frames;
    std::vector<int> delaysMs;
    int totalMs = 0;
};
// Scaled to cover w x h and cropped to it, or (fit) scaled to fit inside w x h, never enlarged.
std::shared_ptr<const Picture> DecodePicture(const std::string& bytes, int w, int h, bool fit = false);
// An animated GIF: every frame composed (offsets, transparency, disposal) and fitted inside w x h, at most
// maxBytes of frames in all (past that, frames are skipped and their time given to the ones kept). A GIF with
// one frame, or anything else: DecodePicture(fit). (Any thread.)
std::shared_ptr<const Picture> DecodeAnimation(const std::string& bytes, int w, int h, size_t maxBytes);

// Seconds on a steady clock (what NowPlaying::positionAt is measured in).
double SteadyNow();

struct NowPlaying
{
    bool available = false;         // some app has a media session
    std::string title, artist, album, app; // app: "Spotify", "Chrome"...
    bool playing = false;
    bool canPrevious = false, canNext = false, canPlayPause = false;
    // Where the song is: `position` seconds at SteadyNow() == positionAt, moving on while playing.
    // duration 0 = the app doesn't say (some browsers).
    double position = 0, positionAt = 0, duration = 0;
    bool canSeek = false;
    std::shared_ptr<const Art> art; // null = no cover

    double PositionNow(double steadyNow) const
    {
        double p = playing ? position + (steadyNow - positionAt) : position;
        if (duration > 0 && p > duration)
            p = duration;
        return p < 0 ? 0 : p;
    }
    bool operator==(const NowPlaying&) const = default;
};

enum class Command { Previous, PlayPause, Next, Seek };

class Player
{
public:
    void Start();
    void Stop();
    ~Player() { Stop(); }

    NowPlaying Get() const;
    uint64_t Version() const { return m_version; } // bumps whenever Get() changes
    void Send(Command c, double seconds = 0); // seconds: for Seek

    // Where to report what happens (commands sent, Windows' answers, errors). Set before Start.
    std::function<void(const std::string&)> log;

private:
    void Run();
    mutable std::mutex m_mutex;
    NowPlaying m_now;
    std::vector<std::pair<Command, double>> m_commands;
    std::atomic<uint64_t> m_version{ 1 };
    std::atomic<bool> m_stop{ false };
    std::thread m_thread;
};

} // namespace media
