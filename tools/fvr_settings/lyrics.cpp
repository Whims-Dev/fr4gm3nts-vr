#include "lyrics.h"

#include "netutil.h"
#include "../version.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <sstream>

namespace lyrics {

namespace {

std::string Lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string UrlEncode(const std::string& s)
{
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (const unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

// The number after `"key":` in one JSON object; -1 when missing or not a number.
double JsonNumber(const std::string& json, const std::string& key)
{
    const std::string pat = "\"" + key + "\"";
    const size_t p = json.find(pat);
    if (p == std::string::npos)
        return -1;
    size_t q = p + pat.size();
    while (q < json.size() && (json[q] == ' ' || json[q] == ':'))
        ++q;
    char* end = nullptr;
    const double v = std::strtod(json.c_str() + q, &end);
    return end == json.c_str() + q ? -1 : v;
}

// The top-level {...} objects of a JSON array (strings with braces in them handled).
std::vector<std::string> Objects(const std::string& json)
{
    std::vector<std::string> out;
    int depth = 0;
    bool inString = false;
    size_t start = 0;
    for (size_t i = 0; i < json.size(); ++i) {
        const char c = json[i];
        if (inString) {
            if (c == '\\')
                ++i;
            else if (c == '"')
                inString = false;
        } else if (c == '"') {
            inString = true;
        } else if (c == '{') {
            if (depth++ == 0)
                start = i;
        } else if (c == '}' && depth > 0) {
            if (--depth == 0)
                out.push_back(json.substr(start, i - start + 1));
        }
    }
    return out;
}

bool HttpText(const std::string& url, std::string& body, std::string& error)
{
    body.clear();
    static const std::wstring agent = net::Widen(std::string("FragmentsVR/") + FVR_VERSION + " (https://github.com/Whims-Dev/fr4gm3nts-vr)");
    return net::HttpGet(url, [&](const char* data, size_t n, uint64_t) {
        body.append(data, n);
        return body.size() < 4 * 1024 * 1024;
    }, error, agent.c_str(), L"Accept: application/json\r\n");
}

} // namespace

std::string Key(const std::string& title, const std::string& artist)
{
    return Lower(title) + "\n" + Lower(artist);
}

std::vector<Line> ParseLrc(const std::string& lrc)
{
    std::vector<Line> lines;
    std::istringstream in(lrc);
    for (std::string row; std::getline(in, row);) {
        if (!row.empty() && row.back() == '\r')
            row.pop_back();
        // One or more [mm:ss.xx] stamps, then the words.
        std::vector<double> times;
        size_t p = 0;
        while (p < row.size() && row[p] == '[') {
            const size_t close = row.find(']', p);
            if (close == std::string::npos)
                break;
            const std::string tag = row.substr(p + 1, close - p - 1);
            int mm = 0;
            double ss = 0;
            char colon = 0;
            std::istringstream t(tag);
            if (t >> mm >> colon >> ss && colon == ':' && std::isdigit(static_cast<unsigned char>(tag[0])))
                times.push_back(mm * 60.0 + ss);
            p = close + 1;
        }
        if (times.empty())
            continue; // [ar:...] and other tags, or plain text
        // The words, taking out any <mm:ss.xx> word stamps (kept as offsets into the text).
        std::string text;
        std::vector<std::pair<double, size_t>> words;
        for (size_t q = p; q < row.size();) {
            if (row[q] == '<') {
                const size_t close = row.find('>', q);
                int mm = 0;
                double ss = 0;
                char colon = 0;
                std::istringstream t(close == std::string::npos ? "" : row.substr(q + 1, close - q - 1));
                if (close != std::string::npos && t >> mm >> colon >> ss && colon == ':') {
                    words.emplace_back(mm * 60.0 + ss, text.size());
                    q = close + 1;
                    continue;
                }
            }
            text += row[q++];
        }
        size_t lead = 0;
        while (lead < text.size() && std::isspace(static_cast<unsigned char>(text[lead])))
            ++lead;
        text.erase(0, lead);
        for (auto& w : words) {
            w.second = w.second > lead ? w.second - lead : 0;
            while (w.second < text.size() && std::isspace(static_cast<unsigned char>(text[w.second])))
                ++w.second; // a stamp before the space: the word starts after it
        }
        while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())))
            text.pop_back();
        std::erase_if(words, [&](const auto& w) { return w.second >= text.size(); });
        for (const double t : times)
            lines.push_back({ t, text, words });
    }
    std::stable_sort(lines.begin(), lines.end(), [](const Line& a, const Line& b) { return a.time < b.time; });
    return lines;
}

