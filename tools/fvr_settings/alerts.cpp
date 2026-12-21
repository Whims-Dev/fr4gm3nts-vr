#include "alerts.h"
#include "netutil.h"
#include "text.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>

#include <winsqlite/winsqlite3.h> // (Windows' own SQLite: reading the notification database)
#pragma comment(lib, "winsqlite3.lib")
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.UI.Notifications.h>
#include <winrt/Windows.UI.Notifications.Management.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string_view>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <set>
#include <sstream>

namespace panel {
void Log(const char* fmt, ...); // common.cpp (never given message text)
}

namespace alerts {

namespace {

constexpr size_t kMaxAlerts = 300;
constexpr int64_t kMergeWindow = 30 * 60; // a repeat within 30 min bumps the count
constexpr unsigned short kAppsPort = 42069;  // XSOverlay's notification port (UDP)

int64_t UnixNow() { return static_cast<int64_t>(std::time(nullptr)); }

std::string Utf8(const winrt::hstring& s)
{
    return winrt::to_string(s);
}

// XSOverlay messages may carry rich text (<color=#fff>, <b>): keep the words.
std::string StripTags(const std::string& s)
{
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '<') {
            const size_t close = s.find('>', i);
            if (close != std::string::npos && close - i < 40) {
                i = close;
                continue;
            }
        }
        out += s[i];
    }
    return out;
}

// Which program has this UDP port open (for "In use by XSOverlay"); empty if none.
std::string UdpPortOwner(unsigned short port)
{
    ULONG size = 0;
    GetExtendedUdpTable(nullptr, &size, FALSE, AF_INET, UDP_TABLE_OWNER_PID, 0);
    std::vector<unsigned char> buf(size + 1024);
    size = static_cast<ULONG>(buf.size());
    if (GetExtendedUdpTable(buf.data(), &size, FALSE, AF_INET, UDP_TABLE_OWNER_PID, 0) != NO_ERROR)
        return {};
    const auto* table = reinterpret_cast<const MIB_UDPTABLE_OWNER_PID*>(buf.data());
    for (DWORD i = 0; i < table->dwNumEntries; ++i) {
        const MIB_UDPROW_OWNER_PID& row = table->table[i];
        if (ntohs(static_cast<u_short>(row.dwLocalPort)) != port || row.dwOwningPid == GetCurrentProcessId())
            continue;
        std::string name = "another program";
        if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, row.dwOwningPid)) {
            wchar_t path[MAX_PATH];
            DWORD len = MAX_PATH;
            if (QueryFullProcessImageNameW(h, 0, path, &len)) {
                std::filesystem::path p(path);
                name = text::Utf8(p.stem().wstring());
            }
            CloseHandle(h);
        }
        return name;
    }
    return {};
}

} // namespace

