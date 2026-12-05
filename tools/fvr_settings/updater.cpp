#include "updater.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#include <shlobj.h>
#include <winhttp.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <thread>
#include <vector>

#include "../version.h"

namespace fs = std::filesystem;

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

std::wstring Widen(const std::string& s)
{
    if (s.empty())
        return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

// GET a URL. The body goes to `sink` in pieces; `total` is the Content-Length when the server says (else 0).
bool HttpGet(const std::string& url, const std::function<bool(const char*, size_t, uint64_t total)>& sink, std::string& error)
{
    std::wstring wurl = Widen(url);
    URL_COMPONENTS uc{ sizeof uc };
    wchar_t host[256]{}, path[2048]{};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) {
        error = "Bad address";
        return false;
    }
    HINTERNET ses = WinHttpOpen(L"FragmentsVR-Updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
    if (!ses) {
        error = "Could not start the connection";
        return false;
    }
    WinHttpSetTimeouts(ses, 10000, 10000, 20000, 30000);
    HINTERNET con = WinHttpConnect(ses, host, uc.nPort, 0);
    HINTERNET req = con ? WinHttpOpenRequest(con, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                             uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : nullptr;
    bool ok = false;
    if (req) {
        const wchar_t* hdr = L"Accept: application/vnd.github+json\r\n";
        if (WinHttpSendRequest(req, hdr, (DWORD)-1, nullptr, 0, 0, 0) && WinHttpReceiveResponse(req, nullptr)) {
            DWORD status = 0, sz = sizeof status;
            WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &sz, WINHTTP_NO_HEADER_INDEX);
            if (status != 200) {
                error = "The server answered " + std::to_string(status);
            } else {
                wchar_t len[32]{};
                sz = sizeof len;
                uint64_t total = 0;
                if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH, nullptr, len, &sz, WINHTTP_NO_HEADER_INDEX))
                    total = _wcstoui64(len, nullptr, 10);
                std::vector<char> buf(64 * 1024);
                ok = true;
                for (;;) {
                    DWORD got = 0;
                    if (!WinHttpReadData(req, buf.data(), (DWORD)buf.size(), &got)) {
                        error = "The connection dropped";
                        ok = false;
                        break;
                    }
                    if (got == 0)
                        break;
                    if (!sink(buf.data(), got, total)) {
                        error = "Stopped";
                        ok = false;
                        break;
                    }
                }
            }
        } else {
            error = "Could not reach the server (no internet?)";
        }
    } else {
        error = "Could not open the connection";
    }
    if (req)
        WinHttpCloseHandle(req);
    if (con)
        WinHttpCloseHandle(con);
    WinHttpCloseHandle(ses);
    return ok;
}

// The string after `"key":` in JSON text, unescaped. Empty when missing.
std::string JsonString(const std::string& json, const std::string& key, size_t from = 0, size_t* end = nullptr)
{
    const std::string pat = "\"" + key + "\"";
    size_t p = json.find(pat, from);
    while (p != std::string::npos) {
        size_t q = p + pat.size();
        while (q < json.size() && (json[q] == ' ' || json[q] == ':'))
            ++q;
        if (q < json.size() && json[q] == '"') {
            std::string out;
            for (++q; q < json.size() && json[q] != '"'; ++q) {
                if (json[q] == '\\' && q + 1 < json.size()) {
                    char c = json[++q];
                    if (c == 'n') out += '\n';
                    else if (c == 'r') {}
                    else if (c == 't') out += ' ';
                    else if (c == 'u' && q + 4 < json.size()) {
                        unsigned cp = (unsigned)strtoul(json.substr(q + 1, 4).c_str(), nullptr, 16);
                        out += cp < 0x80 ? std::string(1, (char)cp) : std::string("?");
                        q += 4;
                    } else out += c;
                } else {
                    out += json[q];
                }
            }
            if (end)
                *end = q;
            return out;
        }
        p = json.find(pat, p + 1); // the key was there but not as a string; look further
    }
    return {};
}

bool Sha256File(const fs::path& file, std::string& hex)
{
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0)
        return false;
    BCRYPT_HASH_HANDLE h = nullptr;
    bool ok = BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0;
    std::ifstream in(file, std::ios::binary);
    std::vector<char> buf(256 * 1024);
    while (ok && in) {
        in.read(buf.data(), buf.size());
        if (in.gcount() > 0)
            ok = BCryptHashData(h, (PUCHAR)buf.data(), (ULONG)in.gcount(), 0) == 0;
    }
    UCHAR digest[32]{};
    if (ok)
        ok = BCryptFinishHash(h, digest, 32, 0) == 0;
    if (h)
        BCryptDestroyHash(h);
    BCryptCloseAlgorithmProvider(alg, 0);
    if (!ok)
        return false;
    hex.clear();
    char two[3];
    for (UCHAR b : digest) {
        snprintf(two, sizeof two, "%02x", b);
        hex += two;
    }
    return true;
}

fs::path PrefsFile()
{
    wchar_t* local = nullptr;
    SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local);
    fs::path p = fs::path(local ? local : L".") / L"FragmentsVR" / L"update_check.txt";
    CoTaskMemFree(local);
    return p;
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
        if (!m_busy)
            CheckNow();
    }
}

Updater::Snapshot Updater::Get() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snap;
}

void Updater::DebugSet(State s, const std::string& latest, const std::string& notes, float progress, const std::string& error)
{
    std::lock_guard<std::mutex> lock(m_mutex);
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
    std::lock_guard<std::mutex> lock(m_mutex);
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
            return expected.size() < 4096;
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
        m_installerPath = final.string();
        m_snap.progress = 1;
        m_snap.state = State::Ready;
    }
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
    std::wstring cmd = L"\"" + Widen(path) + L"\"";
    STARTUPINFOW si{ sizeof si };
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
        return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}