int LineAt(const Result& r, double seconds)
{
    const auto it = std::upper_bound(r.lines.begin(), r.lines.end(), seconds, [](double s, const Line& l) { return s < l.time; });
    return static_cast<int>(it - r.lines.begin()) - 1;
}

size_t SungBytes(const Result& r, int index, double seconds)
{
    if (index < 0 || index >= static_cast<int>(r.lines.size()))
        return 0;
    const Line& line = r.lines[index];
    const std::string& s = line.text;
    auto wordEnd = [&](size_t from) { // the end of the word starting at `from`
        size_t e = from;
        while (e < s.size() && !std::isspace(static_cast<unsigned char>(s[e])))
            ++e;
        return e;
    };
    if (!line.words.empty()) {
        size_t sung = 0;
        for (const auto& [t, at] : line.words)
            if (t <= seconds)
                sung = wordEnd(at);
        return sung;
    }
    // No word timings: the whole line at once (an estimate was tried; too far off to be useful).
    (void)seconds;
    return s.size();
}

bool HasWordTimings(const Result& r)
{
    return std::any_of(r.lines.begin(), r.lines.end(), [](const Line& l) { return !l.words.empty(); });
}

void Fetcher::Start()
{
    if (m_thread.joinable())
        return;
    m_stop = false;
    m_thread = std::thread([this] { Run(); });
}

void Fetcher::Stop()
{
    {
        std::lock_guard l(m_mutex);
        m_stop = true;
    }
    m_wake.notify_all();
    if (m_thread.joinable())
        m_thread.join();
}

void Fetcher::Want(const std::string& title, const std::string& artist, const std::string& album, double duration)
{
    const std::string key = Key(title, artist);
    std::lock_guard l(m_mutex);
    if (key == m_want.key)
        return;
    m_want = { key, title, artist, album, duration };
    const auto hit = m_cache.find(key);
    m_current = hit != m_cache.end() ? hit->second : nullptr;
    m_pending = hit == m_cache.end() && !title.empty();
    ++m_version;
    if (m_pending)
        m_wake.notify_all();
}

std::shared_ptr<const Result> Fetcher::Get() const
{
    std::lock_guard l(m_mutex);
    return m_current;
}

void Fetcher::Run()
{
    std::unique_lock l(m_mutex);
    while (!m_stop) {
        m_wake.wait(l, [&] { return m_stop || m_pending; });
        if (m_stop)
            break;
        const Wanted want = m_want;
        m_pending = false;
        l.unlock();
        std::shared_ptr<Result> r = Fetch(want.title, want.artist, want.album, want.duration);
        l.lock();
        if (!r) { // couldn't reach LRCLIB: try again when the song comes round again
            continue;
        }
        r->key = want.key;
        if (m_cache.size() > 200)
            m_cache.clear();
        m_cache[want.key] = r;
        if (m_want.key == want.key) {
            m_current = r;
            ++m_version;
        }
    }
}

// Null = LRCLIB couldn't be reached; a Result with found=false = it has no timed lyrics.
std::shared_ptr<Result> Fetcher::Fetch(const std::string& title, const std::string& artist, const std::string& album, double duration)
{
    auto r = std::make_shared<Result>();
    std::string body, error;
    // The exact song first (LRCLIB matches the length within 2 s)...
    std::string url = "https://lrclib.net/api/get?track_name=" + UrlEncode(title) + "&artist_name=" + UrlEncode(artist);
    if (!album.empty())
        url += "&album_name=" + UrlEncode(album);
    if (duration > 0)
        url += "&duration=" + std::to_string(static_cast<int>(std::lround(duration)));
    if (HttpText(url, body, error)) {
        r->lines = ParseLrc(net::JsonString(body, "syncedLyrics"));
    } else if (error.find("404") == std::string::npos) {
        if (log)
            log("lyrics: LRCLIB: " + error);
        return nullptr;
    }
    // ...else a search, taking the first with timed lyrics and about the same length.
    if (r->lines.empty()) {
        url = "https://lrclib.net/api/search?track_name=" + UrlEncode(title) + "&artist_name=" + UrlEncode(artist);
        if (!HttpText(url, body, error)) {
            if (log)
                log("lyrics: LRCLIB search: " + error);
            return nullptr;
        }
        for (const std::string& obj : Objects(body)) {
            const double d = JsonNumber(obj, "duration");
            if (duration > 0 && d > 0 && std::fabs(d - duration) > 5)
                continue;
            r->lines = ParseLrc(net::JsonString(obj, "syncedLyrics"));
            if (!r->lines.empty())
                break;
        }
    }
    r->found = !r->lines.empty();
    if (log)
        log("lyrics: \"" + title + "\": " + (r->found ? std::to_string(r->lines.size()) + " timed lines" : std::string("none found")));
    return r;
}

} // namespace lyrics