std::string ImageLink(const std::string& text, size_t* at, size_t* length)
{
    for (size_t from = 0;;) {
        const size_t s = text.find("https://", from);
        if (s == std::string::npos)
            return {};
        size_t e = s;
        while (e < text.size() && static_cast<unsigned char>(text[e]) > 32 && std::string_view("<>\"'`|").find(text[e]) == std::string_view::npos)
            ++e;
        while (e > s + 8 && std::string_view(").,!?:;]").find(text[e - 1]) != std::string_view::npos)
            --e;
        from = e;
        std::string url = text.substr(s, e - s);
        std::string low = url;
        for (char& c : low)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        const size_t hostEnd = low.find_first_of("/?#", 8);
        const std::string host = low.substr(8, hostEnd == std::string::npos ? std::string::npos : hostEnd - 8);
        std::string path = hostEnd == std::string::npos ? std::string() : low.substr(hostEnd);
        path = path.substr(0, path.find_first_of("?#"));
        auto ends = [&](const char* x) { const size_t n = std::strlen(x); return path.size() >= n && path.compare(path.size() - n, n, x) == 0; };
        const bool picture = ends(".png") || ends(".jpg") || ends(".jpeg") || ends(".gif") || ends(".webp") || ends(".bmp");
        const bool video = ends(".mp4") || ends(".mov") || ends(".webm") || ends(".mkv") || ends(".mp3") || ends(".ogg") || ends(".wav");
        const bool discord = (host == "cdn.discordapp.com" || host == "media.discordapp.net") && path.rfind("/attachments/", 0) == 0;
        // A GIF site's page (Discord's GIF picker sends these: KLIPY now, Tenor before): thumbs reads the page's
        // og:image to get the GIF itself.
        const bool gifPage = ((host == "tenor.com" || host == "www.tenor.com") && path.rfind("/view/", 0) == 0) ||
                             ((host == "giphy.com" || host == "www.giphy.com") && path.rfind("/gifs/", 0) == 0) ||
                             ((host == "klipy.com" || host == "www.klipy.com") &&
                                 (path.rfind("/gifs/", 0) == 0 || path.rfind("/clips/", 0) == 0 || path.rfind("/stickers/", 0) == 0));
        if (url.size() < 2000 && (picture || gifPage || (discord && !video))) {
            if (at)
                *at = s;
            if (length)
                *length = e - s;
            return url;
        }
    }
}

std::string Ago(int64_t time, int64_t now)
{
    const int64_t d = std::max<int64_t>(0, now - time);
    char s[32];
    if (d < 60)
        return "now";
    if (d < 3600)
        snprintf(s, sizeof(s), "%d min", static_cast<int>(d / 60));
    else if (d < 86400)
        snprintf(s, sizeof(s), "%d h", static_cast<int>(d / 3600));
    else {
        const std::time_t t = static_cast<std::time_t>(time);
        std::tm tm{};
        localtime_s(&tm, &t);
        std::strftime(s, sizeof(s), "%#d %b", &tm);
    }
    return s;
}

Store::~Store()
{
    Stop();
}

void Store::Start(const std::filesystem::path& folder)
{
    m_folder = folder;
    std::ifstream f(folder / "notifications.ini");
    std::string line;
    while (std::getline(f, line)) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "windows")
            m_settings.windows = v != "0";
        else if (k == "apps")
            m_settings.apps = v != "0";
        else if (k == "eyes")
            m_settings.eyes = v != "0";
        else if (k == "voice_in_view")
            m_settings.voiceInView = v != "0";
        else if (k == "eyes_follow")
            m_settings.eyesFollow = v != "0";
        else if (k == "quiet_busy")
            m_settings.quietBusy = v != "0";
        else if (k == "addon") { // addon=<0|1>\t<file>
            if (v.size() > 2 && v[1] == '\t')
                m_settings.addonOn[v.substr(2)] = v[0] == '1';
        } else if (k == "kind") { // kind=<0|1>\t<file>/<kind>
            if (v.size() > 2 && v[1] == '\t')
                m_settings.kindPopup[v.substr(2)] = v[0] == '1';
        } else if (k == "popup")
            m_settings.popup = v != "0";
        else if (k == "hide_text")
            m_settings.hideText = v == "1";
        else if (k == "mute") { // mute=<until>\t<app>
            const size_t tab = v.find('\t');
            if (tab != std::string::npos) {
                const int64_t until = std::atoll(v.substr(0, tab).c_str());
                if (until > UnixNow())
                    m_settings.mutedUntil[v.substr(tab + 1)] = until;
            }
        }
    }
    if (m_settings.windows)
        StartWindows();
    if (m_settings.apps)
        StartApps();
}

void Store::Stop()
{
    StopWindows();
    StopApps();
}

