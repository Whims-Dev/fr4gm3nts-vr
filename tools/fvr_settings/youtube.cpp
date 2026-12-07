// See youtube.h.

#include "youtube.h"

#include "netutil.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <sstream>

namespace yt {

namespace {

constexpr char kToolUrl[] = "https://github.com/yt-dlp/yt-dlp/releases/latest/download/yt-dlp.exe";
constexpr char kSumsUrl[] = "https://github.com/yt-dlp/yt-dlp/releases/latest/download/SHA2-256SUMS";
// M4A (AAC) sound: Windows plays it with nothing else installed. 140 is YouTube's usual 128 kbps one.
constexpr wchar_t kAudioFormat[] = L"140/bestaudio[ext=m4a]";

std::wstring Wide(const std::string& s)
{
    if (s.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string Utf8(const std::wstring& w)
{
    if (w.empty())
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

// One argument, quoted the way programs built with the Microsoft C runtime (and Python) read it back.
std::wstring Quote(const std::wstring& arg)
{
    if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos)
        return arg;
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        if (c == L'"') {
            out.append(slashes * 2 + 1, L'\\');
            out += L'"';
        } else {
            out.append(slashes, L'\\');
            out += c;
        }
        slashes = 0;
    }
    out.append(slashes * 2, L'\\');
    out += L'"';
    return out;
}

fs::path ToolExe() { return ToolFolder() / L"yt-dlp.exe"; }

// Runs yt-dlp; every line it prints (both streams) goes to `line`. Returns its exit code,
// -1 when it didn't start or was stopped (`cancel` turned true).
int RunTool(const std::vector<std::wstring>& args, const std::function<void(const std::string&)>& line, const std::function<bool()>& cancel)
{
    std::wstring cmd = Quote(ToolExe().wstring());
    for (const std::wstring& a : args)
        cmd += L" " + Quote(a);
    SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
    HANDLE readEnd = nullptr, writeEnd = nullptr;
    if (!CreatePipe(&readEnd, &writeEnd, &sa, 0))
        return -1;
    SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{ sizeof(si) };
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = writeEnd;
    si.hStdError = writeEnd;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    const std::wstring dir = ToolFolder().wstring();
    const BOOL started = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, dir.c_str(), &si, &pi);
    CloseHandle(writeEnd);
    if (!started) {
        CloseHandle(readEnd);
        return -1;
    }
    std::string pending;
    bool stopped = false;
    char buf[4096];
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(readEnd, nullptr, 0, nullptr, &avail, nullptr))
            break; // it closed its end: done
        if (cancel && cancel()) {
            TerminateProcess(pi.hProcess, 1);
            stopped = true;
            break;
        }
        if (avail == 0) {
            Sleep(15);
            continue;
        }
        DWORD got = 0;
        if (!ReadFile(readEnd, buf, std::min<DWORD>(avail, sizeof(buf)), &got, nullptr) || got == 0)
            break;
        pending.append(buf, got);
        size_t nl;
        while ((nl = pending.find_first_of("\r\n")) != std::string::npos) {
            if (nl > 0 && line)
                line(pending.substr(0, nl));
            pending.erase(0, nl + 1);
        }
    }
    if (!pending.empty() && line && !stopped)
        line(pending);
    WaitForSingleObject(pi.hProcess, 10000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(readEnd);
    return stopped ? -1 : static_cast<int>(code);
}

// The number after "key": in JSON text (0 when missing or null).
float JsonNumber(const std::string& json, const std::string& key)
{
    const size_t at = json.find("\"" + key + "\":");
    if (at == std::string::npos)
        return 0;
    size_t i = at + key.size() + 3;
    while (i < json.size() && json[i] == ' ')
        ++i;
    return std::strtof(json.c_str() + i, nullptr);
}

// What yt-dlp said went wrong, shorter: "ERROR: [youtube] abc: Video unavailable" -> "Video unavailable".
std::string ErrorText(const std::string& line)
{
    std::string s = line.rfind("ERROR: ", 0) == 0 ? line.substr(7) : line;
    if (s.size() > 1 && s[0] == '[') {
        const size_t colon = s.find(": ");
        if (colon != std::string::npos)
            s = s.substr(colon + 2);
    }
    if (s.size() > 140)
        s = s.substr(0, 137) + "...";
    return s;
}

} // namespace

fs::path ToolFolder()
{
    PWSTR local = nullptr;
    SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local);
    fs::path p = fs::path(local ? local : L".") / L"FragmentsVR" / L"yt-dlp";
    CoTaskMemFree(local);
    return p;
}

Client::~Client()
{
    m_stop = true;
    std::vector<Job> threads;
    {
        std::lock_guard l(m_mutex);
        threads.swap(m_threads);
    }
    for (Job& j : threads)
        if (j.thread.joinable())
            j.thread.join();
}

