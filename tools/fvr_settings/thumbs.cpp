// See thumbs.h.

#include "thumbs.h"

#include "netutil.h"
#include "text.h"

#include <windows.h>
#include <objbase.h>

#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <thread>

namespace thumbs {

namespace {

struct Entry
{
    std::shared_ptr<const media::Picture> picture;
    bool asked = false, failed = false;
    size_t bytes = 0; // the picture's pixels, all frames
    std::chrono::steady_clock::time_point used;
};

// All pictures together: past this, the ones shown longest ago are forgotten (a few long GIFs, at up to
// 64 MB each, kept a minute each, could otherwise add up to gigabytes).
constexpr size_t kCacheBytes = 256u * 1024 * 1024;

size_t PictureBytes(const media::Picture* p)
{
    if (!p)
        return 0;
    size_t n = p->pixels.size();
    for (const auto& f : p->frames)
        n += f.size();
    return n * sizeof(uint32_t);
}

std::mutex g_mutex;
std::condition_variable g_wake;
std::map<std::string, Entry> g_cache;
std::deque<std::string> g_queue;
bool g_started = false; // (the thread is detached: it ends with the program)
std::atomic<bool> g_stop{ false };
std::atomic<uint64_t> g_version{ 1 };

// A Tenor / Giphy / KLIPY page link: the picture its og:image names (a .gif preferred: Giphy also names a .webp,
// which would only show its first frame), read from the top of the page (up to 1 MB, stopping at </head>).
// Anything else comes back as it is; a page with no picture, as "".
std::string GifPageImage(const std::string& url)
{
    std::string low = url;
    for (char& c : low)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const bool page = low.rfind("https://tenor.com/view/", 0) == 0 || low.rfind("https://www.tenor.com/view/", 0) == 0 ||
                      low.rfind("https://giphy.com/gifs/", 0) == 0 || low.rfind("https://www.giphy.com/gifs/", 0) == 0 ||
                      low.rfind("https://klipy.com/", 0) == 0 || low.rfind("https://www.klipy.com/", 0) == 0;
    if (!page)
        return url;
    std::string html, error;
    net::HttpGet(url, [&](const char* d, size_t n, uint64_t) {
            html.append(d, n);
            return html.size() < 1024 * 1024 && html.find("</head>") == std::string::npos;
        }, error, L"FragmentsVR", L"Accept: text/html\r\n");
    std::string first;
    for (size_t at = html.find("og:image"); at != std::string::npos; at = html.find("og:image", at + 8)) {
        const size_t open = html.rfind('<', at), close = html.find('>', at);
        if (open == std::string::npos || close == std::string::npos)
            continue;
        const std::string tag = html.substr(open, close - open);
        if (tag.find("og:image\"") == std::string::npos) // (not og:image:width and the like)
            continue;
        const size_t c = tag.find("content=\"");
        if (c == std::string::npos)
            continue;
        std::string src = tag.substr(c + 9, tag.find('"', c + 9) - (c + 9));
        for (size_t amp; (amp = src.find("&amp;")) != std::string::npos;)
            src.replace(amp, 5, "&");
        if (src.rfind("https://", 0) != 0)
            continue;
        const std::string path = src.substr(0, src.find('?'));
        if (path.size() > 4 && path.compare(path.size() - 4, 4, ".gif") == 0)
            return src;
        if (first.empty())
            first = src;
    }
    return first;
}

void Worker()
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    while (!g_stop) {
        std::string url;
        {
            std::unique_lock l(g_mutex);
            g_wake.wait(l, [] { return g_stop || !g_queue.empty(); });
            if (g_stop)
                break;
            url = g_queue.back(); // newest first: what's on screen now
            g_queue.pop_back();
        }
        std::string body, error;
        std::shared_ptr<const media::Picture> pic;
        const bool file = url.rfind("file:", 0) == 0, big = url.rfind("big:", 0) == 0, icon = url.rfind("icon:", 0) == 0;
        if (file || big || icon) { // a picture on this PC
            std::ifstream in(std::filesystem::path(text::Wide(url.substr(big ? 4 : 5))), std::ios::binary);
            body.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            if (!body.empty() && body.size() < 64u * 1024 * 1024)
                pic = big && body.compare(0, 4, "GIF8") == 0 ? media::DecodeAnimation(body, kAnimWidth, kAnimHeight, 176u * 1024 * 1024) // (ours: 10 s, every frame)
                    : big ? media::DecodePicture(body, kBigWidth, kBigHeight, true)
                    : icon ? media::DecodePicture(body, kIconSize, kIconSize) : media::DecodePicture(body, kFileWidth, kFileHeight);
        } else {
            const bool web = url.rfind("web:", 0) == 0;
            std::string from = web ? url.substr(4) : url;
            if (web && from.rfind("https://", 0) == 0)
                from = GifPageImage(from); // (a GIF site's page: the GIF it shows; anything else as it is)
            const size_t cap = (web ? 10u : 2u) * 1024 * 1024;
            const bool ok = (!web || from.rfind("https://", 0) == 0) &&
                net::HttpGet(from, [&](const char* d, size_t n, uint64_t) { body.append(d, n); return body.size() < cap; },
                    error, L"FragmentsVR", L"Accept: image/*\r\n");
            const bool gif = body.size() > 4 && body.compare(0, 4, "GIF8") == 0;
            pic = !ok ? nullptr
                : web && gif ? media::DecodeAnimation(body, kAnimWidth, kAnimHeight, 64u * 1024 * 1024) // (animated: smaller, the size it's shown at)
                : web ? media::DecodePicture(body, kWebWidth, kWebHeight, true) : media::DecodePicture(body, kWidth, kHeight);
        }
        {
            std::lock_guard l(g_mutex);
            auto it = g_cache.find(url);
            if (it != g_cache.end()) {
                it->second.picture = pic;
                it->second.failed = !pic;
                it->second.bytes = PictureBytes(pic.get());
            }
        }
        ++g_version;
    }
    CoUninitialize();
}

} // namespace