void Store::Save() const
{
    if (m_folder.empty())
        return;
    std::ofstream f(m_folder / "notifications.ini");
    f << "windows=" << (m_settings.windows ? 1 : 0) << "\n";
    f << "apps=" << (m_settings.apps ? 1 : 0) << "\n";
    f << "hide_text=" << (m_settings.hideText ? 1 : 0) << "\n";
    f << "popup=" << (m_settings.popup ? 1 : 0) << "\n";
    f << "quiet_busy=" << (m_settings.quietBusy ? 1 : 0) << "\n";
    f << "eyes=" << (m_settings.eyes ? 1 : 0) << "\n";
    f << "eyes_follow=" << (m_settings.eyesFollow ? 1 : 0) << "\n";
    f << "voice_in_view=" << (m_settings.voiceInView ? 1 : 0) << "\n";
    for (const auto& [k, on] : m_settings.addonOn)
        f << "addon=" << (on ? 1 : 0) << "\t" << k << "\n";
    for (const auto& [k, on] : m_settings.kindPopup)
        f << "kind=" << (on ? 1 : 0) << "\t" << k << "\n";
    for (const auto& [app, until] : m_settings.mutedUntil)
        f << "mute=" << until << "\t" << app << "\n";
}

void Store::Set(const Settings& s)
{
    const bool windows = s.windows != m_settings.windows, apps = s.apps != m_settings.apps;
    m_settings = s;
    Save();
    if (windows)
        m_settings.windows ? StartWindows() : StopWindows();
    if (apps)
        m_settings.apps ? StartApps() : StopApps();
    ++m_version;
}

void Store::Mute(const std::string& app, int minutes)
{
    m_settings.mutedUntil[app] = UnixNow() + minutes * 60;
    Save();
    ++m_version;
}

void Store::Unmute(const std::string& app)
{
    m_settings.mutedUntil.erase(app);
    Save();
    ++m_version;
}

bool Store::Muted(const std::string& app) const
{
    const auto it = m_settings.mutedUntil.find(app);
    return it != m_settings.mutedUntil.end() && it->second > UnixNow();
}

int Store::Unread() const
{
    int n = 0;
    for (const Alert& a : m_list)
        n += a.read ? 0 : 1;
    return n;
}

SourceState Store::State(Source s) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_state[static_cast<int>(s)];
}

void Store::SetState(Source s, SourceState::Kind k, std::string text)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    SourceState& st = m_state[static_cast<int>(s)];
    if (st.kind == k && st.text == text)
        return;
    st.kind = k;
    st.text = std::move(text);
    m_stateChanged = true;
}

void Store::MarkAllRead()
{
    bool any = false;
    for (Alert& a : m_list)
        if (!a.read)
            a.read = any = true;
    if (any)
        ++m_version;
}

void Store::MarkRead(uint64_t id)
{
    for (Alert& a : m_list)
        if (a.id == id && !a.read) {
            a.read = true;
            ++m_version;
        }
}

const Alert* Store::Find(uint64_t id) const
{
    for (const Alert& a : m_list)
        if (a.id == id)
            return &a;
    return nullptr;
}

std::vector<uint64_t> Store::TakeFresh()
{
    std::vector<uint64_t> out;
    out.swap(m_fresh);
    return out;
}

void Store::PostFromAddon(const std::string& file, const std::string& name, const std::string& kind, bool kindDefault, const std::string& title,
    const std::string& body, const std::string& detail, const std::string& key, bool problem, int64_t time, bool replayed, bool noPopup)
{
    if (!AddonOn(file))
        return; // its bell is off (the Add-ons page)
    Alert a;
    a.source = Source::Addon;
    a.app = name;
    a.addonFile = file;
    a.kind = kind;
    a.title = title;
    a.body = body;
    a.detail = detail;
    a.key = "a\x1f" + file + "\x1f" + (key.empty() ? kind + "\x1f" + title + "\x1f" + body : key);
    a.tone = problem ? Tone::Problem : Tone::Info;
    a.time = time;
    a.history = a.read = replayed;
    a.quiet = noPopup || !KindPopup(file, kind, kindDefault);
    Post(std::move(a));
}