void Client::Run(std::function<void()> job)
{
    static bool utf8 = [] { // (yt-dlp is Python: have it print UTF-8, titles aren't all English)
        SetEnvironmentVariableW(L"PYTHONIOENCODING", L"utf-8");
        SetEnvironmentVariableW(L"PYTHONUTF8", L"1");
        return true;
    }();
    (void)utf8;
    std::lock_guard l(m_mutex);
    for (auto it = m_threads.begin(); it != m_threads.end();) { // (let go of finished ones)
        if (*it->done) {
            it->thread.join();
            it = m_threads.erase(it);
        } else {
            ++it;
        }
    }
    auto done = std::make_shared<std::atomic<bool>>(false);
    m_threads.push_back({ std::thread([job = std::move(job), done] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        job();
        CoUninitialize();
        *done = true;
    }), done });
}

Client::Tool Client::ToolState()
{
    if (m_getting)
        return Tool::Getting;
    std::error_code ec;
    if (fs::exists(ToolExe(), ec))
        return Tool::Ready;
    std::lock_guard l(m_mutex);
    return m_toolFailed ? Tool::Failed : Tool::Missing;
}

std::string Client::ToolError() const
{
    std::lock_guard l(m_mutex);
    return m_toolError;
}

void Client::GetTool()
{
    if (m_getting.exchange(true))
        return;
    m_toolProgress = 0;
    {
        std::lock_guard l(m_mutex);
        m_toolFailed = false;
        m_toolError.clear();
    }
    Bump();
    Run([this] {
        std::error_code ec;
        fs::create_directories(ToolFolder(), ec);
        const fs::path part = ToolFolder() / L"yt-dlp.exe.part";
        std::string error;
        bool ok = false;
        for (int attempt = 0; attempt < 2 && !ok && !m_stop; ++attempt) { // (twice: a new release can land in between)
            std::ofstream out(part, std::ios::binary | std::ios::trunc);
            ok = out && net::HttpGet(kToolUrl, [&](const char* d, size_t n, uint64_t total) {
                out.write(d, static_cast<std::streamsize>(n));
                if (total > 0)
                    m_toolProgress = std::min(0.99f, static_cast<float>(static_cast<double>(out.tellp()) / total));
                Bump();
                return !m_stop.load();
            }, error, L"FragmentsVR", L"Accept: */*\r\n");
            out.close();
            std::string sums;
            if (ok)
                ok = net::HttpGet(kSumsUrl, [&](const char* d, size_t n, uint64_t) { sums.append(d, n); return sums.size() < 65536; }, error,
                    L"FragmentsVR", L"Accept: */*\r\n");
            if (ok) { // "<sha256>  yt-dlp.exe" must match what came
                std::string want, hex;
                std::istringstream in(sums);
                std::string l;
                while (std::getline(in, l)) {
                    if (!l.empty() && l.back() == '\r')
                        l.pop_back();
                    const size_t sp = l.find(' ');
                    if (sp != std::string::npos && l.substr(l.find_first_not_of(' ', sp)) == "yt-dlp.exe")
                        want = l.substr(0, sp);
                }
                ok = !want.empty() && net::Sha256File(part, hex) && _stricmp(hex.c_str(), want.c_str()) == 0;
                if (!ok)
                    error = "The download didn't match yt-dlp's published checksum";
            }
        }
        if (ok) {
            fs::rename(part, ToolExe(), ec);
            ok = !ec;
            if (!ok)
                error = "Couldn't put yt-dlp in place: " + ec.message();
        }
        if (!ok)
            fs::remove(part, ec);
        {
            std::lock_guard l(m_mutex);
            m_toolFailed = !ok;
            m_toolError = ok ? std::string() : error;
            m_updated = ok; // (just downloaded: it's the newest)
        }
        m_toolProgress = ok ? 1.0f : 0.0f;
        m_getting = false;
        Bump();
    });
}

bool Client::Update()
{
    std::lock_guard l(m_updateMutex);
    if (m_updated)
        return true;
    m_updated = true;
    const fs::path stamp = ToolFolder() / L"last_update.txt";
    std::error_code ec;
    const auto when = fs::last_write_time(stamp, ec);
    if (!ec && fs::file_time_type::clock::now() - when < std::chrono::hours(24))
        return true;
    RunTool({ L"-U" }, nullptr, [this] { return m_stop.load(); });
    std::ofstream(stamp, std::ios::trunc) << "checked\n";
    return true;
}

