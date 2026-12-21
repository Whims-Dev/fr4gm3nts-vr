#pragma once

// YouTube, through yt-dlp (a free, open-source command-line tool: github.com/yt-dlp/yt-dlp):
// searching by name, saving a video's sound as an M4A (no ffmpeg needed), and a direct link to
// the sound for listening first. yt-dlp isn't shipped: it's downloaded the first time it's
// wanted (after the person agrees), checked against the release's SHA-256 list, and updated by
// itself (yt-dlp -U) at most once a day, since YouTube changes often. Everything runs on threads
// of its own; nothing here waits.

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace yt {

namespace fs = std::filesystem;

struct Video
{
    std::string id, title, channel;
    float seconds = 0; // 0 = unknown (a live stream)
    std::string thumb; // picture URL
};

struct SaveState
{
    bool active = false, done = false, failed = false;
    float progress = 0; // 0..1
    std::string error;
    fs::path file; // done: where it went
};

class Client
{
public:
    ~Client();

    // yt-dlp itself.
    enum class Tool { Missing, Getting, Ready, Failed };
    Tool ToolState();
    float ToolProgress() const { return m_toolProgress; }
    std::string ToolError() const;
    void GetTool(); // download it (the person said yes)

    // Searching (a new search replaces the last).
    void Search(const std::string& query);
    bool Searching() const { return m_searching; }
    std::vector<Video> Results() const;
    std::string SearchError() const;

    // A video's sound, saved as <title>.m4a into `folder`.
    void Save(const Video& v, const fs::path& folder);
    SaveState Saving(const std::string& id) const;

    // A direct link to a video's sound (for listening first): asked for once, "" until known.
    void WantStream(const std::string& id);
    std::string StreamUrl(const std::string& id) const;
    bool StreamFailed(const std::string& id) const;

    uint64_t Version() const { return m_version; } // anything above changed

private:
    void Run(std::function<void()> job);
    bool Update(); // yt-dlp -U, at most once a day
    void Bump() { ++m_version; }

    mutable std::mutex m_mutex;
    struct Job { std::thread thread; std::shared_ptr<std::atomic<bool>> done; };
    std::vector<Job> m_threads;
    std::atomic<bool> m_stop{ false };
    std::atomic<uint64_t> m_version{ 1 };
    std::atomic<bool> m_getting{ false }, m_searching{ false };
    std::atomic<float> m_toolProgress{ 0 };
    std::string m_toolError;
    bool m_toolFailed = false;
    std::atomic<uint64_t> m_searchId{ 0 };
    std::vector<Video> m_results;
    std::string m_searchError, m_query;
    std::map<std::string, SaveState> m_saves;
    struct Stream { bool asked = false, failed = false; std::string url; };
    std::map<std::string, Stream> m_streams;
    std::mutex m_updateMutex;
    std::atomic<bool> m_updated{ false }; // (set by the yt-dlp download's thread too)
};

fs::path ToolFolder(); // %LOCALAPPDATA%\FragmentsVR\yt-dlp

} // namespace yt
