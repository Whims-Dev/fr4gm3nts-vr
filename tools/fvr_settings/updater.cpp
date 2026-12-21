#include "updater.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <sstream>
#include <thread>
#include <vector>

#include "../version.h"
#include "netutil.h"
#include "text.h"

namespace fs = std::filesystem;
using namespace net;

namespace {

const char* kRepo = "Whims-Dev/fr4gm3nts-vr";
const char* kAssetPrefix = "https://github.com/Whims-Dev/fr4gm3nts-vr/releases/download/";

// Testing: FVR_UPDATE_API=http://localhost:8000/releases.json makes the panel read that instead of GitHub,
// and then any download address in it is accepted.
std::string TestApi()
{
    char buf[1024]{};
    DWORD n = GetEnvironmentVariableA("FVR_UPDATE_API", buf, sizeof buf);
    return n > 0 && n < sizeof buf ? std::string(buf, n) : std::string();
}


fs::path ResultFile()
{
    wchar_t* local = nullptr;
    SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local);
    fs::path p = fs::path(local ? local : L".") / L"FragmentsVR" / L"update_result.txt";
    CoTaskMemFree(local);
    return p;
}

fs::path PrefsFile()
{
    wchar_t* local = nullptr;
    SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local);
    fs::path p = fs::path(local ? local : L".") / L"FragmentsVR" / L"update_check.txt";
    CoTaskMemFree(local);
    return p;
}

// Does the new release leave everything that needs SteamVR closed as it is here? `sums` is its .sha256 file:
// the installer's hash, then "# steamvr <hash> <path>" for each such file (scripts\make_installer.ps1).
// Compared with the files on this PC, not with the last release: people skip versions. Any doubt = no.
bool OnlyPanelChanges(const std::string& sums)
{
    wchar_t self[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, self, (DWORD)std::size(self));
    const fs::path root = fs::path(self).parent_path().parent_path().parent_path().parent_path(); // <root>\fragments\bin\win64
    bool driver = false;
    std::istringstream in(sums);
    for (std::string line; std::getline(in, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
            line.pop_back();
        const std::string mark = "# steamvr ";
        if (line.rfind(mark, 0) != 0)
            continue;
        if (line.size() < mark.size() + 66)
            return false;
        const std::string want = line.substr(mark.size(), 64), path = line.substr(mark.size() + 65);
        if (path.find("..") != std::string::npos || path.find(':') != std::string::npos || path[0] == '/' || path[0] == '\\')
            return false;
        std::string have;
        if (!Sha256File(root / text::Wide(path), have) || have != want)
            return false;
        driver = driver || path.find("driver_fragments.dll") != std::string::npos;
    }
    return driver; // (an older release's file has no such lines)
}

struct Ver {
    int n[3]{};
    std::string pre; // "beta", "beta2"; empty for a final release
};

Ver Parse(std::string s)
{
    Ver v;
    if (!s.empty() && (s[0] == 'v' || s[0] == 'V'))
        s.erase(0, 1);
    size_t dash = s.find('-');
    if (dash != std::string::npos) {
        v.pre = s.substr(dash + 1);
        s.resize(dash);
    }
    sscanf_s(s.c_str(), "%d.%d.%d", &v.n[0], &v.n[1], &v.n[2]);
    return v;
}

} // namespace

bool Updater::IsNewer(const std::string& candidate, const std::string& current)
{
    Ver a = Parse(candidate), b = Parse(current);
    for (int i = 0; i < 3; ++i)
        if (a.n[i] != b.n[i])
            return a.n[i] > b.n[i];
    if (a.pre.empty() != b.pre.empty())
        return a.pre.empty(); // 0.1.0 is newer than 0.1.0-beta
    if (a.pre.size() != b.pre.size())
        return a.pre.size() > b.pre.size(); // "beta10" after "beta9"
    return a.pre > b.pre;
}

const char* Updater::Version() { return FVR_VERSION; }

Updater::Updater() = default;
Updater::~Updater() = default;