void Client::Search(const std::string& query)
{
    const uint64_t mine = ++m_searchId;
    m_searching = true;
    {
        std::lock_guard l(m_mutex);
        m_query = query;
        m_results.clear();
        m_searchError.clear();
    }
    Bump();
    Run([this, query, mine] {
        Update();
        std::vector<Video> found;
        std::string lastError;
        const int code = RunTool({ L"--ignore-config", L"--no-warnings", L"--flat-playlist", L"--dump-json", L"--encoding", L"utf-8",
                                     L"ytsearch15:" + Wide(query) },
            [&](const std::string& line) {
                if (line.rfind("ERROR:", 0) == 0) {
                    lastError = ErrorText(line);
                    return;
                }
                if (line.empty() || line[0] != '{')
                    return;
                Video v;
                v.id = net::JsonString(line, "id");
                v.title = net::JsonString(line, "title");
                v.channel = net::JsonString(line, "channel");
                if (v.channel.empty())
                    v.channel = net::JsonString(line, "uploader");
                v.seconds = JsonNumber(line, "duration");
                if (v.id.empty() || v.title.empty())
                    return;
                v.thumb = "https://i.ytimg.com/vi/" + v.id + "/mqdefault.jpg";
                found.push_back(std::move(v));
                if (mine == m_searchId) { // show them as they come
                    std::lock_guard l(m_mutex);
                    m_results = found;
                    Bump();
                }
            },
            [this, mine] { return m_stop.load() || mine != m_searchId; });
        if (mine != m_searchId)
            return;
        {
            std::lock_guard l(m_mutex);
            m_results = found;
            if (found.empty())
                m_searchError = code == -1 ? "Couldn't start yt-dlp" : !lastError.empty() ? lastError : "Nothing found";
        }
        m_searching = false;
        Bump();
    });
}

std::vector<Video> Client::Results() const
{
    std::lock_guard l(m_mutex);
    return m_results;
}

std::string Client::SearchError() const
{
    std::lock_guard l(m_mutex);
    return m_searchError;
}

std::string Client::LastQuery() const
{
    std::lock_guard l(m_mutex);
    return m_query;
}

void Client::Save(const Video& v, const fs::path& folder)
{
    {
        std::lock_guard l(m_mutex);
        SaveState& s = m_saves[v.id];
        if (s.active)
            return;
        s = SaveState();
        s.active = true;
    }
    Bump();
    const std::string id = v.id;
    Run([this, id, folder] {
        Update();
        std::error_code ec;
        const fs::path temp = ToolFolder() / L"temp";
        fs::create_directories(temp, ec);
        std::string lastError;
        fs::path file;
        const int code = RunTool({ L"--ignore-config", L"--no-warnings", L"--no-playlist", L"--encoding", L"utf-8", L"-f", kAudioFormat,
                                     L"--windows-filenames", L"--no-mtime", L"--newline", L"--progress", L"-P", folder.wstring(), L"-P",
                                     L"temp:" + temp.wstring(), L"-o", L"%(title).90B.%(ext)s", L"--progress-template",
                                     L"download:FVRP %(progress._percent_str)s", L"--print", L"after_move:FVRF %(filepath)s",
                                     L"https://www.youtube.com/watch?v=" + Wide(id) },
            [&](const std::string& line) {
                if (line.rfind("FVRP ", 0) == 0) {
                    const float pct = std::strtof(line.c_str() + 5, nullptr);
                    std::lock_guard l(m_mutex);
                    m_saves[id].progress = std::clamp(pct / 100.0f, 0.0f, 1.0f);
                    Bump();
                } else if (line.rfind("FVRF ", 0) == 0) {
                    file = fs::path(Wide(line.substr(5)));
                } else if (line.rfind("ERROR:", 0) == 0) {
                    lastError = ErrorText(line);
                }
            },
            [this] { return m_stop.load(); });
        {
            std::lock_guard l(m_mutex);
            SaveState& s = m_saves[id];
            s.active = false;
            s.done = code == 0 && !file.empty();
            s.failed = !s.done;
            s.file = file;
            s.progress = s.done ? 1.0f : s.progress;
            if (s.failed)
                s.error = code == -1 ? "Couldn't start yt-dlp" : lastError.find("format") != std::string::npos ? "No M4A sound for this video"
                        : !lastError.empty() ? lastError : "yt-dlp couldn't save it";
        }
        Bump();
    });
}

SaveState Client::Saving(const std::string& id) const
{
    std::lock_guard l(m_mutex);
    auto it = m_saves.find(id);
    return it == m_saves.end() ? SaveState() : it->second;
}

void Client::WantStream(const std::string& id)
{
    {
        std::lock_guard l(m_mutex);
        Stream& s = m_streams[id];
        if (s.asked && !s.failed)
            return;
        s = Stream();
        s.asked = true;
    }
    Run([this, id] {
        Update();
        std::string url;
        RunTool({ L"--ignore-config", L"--no-warnings", L"--no-playlist", L"-g", L"-f", kAudioFormat, L"https://www.youtube.com/watch?v=" + Wide(id) },
            [&](const std::string& line) {
                if (line.rfind("http", 0) == 0)
                    url = line;
            },
            [this] { return m_stop.load(); });
        {
            std::lock_guard l(m_mutex);
            Stream& s = m_streams[id];
            s.url = url;
            s.failed = url.empty();
        }
        Bump();
    });
}

std::string Client::StreamUrl(const std::string& id) const
{
    std::lock_guard l(m_mutex);
    auto it = m_streams.find(id);
    return it == m_streams.end() ? std::string() : it->second.url;
}

bool Client::StreamFailed(const std::string& id) const
{
    std::lock_guard l(m_mutex);
    auto it = m_streams.find(id);
    return it != m_streams.end() && it->second.failed;
}

} // namespace yt
