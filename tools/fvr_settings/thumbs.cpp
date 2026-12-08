// See thumbs.h.

#include "thumbs.h"

#include "netutil.h"

#include <windows.h>
#include <objbase.h>

#include <atomic>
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
    std::chrono::steady_clock::time_point used;
};

std::mutex g_mutex;
std::condition_variable g_wake;
std::map<std::string, Entry> g_cache;
std::deque<std::string> g_queue;
bool g_started = false; // (the thread is detached: it ends with the program)
std::atomic<bool> g_stop{ false };
std::atomic<uint64_t> g_version{ 1 };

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
        const bool file = url.rfind("file:", 0) == 0, big = url.rfind("big:", 0) == 0;
        if (file || big) { // a picture on this PC
            std::ifstream in(std::filesystem::path(net::Widen(url.substr(file ? 5 : 4))), std::ios::binary);
            body.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            if (!body.empty() && body.size() < 64u * 1024 * 1024)
                pic = big ? media::DecodePicture(body, kBigWidth, kBigHeight, true) : media::DecodePicture(body, kFileWidth, kFileHeight);
        } else {
            const bool ok = net::HttpGet(url, [&](const char* d, size_t n, uint64_t) { body.append(d, n); return body.size() < 2 * 1024 * 1024; },
                error, L"FragmentsVR", L"Accept: image/*\r\n");
            pic = ok ? media::DecodePicture(body, kWidth, kHeight) : nullptr;
        }
        {
            std::lock_guard l(g_mutex);
            auto it = g_cache.find(url);
            if (it != g_cache.end()) {
                it->second.picture = pic;
                it->second.failed = !pic;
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
    for (auto it = g_cache.begin(); it != g_cache.end();) // whole pictures are big: kept only while shown
        it = it->first.rfind("big:", 0) == 0 && it->second.picture && now - it->second.used > std::chrono::seconds(10) && it->first != url
            ? g_cache.erase(it) : std::next(it);
    for (auto it = g_cache.begin(); it != g_cache.end();) // whole pictures are big: only while shown
        it = it->first.rfind("big:", 0) == 0 && it->second.picture && now - it->second.used > std::chrono::seconds(10) && it->first != url
            ? g_cache.erase(it) : std::next(it);
    return e.picture;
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