bool Store::AddonOn(const std::string& file) const
{
    const auto it = m_settings.addonOn.find(file);
    return it != m_settings.addonOn.end() && it->second;
}

void Store::SetAddonOn(const std::string& file, bool on)
{
    m_settings.addonOn[file] = on;
    if (!on) // what it posted goes too (its tab is gone)
        std::erase_if(m_list, [&](const Alert& a) { return a.source == Source::Addon && a.addonFile == file; });
    Save();
    ++m_version;
}

bool Store::KindPopup(const std::string& file, const std::string& kind, bool kindDefault) const
{
    const auto it = m_settings.kindPopup.find(file + "/" + kind);
    return it == m_settings.kindPopup.end() ? kindDefault : it->second;
}

void Store::SetKindPopup(const std::string& file, const std::string& kind, bool on)
{
    m_settings.kindPopup[file + "/" + kind] = on;
    Save();
    ++m_version;
}

void Store::Clear()
{
    if (m_list.empty())
        return;
    m_list.clear();
    ++m_version;
}

void Store::Remove(uint64_t id)
{
    const auto it = std::find_if(m_list.begin(), m_list.end(), [&](const Alert& a) { return a.id == id; });
    if (it != m_list.end()) {
        m_list.erase(it);
        ++m_version;
    }
}

void Store::Post(Alert a)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_incoming.size() < 500) // (something flooding: drop the excess)
        m_incoming.push_back(std::move(a));
}

uint64_t Store::Merge(Alert a)
{
    if (a.time == 0)
        a.time = UnixNow();
    if (!a.key.empty() && a.history) {
        // Caught up on again (an add-on reloaded and re-read its log): already in the list.
        const auto seen = std::find_if(m_list.begin(), m_list.end(), [&](const Alert& o) { return o.key == a.key && o.time >= a.time; });
        if (seen != m_list.end())
            return seen->id;
    }
    if (!a.key.empty()) {
        const auto it = std::find_if(m_list.begin(), m_list.end(), [&](const Alert& o) { return o.key == a.key && a.time - o.time < kMergeWindow; });
        if (it != m_list.end()) {
            Alert merged = *it;
            merged.count += a.count;
            merged.time = std::max(merged.time, a.time);
            merged.read = merged.read && a.history;
            merged.history = merged.history && a.history;
            merged.body = a.body;
            merged.detail = a.detail;
            if (!a.icon.empty())
                merged.icon = a.icon;
            m_list.erase(it);
            m_list.push_front(std::move(merged));
            return m_list.front().id;
        }
    }
    a.id = m_nextId++;
    const uint64_t id = a.id;
    // (history goes in at its own time; new ones on top)
    auto pos = m_list.begin();
    while (pos != m_list.end() && pos->time > a.time)
        ++pos;
    m_list.insert(pos, std::move(a));
    while (m_list.size() > kMaxAlerts)
        m_list.pop_back();
    return id;
}

bool Store::Update()
{
    std::vector<Alert> in;
    bool stateChanged;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        in.swap(m_incoming);
        stateChanged = m_stateChanged;
        m_stateChanged = false;
    }
    for (Alert& a : in) {
        const bool fresh = !a.history && !a.quiet && !Muted(a.app);
        const uint64_t id = Merge(std::move(a));
        if (fresh && m_settings.popup && std::find(m_fresh.begin(), m_fresh.end(), id) == m_fresh.end())
            m_fresh.push_back(id);
    }
    if (m_fresh.size() > 20) // (nobody taking them: the desktop window)
        m_fresh.erase(m_fresh.begin(), m_fresh.end() - 20);
    // Mutes run out by themselves.
    const int64_t now = UnixNow();
    bool expired = false;
    for (auto it = m_settings.mutedUntil.begin(); it != m_settings.mutedUntil.end();)
        if (it->second <= now)
            it = m_settings.mutedUntil.erase(it), expired = true;
        else
            ++it;
    if (expired)
        Save();
    if (!in.empty() || stateChanged || expired) {
        ++m_version;
        return true;
    }
    return false;
}