void Updater::Init()
{
    std::ifstream f(PrefsFile());
    std::string line;
    if (f && std::getline(f, line))
        m_auto = line.find("off") == std::string::npos;
    {
        // What the last one-click update did (the installer writes it before starting SteamVR again).
        std::ifstream r(ResultFile());
        std::string status, text;
        if (r && std::getline(r, status)) {
            std::getline(r, text);
            std::lock_guard<std::mutex> lock(m_mutex);
            m_snap.resultShown = true;
            m_snap.resultOk = status.rfind("ok", 0) == 0;
            m_snap.resultLive = status.find("live") != std::string::npos;
            m_snap.resultText = text;
        }
        r.close();
        std::error_code ec;
        fs::remove(ResultFile(), ec);
    }
    { // the last update's downloaded installer (~25 MB) isn't needed once we're running (still running: it stays)
        std::error_code ec;
        fs::remove_all(fs::temp_directory_path(ec) / L"FragmentsVR-Update", ec);
    }
    m_nextAuto = 20.0; // seconds from now, so the first check does not slow the panel's start
    m_start = GetTickCount64();
}

void Updater::SetAutoCheck(bool on)
{
    m_auto = on;
    std::error_code ec;
    fs::create_directories(PrefsFile().parent_path(), ec);
    std::ofstream(PrefsFile()) << (on ? "on" : "off") << "\n";
}

void Updater::Tick()
{
    if (!m_auto || m_nextAuto < 0)
        return;
    const double now = (GetTickCount64() - m_start) / 1000.0;
    if (now >= m_nextAuto) {
        m_nextAuto = now + 12 * 3600.0;
        if (!m_busy && Get().state != State::Ready) // (a check would throw away the installer already downloaded)
            CheckNow();
    }
}

Updater::Snapshot Updater::Get() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snap;
}

void Updater::DebugSet(State s, const std::string& latest, const std::string& notes, float progress, const std::string& error, bool panelOnly)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_snap.panelOnly = panelOnly;
    m_snap.state = s;
    m_snap.latest = latest;
    m_snap.notes = notes;
    m_snap.progress = progress;
    m_snap.error = error;
}

void Updater::Set(State s, const std::string& error)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_snap.state = s;
    m_snap.error = error;
}

void Updater::CheckNow()
{
    if (m_busy.exchange(true))
        return;
    Set(State::Checking);
    std::thread([this] {
        CheckThread();
        m_busy = false;
    }).detach();
}

void Updater::CheckThread()
{
    const std::string test = TestApi();
    const std::string url = test.empty() ? std::string("https://api.github.com/repos/") + kRepo + "/releases?per_page=1" : test;
    std::string body, err;
    if (!HttpGet(url, [&](const char* d, size_t n, uint64_t) {
            body.append(d, n);
            return body.size() < 4 * 1024 * 1024;
        }, err)) {
        Set(State::Failed, err);
        return;
    }
    // The newest release (first in the list). Drafts are never listed to anonymous callers.
    const std::string tag = JsonString(body, "tag_name");
    if (tag.empty()) {
        Set(State::Failed, "No release found");
        return;
    }
    std::string latest = tag[0] == 'v' ? tag.substr(1) : tag;
    std::string exeUrl, shaUrl, exeName;
    for (size_t p = 0;;) {
        size_t end = 0;
        std::string u = JsonString(body, "browser_download_url", p, &end);
        if (u.empty())
            break;
        p = end;
        if (!test.empty() || u.rfind(kAssetPrefix, 0) == 0) {
            if (u.size() > 4 && u.compare(u.size() - 4, 4, ".exe") == 0 && u.find("Setup") != std::string::npos) {
                exeUrl = u;
                exeName = u.substr(u.rfind('/') + 1);
            } else if (u.size() > 7 && u.compare(u.size() - 7, 7, ".sha256") == 0) {
                shaUrl = u;
            }
        }
    }
    bool panelOnly = false;
    if (m_canLive && !exeUrl.empty() && !shaUrl.empty() && IsNewer(latest, FVR_VERSION)) {
        std::string sums, ignored; // (couldn't get it: the normal update, which says so if it fails again)
        if (HttpGet(shaUrl, [&](const char* d, size_t n, uint64_t) {
                sums.append(d, n);
                return sums.size() < 64 * 1024;
            }, ignored))
            panelOnly = OnlyPanelChanges(sums);
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_snap.panelOnly = panelOnly;
    m_snap.latest = latest;
    m_snap.notes = JsonString(body, "body");
    // html_url appears first for the uploader; the release's own page is the one ending in /releases/tag/...
    for (size_t p = 0;;) {
        size_t end = 0;
        std::string u = JsonString(body, "html_url", p, &end);
        if (u.empty())
            break;
        p = end;
        if (u.find("/releases/tag/") != std::string::npos) {
            m_snap.pageUrl = u;
            break;
        }
    }
    m_exeUrl = exeUrl;
    m_shaUrl = shaUrl;
    m_exeName = exeName;
    if (!IsNewer(latest, FVR_VERSION)) {
        m_snap.state = State::UpToDate;
        m_snap.error.clear();
    } else if (exeUrl.empty() || shaUrl.empty()) {
        m_snap.state = State::Failed;
        m_snap.error = "Version " + latest + " is out, but its installer or checksum is not attached yet";
    } else {
        m_snap.state = State::Available;
        m_snap.error.clear();
    }
}

void Updater::Download()
{
    if (Get().state != State::Available || m_busy.exchange(true))
        return;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snap.state = State::Downloading;
        m_snap.progress = 0;
        m_snap.error.clear();
    }
    std::thread([this] {
        DownloadThread();
        m_busy = false;
    }).detach();
}