std::shared_ptr<const media::Picture> Get(const std::string& url)
{
    if (url.empty())
        return nullptr;
    std::lock_guard l(g_mutex);
    const auto now = std::chrono::steady_clock::now();
    Entry& e = g_cache[url];
    e.used = now;
    if (!e.asked) {
        e.asked = true;
        g_queue.push_back(url);
        if (g_queue.size() > 40) { // dropped: forget it, so it's asked for again if it's still wanted
            if (g_queue.front() != url)
                g_cache.erase(g_queue.front());
            g_queue.pop_front();
        }
        if (!g_started) {
            g_started = true;
            std::thread(Worker).detach();
        }
        g_wake.notify_one();
    }
    if (g_cache.size() > 200) // forget ones not shown for a while
        for (auto it = g_cache.begin(); it != g_cache.end();)
            it = now - it->second.used > std::chrono::minutes(2) && it->first != url ? g_cache.erase(it) : std::next(it);
    for (auto it = g_cache.begin(); it != g_cache.end();) { // whole pictures are big: kept only while shown (web ones a minute)
        const bool big = it->first.rfind("big:", 0) == 0, web = it->first.rfind("web:", 0) == 0;
        const auto keep = big ? std::chrono::seconds(10) : std::chrono::seconds(60);
        it = (big || web) && (it->second.picture || it->second.failed) && now - it->second.used > keep && it->first != url ? g_cache.erase(it) : std::next(it);
    }
    size_t total = 0;
    for (const auto& [key, entry] : g_cache)
        total += entry.bytes;
    while (total > kCacheBytes) {
        auto oldest = g_cache.end();
        for (auto it = g_cache.begin(); it != g_cache.end(); ++it)
            if (it->second.bytes && it->first != url && now - it->second.used > std::chrono::seconds(1) && // (never one on screen)
                (oldest == g_cache.end() || it->second.used < oldest->second.used))
                oldest = it;
        if (oldest == g_cache.end())
            break; // all on screen: over the cap for now rather than reloading them in a loop
        total -= oldest->second.bytes;
        g_cache.erase(oldest); // (one still on screen keeps its copy; it's fetched again if asked for later)
    }
    return e.picture; // (never erased above: it is `url`)
}

bool Failed(const std::string& url)
{
    std::lock_guard l(g_mutex);
    const auto it = g_cache.find(url);
    return it != g_cache.end() && it->second.failed;
}

uint64_t Version()
{
    return g_version;
}

void Shutdown()
{
    g_stop = true;
    g_wake.notify_all();
}

} // namespace thumbs