// The picture a toast shows in place of its app's logo (Discord: the sender's avatar, a file it writes to %TEMP%
// and reuses for that sender). The listener API only gives the text, so it's read from Windows' own notification
// database: read-only (Windows' SQLite, winsqlite3), one row by the toast's id, nothing written. A local file only
// (not an app package's ms-appx: picture). Empty when there's none. 2026-12-09: "the newest %TEMP% file before the
// toast" only worked for a sender's first message.
static std::string ToastLogo(uint32_t id)
{
    static bool failedOnce = false;
    wchar_t local[MAX_PATH]{};
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH))
        return {};
    const std::u8string dbPath = (std::filesystem::path(local) / L"Microsoft" / L"Windows" / L"Notifications" / L"wpndatabase.db").u8string();
    sqlite3* db = nullptr;
    std::string payload;
    int rc = sqlite3_open_v2(reinterpret_cast<const char*>(dbPath.c_str()), &db, SQLITE_OPEN_READONLY, nullptr);
    if (rc == SQLITE_OK) {
        sqlite3_busy_timeout(db, 200);
        sqlite3_stmt* st = nullptr;
        rc = sqlite3_prepare_v2(db, "SELECT Payload FROM Notification WHERE Id = ?", -1, &st, nullptr);
        if (rc == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, id);
            rc = sqlite3_step(st);
            if (rc == SQLITE_ROW)
                payload.assign(static_cast<const char*>(sqlite3_column_blob(st, 0)), static_cast<size_t>(sqlite3_column_bytes(st, 0)));
            sqlite3_finalize(st);
        }
    }
    if (rc != SQLITE_ROW && rc != SQLITE_DONE && !failedOnce) {
        failedOnce = true;
        panel::Log("alerts: Windows: can't read the notification database (%d), so no avatars", rc);
    }
    if (db)
        sqlite3_close(db);
    const size_t logo = payload.find("appLogoOverride");
    if (logo == std::string::npos)
        return {};
    // The <image ...> element around it, and its src="..."
    const size_t open = payload.rfind('<', logo), close = payload.find('>', logo);
    if (open == std::string::npos || close == std::string::npos)
        return {};
    const std::string tag = payload.substr(open, close - open);
    const size_t s = tag.find("src=\"");
    if (s == std::string::npos)
        return {};
    std::string src = tag.substr(s + 5, tag.find('"', s + 5) - (s + 5));
    if (src.rfind("file:///", 0) == 0)
        src = src.substr(8);
    if (src.size() < 4 || src[1] != ':' || src.find("&amp;") != std::string::npos) // a plain local path only
        return {};
    std::error_code ec;
    const std::filesystem::path p = std::filesystem::path(text::Wide(src));
    if (!std::filesystem::is_regular_file(p, ec) || std::filesystem::file_size(p, ec) > 4u * 1024 * 1024)
        return {};
    return src;
}

