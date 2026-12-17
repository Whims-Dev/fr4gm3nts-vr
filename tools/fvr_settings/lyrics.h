#pragma once

// Timed song lyrics for the watch's media card, from LRCLIB (lrclib.net: free, open, no key).
// Only runs while the Watch page's "Lyrics" switch is on (it sends the song's title, artist,
// album and length there). Fetches on its own thread; the panel never waits on it.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace lyrics {

struct Line
{
    double time = 0; // seconds into the song
    std::string text; // empty = an instrumental gap
    // Word timings, when the lyrics have them ('enhanced' LRC: <mm:ss.xx> before each word):
    // (seconds, byte offset in text where that word starts). Empty = only the line is timed.
    std::vector<std::pair<double, size_t>> words;
};

struct Result
{
    std::string key;  // the song it belongs to (see Key)
    bool found = false;
    std::vector<Line> lines; // in time order
};

std::string Key(const std::string& title, const std::string& artist);
// "[01:23.45] words" lines -> sorted Lines (tags like [ar:...] skipped).
std::vector<Line> ParseLrc(const std::string& lrc);
// The line showing at `seconds`: -1 before the first.
int LineAt(const Result& r, double seconds);
// How much of line `index` has been sung at `seconds`, in bytes of its text, always at a word's end,
// from its word timings; a line without them counts as sung whole.
size_t SungBytes(const Result& r, int index, double seconds);
// Whether any line has word timings (then the panel redraws often enough to follow them).
bool HasWordTimings(const Result& r);

class Fetcher
{
public:
    void Start();
    void Stop();
    ~Fetcher() { Stop(); }

    // The song to have lyrics for (cheap to call every frame; the same song is a no-op).
    void Want(const std::string& title, const std::string& artist, const std::string& album, double duration);
    // The latest result for the wanted song; null while fetching or for another song.
    std::shared_ptr<const Result> Get() const;
    uint64_t Version() const { return m_version; } // bumps whenever Get() changes

    std::function<void(const std::string&)> log;

private:
    void Run();
    std::shared_ptr<Result> Fetch(const std::string& title, const std::string& artist, const std::string& album, double duration);
    mutable std::mutex m_mutex;
    std::condition_variable m_wake;
    struct Wanted
    {
        std::string key, title, artist, album;
        double duration = 0;
    } m_want;
    bool m_pending = false;
    std::map<std::string, std::shared_ptr<const Result>> m_cache; // key -> result (songs not found too)
    std::shared_ptr<const Result> m_current;
    std::atomic<uint64_t> m_version{ 1 };
    bool m_stop = false;
    std::thread m_thread;
};

} // namespace lyrics