void Updater::DownloadThread()
{
    std::string exeUrl, shaUrl, name;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        exeUrl = m_exeUrl;
        shaUrl = m_shaUrl;
        name = m_exeName;
    }
    // Only a plain file name, never a path.
    name = fs::path(name).filename().string();
    if (name.empty() || name.find("..") != std::string::npos) {
        Set(State::Failed, "Odd installer name");
        return;
    }
    std::error_code ec;
    fs::path dir = fs::temp_directory_path(ec) / L"FragmentsVR-Update";
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    const fs::path part = dir / (name + ".part"), final = dir / name;

    std::string expected, err;
    if (!HttpGet(shaUrl, [&](const char* d, size_t n, uint64_t) {
            expected.append(d, n);
            return expected.size() < 64 * 1024;
        }, err)) {
        Set(State::Failed, "Could not get the checksum: " + err);
        return;
    }
    expected = expected.substr(0, 64);
    std::transform(expected.begin(), expected.end(), expected.begin(), [](unsigned char c) { return (char)std::tolower(c); });

    uint64_t got = 0;
    {
        std::ofstream out(part, std::ios::binary);
        if (!out) {
            Set(State::Failed, "Could not write to the temp folder");
            return;
        }
        if (!HttpGet(exeUrl, [&](const char* d, size_t n, uint64_t total) {
                out.write(d, (std::streamsize)n);
                got += n;
                if (total > 0) {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    m_snap.progress = (float)((double)got / (double)total);
                }
                return (bool)out;
            }, err)) {
            out.close();
            fs::remove(part, ec);
            Set(State::Failed, "Download failed: " + err);
            return;
        }
    }
    std::string actual;
    if (!Sha256File(part, actual) || actual != expected) {
        fs::remove(part, ec);
        Set(State::Failed, "The download did not match its checksum, so it was thrown away");
        return;
    }
    fs::rename(part, final, ec);
    if (ec) {
        Set(State::Failed, "Could not save the installer");
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_installerPath = text::Utf8(final.wstring()); // (UTF-8: read back with text::Wide)
        m_snap.progress = 1;
        m_snap.state = State::Ready;
    }
}

void Updater::DebugResult(bool ok, const std::string& text)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_snap.resultShown = true;
    m_snap.resultOk = ok;
    m_snap.resultText = text;
}

void Updater::DismissResult()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_snap.resultShown = false;
}

bool Updater::LaunchUpdate(unsigned long gamePid)
{
    std::string path;
    bool live = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snap.state != State::Ready)
            return false;
        path = m_installerPath;
        live = m_snap.panelOnly;
    }
    std::wstring cmd = L"\"" + text::Wide(path) + L"\" /update";
    if (live)
        cmd += L" /live /panelpid=" + std::to_wstring(GetCurrentProcessId());
    else if (gamePid)
        cmd += L" /closepid=" + std::to_wstring(gamePid);
    STARTUPINFOW si{ sizeof si };
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr, nullptr, &si, &pi))
        return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

bool Updater::LaunchInstaller()
{
    std::string path;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snap.state != State::Ready)
            return false;
        path = m_installerPath;
    }
    std::wstring cmd = L"\"" + text::Wide(path) + L"\"";
    STARTUPINFOW si{ sizeof si };
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
        return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}