// ---- Windows: the notification listener, polled once a second.
void Store::StartWindows()
{
    if (m_windows.joinable())
        return;
    SetState(Source::Windows, SourceState::Starting, "Starting");
    m_windowsRun = true;
    m_windows = std::thread([this] {
        using namespace winrt::Windows::UI::Notifications;
        using namespace winrt::Windows::UI::Notifications::Management;
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        try {
            UserNotificationListener listener = UserNotificationListener::Current();
            if (listener.GetAccessStatus() != UserNotificationListenerAccessStatus::Allowed &&
                listener.RequestAccessAsync().get() != UserNotificationListenerAccessStatus::Allowed) {
                SetState(Source::Windows, SourceState::Denied, "Turned off in Windows settings");
                panel::Log("alerts: Windows notification access is off");
                return;
            }
            SetState(Source::Windows, SourceState::Ok, "Allowed");
            std::set<uint32_t> seen;
            bool first = true;
            int failures = 0;
            while (m_windowsRun) {
                try {
                    std::set<uint32_t> now;
                    int added = 0, pictures = 0;
                    for (const UserNotification& n : listener.GetNotificationsAsync(NotificationKinds::Toast).get()) {
                        now.insert(n.Id());
                        if (seen.count(n.Id()))
                            continue;
                        Alert a;
                        a.source = Source::Windows;
                        a.history = first; // already there when we started: the list only
                        try {
                            a.app = Utf8(n.AppInfo().DisplayInfo().DisplayName());
                        } catch (...) {
                        }
                        if (a.app.empty())
                            a.app = "Windows";
                        if (auto binding = n.Notification().Visual().GetBinding(KnownNotificationBindings::ToastGeneric())) {
                            int i = 0;
                            for (const AdaptiveNotificationText& t : binding.GetTextElements()) {
                                const std::string s = Utf8(t.Text());
                                if (i++ == 0)
                                    a.title = s;
                                else if (!s.empty())
                                    a.body += (a.body.empty() ? "" : "\n") + s;
                            }
                        }
                        a.time = static_cast<int64_t>(winrt::clock::to_time_t(n.CreationTime()));
                        a.icon = ToastLogo(n.Id()); // (Discord: the sender's avatar)
                        pictures += !a.icon.empty();
                        a.key = "w\x1f" + a.app + "\x1f" + a.title + "\x1f" + a.body;
                        if (a.title.empty() && a.body.empty())
                            continue;
                        Post(std::move(a));
                        ++added;
                    }
                    if (first)
                        panel::Log("alerts: Windows: %d already in the notification center (%d with their own picture)", added, pictures);
                    seen.swap(now);
                    first = false;
                    failures = 0;
                    SetState(Source::Windows, SourceState::Ok, "Allowed");
                } catch (const winrt::hresult_error& e) {
                    if (++failures == 5) {
                        panel::Log("alerts: Windows: reading failed (0x%08X)", static_cast<unsigned>(e.code()));
                        SetState(Source::Windows, SourceState::Failed, "Can't read them right now");
                    }
                }
                for (int i = 0; i < 10 && m_windowsRun; ++i)
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        } catch (const winrt::hresult_error& e) {
            panel::Log("alerts: Windows listener unavailable (0x%08X)", static_cast<unsigned>(e.code()));
            SetState(Source::Windows, SourceState::Failed, "Not available on this PC");
        }
    });
}

void Store::StopWindows()
{
    m_windowsRun = false;
    if (m_windows.joinable())
        m_windows.join();
    SetState(Source::Windows, SourceState::Off, "Off");
}

// ---- Apps: XSOverlay's notification port. Never taken from a program already listening there.
void Store::StartApps()
{
    if (m_apps.joinable())
        return;
    SetState(Source::Apps, SourceState::Starting, "Starting");
    m_appsRun = true;
    m_apps = std::thread([this] {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            SetState(Source::Apps, SourceState::Failed, "Can't listen");
            return;
        }
        SOCKET s = INVALID_SOCKET;
        std::string lastOwner = "?";
        std::vector<char> buf(65536); // (messages can carry a base64 icon)
        while (m_appsRun) {
            if (s == INVALID_SOCKET) {
                // Someone has it (XSOverlay): leave it to them, look again in 10 s.
                const std::string owner = UdpPortOwner(kAppsPort);
                if (!owner.empty()) {
                    if (owner != lastOwner)
                        panel::Log("alerts: port %u is %s's", kAppsPort, owner.c_str());
                    lastOwner = owner;
                    SetState(Source::Apps, SourceState::Busy, "In use by " + owner);
                    for (int i = 0; i < 100 && m_appsRun; ++i)
                        std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    continue;
                }
                s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
                BOOL exclusive = TRUE;
                setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
                sockaddr_in addr{};
                addr.sin_family = AF_INET;
                addr.sin_port = htons(kAppsPort);
                inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr); // this PC only
                if (bind(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
                    closesocket(s);
                    s = INVALID_SOCKET;
                    SetState(Source::Apps, SourceState::Busy, "In use by another program");
                    for (int i = 0; i < 100 && m_appsRun; ++i)
                        std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    continue;
                }
                lastOwner = "";
                panel::Log("alerts: listening on 127.0.0.1:%u", kAppsPort);
                SetState(Source::Apps, SourceState::Ok, "Listening");
            }
            fd_set set;
            FD_ZERO(&set);
            FD_SET(s, &set);
            timeval tv{ 0, 300000 };
            if (select(0, &set, nullptr, nullptr, &tv) <= 0)
                continue;
            const int n = recv(s, buf.data(), static_cast<int>(buf.size()) - 1, 0);
            if (n <= 0)
                continue;
            const std::string json(buf.data(), static_cast<size_t>(n));
            if (net::JsonNumber(json, "messageType", 1) != 1) // 1: a notification (2 is media info)
                continue;
            Alert a;
            a.source = Source::Apps;
            a.title = StripTags(net::JsonString(json, "title"));
            a.body = StripTags(net::JsonString(json, "content"));
            a.app = net::JsonString(json, "sourceApp");
            if (a.app.empty())
                a.app = "An app";
            if (a.title.empty() && a.body.empty())
                continue;
            a.key = "a\x1f" + a.app + "\x1f" + a.title + "\x1f" + a.body;
            Post(std::move(a));
        }
        if (s != INVALID_SOCKET)
            closesocket(s);
        WSACleanup();
    });
}

void Store::StopApps()
{
    m_appsRun = false;
    if (m_apps.joinable())
        m_apps.join();
    SetState(Source::Apps, SourceState::Off, "Off");
}

void Store::Demo()
{
    const int64_t now = UnixNow();
    auto add = [&](Source s, const char* app, const char* title, const char* body, int64_t ago, bool read, int count = 1) {
        Alert a;
        a.source = s;
        a.app = app;
        a.title = title;
        a.body = body;
        a.time = now - ago;
        a.read = read;
        a.count = count;
        a.key = std::string(app) + title + body;
        Merge(std::move(a));
    };
    add(Source::Windows, "Windows Update", "Restart required", "Updates will be installed when you restart", 61 * 60, true);
    add(Source::Windows, "Discord", "Sprinki \xF0\x9F\x8C\xB8", "ok joining you \xF0\x9F\x98\x82\xF0\x9F\x94\xA5", 38 * 60, true); // (emoji: color glyphs)
    add(Source::Apps, "VRCX", "Lune is online", "in The Great Pug", 21 * 60, true);
    add(Source::Windows, "OBS Studio", "Replay saved", "Replay 2026-12-09 16-41-07.mp4", 12 * 60, false);
    add(Source::Apps, "VRCX", "Kestrel sent you an invite", "to Movie & Chill", 9 * 60, false);
    add(Source::Windows, "Discord", "Sprinki", "are you still in survive the night? we're about to start another round", 3 * 60, false, 3);
    if (const char* b = std::getenv("FVR_SHOT_ALERT_BODY")) // screenshots: the newest one says this (a picture link...)
        add(Source::Windows, "Discord", "Sprinki", b, 20, false);
    if (const char* icon = std::getenv("FVR_SHOT_ALERT_ICON")) // screenshots: Discord ones get this picture as the avatar
        for (Alert& a : m_list)
            if (a.app == "Discord")
                a.icon = icon;
    m_settings.mutedUntil["Slack"] = now + 37 * 60;
    SetState(Source::Windows, SourceState::Ok, "Allowed");
    SetState(Source::Apps, SourceState::Ok, "Listening");
    ++m_version;
}

} // namespace alerts
