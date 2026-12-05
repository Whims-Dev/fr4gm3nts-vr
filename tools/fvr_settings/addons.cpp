#include "addons.h"
#include "netutil.h"

#include <lua.hpp>

#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <ctime>
#include <fstream>
#include <sstream>
#include <utility>

namespace fs = std::filesystem;

namespace addons {

namespace {

Host* g_host = nullptr; // the one host; Lua callbacks reach it through here

double Now()
{
    using namespace std::chrono;
    return duration<double>(system_clock::now().time_since_epoch()).count();
}

fs::path KnownFolder(REFKNOWNFOLDERID id)
{
    PWSTR p = nullptr;
    fs::path out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)))
        out = p;
    CoTaskMemFree(p);
    return out;
}

int64_t FileTime(const fs::path& p)
{
    std::error_code ec;
    const auto t = fs::last_write_time(p, ec);
    return ec ? 0 : static_cast<int64_t>(t.time_since_epoch().count());
}

std::string ReadFile(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

Addon* Self(lua_State* L)
{
    return *static_cast<Addon**>(lua_getextraspace(L));
}

// A script that loops forever (or just takes too long) would freeze the panel and the
// wrist display: stop any single call after 250 ms.
void Watchdog(lua_State* L, lua_Debug*)
{
    const Addon* a = Self(L);
    if (a && a->callStart > 0 && Now() - a->callStart > 0.25)
        luaL_error(L, "took longer than 250 ms, stopped");
}

uint32_t ParseColor(lua_State* L, int idx)
{
    if (lua_type(L, idx) == LUA_TNUMBER)
        return static_cast<uint32_t>(lua_tointeger(L, idx)) & 0xFFFFFFu;
    if (lua_type(L, idx) == LUA_TSTRING) {
        const char* s = lua_tostring(L, idx);
        if (*s == '#')
            ++s;
        return static_cast<uint32_t>(std::strtoul(s, nullptr, 16)) & 0xFFFFFFu;
    }
    return 0;
}

// The line's "2026.11.28 21:49:41 Debug      -  message" header, if it has one.
bool ParseHeader(const std::string& line, double* time, std::string* level, std::string* message)
{
    if (line.size() < 22 || line[4] != '.' || line[7] != '.' || line[10] != ' ' || line[13] != ':' || line[16] != ':')
        return false;
    std::tm tm{};
    if (std::sscanf(line.c_str(), "%4d.%2d.%2d %2d:%2d:%2d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour, &tm.tm_min,
            &tm.tm_sec) != 6)
        return false;
    tm.tm_year -= 1900;
    tm.tm_mon -= 1;
    tm.tm_isdst = -1;
    const size_t dash = line.find(" -  ", 19);
    if (dash == std::string::npos)
        return false;
    *time = static_cast<double>(std::mktime(&tm));
    *level = line.substr(20, dash - 20);
    level->erase(level->find_last_not_of(' ') + 1);
    *message = line.substr(dash + 4);
    return true;
}

} // namespace

// The functions scripts call: fvr.* and hud.*
struct Api
{
    static int Time(lua_State* L)
    {
        lua_pushnumber(L, g_host->m_testClock > 0 ? g_host->m_testClock : Now());
        return 1;
    }
    static int LogFn(lua_State* L)
    {
        std::string s;
        for (int i = 1, n = lua_gettop(L); i <= n; ++i) {
            if (i > 1)
                s += ' ';
            s += luaL_tolstring(L, i, nullptr);
            lua_pop(L, 1);
        }
        g_host->Log("[" + Self(L)->fileName + "] " + s);
        return 0;
    }
    static int FormatDuration(lua_State* L)
    {
        const long long total = static_cast<long long>(std::max(0.0, luaL_checknumber(L, 1)));
        char b[32];
        if (total >= 3600)
            snprintf(b, sizeof(b), "%lld:%02lld:%02lld", total / 3600, total / 60 % 60, total % 60);
        else
            snprintf(b, sizeof(b), "%lld:%02lld", total / 60, total % 60);
        lua_pushstring(L, b);
        return 1;
    }
    static int World(lua_State* L)
    {
        lua_pushstring(L, g_host->m_world.c_str());
        return 1;
    }
    // Lines for hud.set / panel.show from the table at stack index `index`.
    static std::vector<HudLine> ReadLines(lua_State* L, int index, int maxLines)
    {
        luaL_checktype(L, index, LUA_TTABLE);
        std::vector<HudLine> lines;
        const lua_Integer n = luaL_len(L, index);
        for (lua_Integer i = 1; i <= n && i <= maxLines; ++i) {
            lua_geti(L, index, i);
            HudLine line;
            if (lua_type(L, -1) == LUA_TTABLE) {
                lua_getfield(L, -1, "text");
                line.text = luaL_tolstring(L, -1, nullptr);
                lua_pop(L, 2);
                lua_getfield(L, -1, "size");
                if (lua_isnumber(L, -1))
                    line.size = std::clamp(static_cast<float>(lua_tonumber(L, -1)), 0.5f, 3.0f);
                lua_pop(L, 1);
                lua_getfield(L, -1, "color");
                line.color = ParseColor(L, -1);
                lua_pop(L, 1);
                lua_getfield(L, -1, "style");
                if (lua_type(L, -1) == LUA_TSTRING) {
                    const std::string style = lua_tostring(L, -1);
                    if (style == "label" || style == "badge" || style == "chips" || style == "meter" || style == "button" || style == "item")
                        line.style = style;
                }
                lua_pop(L, 1);
                auto text = [&](const char* key, size_t limit) {
                    std::string s;
                    if (lua_getfield(L, -1, key) == LUA_TSTRING || lua_isnumber(L, -1))
                        s = lua_tostring(L, -1);
                    lua_pop(L, 1);
                    if (s.size() > limit)
                        s.resize(limit);
                    return s;
                };
                line.id = text("id", 64);       // style "button": what on_button(id) gets
                line.right = text("right", 40); // style "item": text at the right end
                line.icon = text("icon", 8);    // style "item": "+", "-", or a short symbol
                lua_getfield(L, -1, "chips");
                if (lua_type(L, -1) == LUA_TTABLE) {
                    const lua_Integer count = luaL_len(L, -1);
                    for (lua_Integer c = 1; c <= count && c <= 12; ++c) {
                        lua_geti(L, -1, c);
                        std::string chip = luaL_tolstring(L, -1, nullptr);
                        lua_pop(L, 2);
                        if (chip.size() > 60)
                            chip.resize(60);
                        line.chips.push_back(std::move(chip));
                    }
                }
                lua_pop(L, 1);
                auto number = [&](const char* key, float lo, float hi) {
                    lua_getfield(L, -1, key);
                    const float v = lua_isnumber(L, -1) ? std::clamp(static_cast<float>(lua_tonumber(L, -1)), lo, hi) : 0.0f;
                    lua_pop(L, 1);
                    return v;
                };
                line.max = number("max", 0, 30);
                line.value = number("value", 0, 30);
                line.change = number("change", -30, 30);
            } else {
                line.text = luaL_tolstring(L, -1, nullptr);
                lua_pop(L, 1);
            }
            lua_pop(L, 1);
            if (line.text.size() > 200)
                line.text.resize(200);
            lines.push_back(std::move(line));
        }
        return lines;
    }
    static int HudSet(lua_State* L)
    {
        std::vector<HudLine> lines = ReadLines(L, 1, 12);
        Addon* a = Self(L);
        if (lines != a->hud) {
            a->hud = std::move(lines);
            ++g_host->m_hudVersion;
        }
        return 0;
    }
    // panel.show(title, lines [, id]): one of this add-on's panels (a card above the watch,
    // which can be popped out into the room). Opens it if closed; call again to update it.
    // An add-on can have several open at once under different ids; when all of the watch's
    // slots are taken, the oldest panel closes.
    static std::string PanelId(lua_State* L, int index)
    {
        std::string id = lua_type(L, index) == LUA_TSTRING ? lua_tostring(L, index) : "";
        if (id.size() > 32)
            id.resize(32);
        return id;
    }
    static Panel* FindPanel(Addon* a, const std::string& id)
    {
        for (Panel& p : a->panels)
            if (p.id == id)
                return &p;
        return nullptr;
    }
    static int PanelShow(lua_State* L)
    {
        std::string title = luaL_checkstring(L, 1);
        if (title.size() > 60)
            title.resize(60);
        std::vector<HudLine> lines = ReadLines(L, 2, 60);
        const std::string id = PanelId(L, 3);
        Addon* a = Self(L);
        Host& h = *g_host;
        Panel* p = FindPanel(a, id);
        const bool opened = !p;
        if (!p) {
            // A free slot, or the oldest panel's.
            int slot = -1;
            for (int s = 0; s < Host::kPanelSlots && slot < 0; ++s)
                if (!h.PanelAt(s).panel)
                    slot = s;
            if (slot < 0) {
                Panel* oldest = nullptr;
                Addon* owner = nullptr;
                for (int s = 0; s < Host::kPanelSlots; ++s) {
                    const Host::SlotPanel sp = h.PanelAt(s);
                    if (sp.panel && (!oldest || sp.panel->openedAt < oldest->openedAt))
                        oldest = sp.panel, owner = sp.addon;
                }
                slot = oldest->slot;
                h.m_evicted.push_back({ owner, oldest->id });
                owner->panels.erase(owner->panels.begin() + (oldest - owner->panels.data()));
            }
            a->panels.push_back({ id, "", {}, slot, ++h.m_panelCounter });
            p = &a->panels.back();
        }
        if (opened || title != p->title || lines != p->lines) {
            p->title = std::move(title);
            p->lines = std::move(lines);
            ++h.m_hudVersion;
        }
        return 0;
    }
    static int PanelHide(lua_State* L)
    {
        Addon* a = Self(L);
        if (Panel* p = FindPanel(a, PanelId(L, 1))) {
            a->panels.erase(a->panels.begin() + (p - a->panels.data()));
            ++g_host->m_hudVersion;
        }
        return 0;
    }
    static int PanelIsOpen(lua_State* L)
    {
        lua_pushboolean(L, FindPanel(Self(L), PanelId(L, 1)) != nullptr);
        return 1;
    }
    // watch.buttons(list): round buttons next to the watch's performance button, replacing this
    // add-on's earlier ones. { id, icon, color, dim, active, enabled }; up to 3 across all add-ons.
    static int WatchButtons(lua_State* L)
    {
        luaL_checktype(L, 1, LUA_TTABLE);
        std::vector<WatchButton> list;
        const lua_Integer n = luaL_len(L, 1);
        for (lua_Integer i = 1; i <= n && i <= 3; ++i) {
            lua_geti(L, 1, i);
            if (lua_type(L, -1) == LUA_TTABLE) {
                WatchButton b;
                auto text = [&](const char* key, size_t limit) {
                    std::string s;
                    if (lua_getfield(L, -1, key) == LUA_TSTRING || lua_isnumber(L, -1))
                        s = lua_tostring(L, -1);
                    lua_pop(L, 1);
                    if (s.size() > limit)
                        s.resize(limit);
                    return s;
                };
                auto flag = [&](const char* key, bool fallback) {
                    const int t = lua_getfield(L, -1, key);
                    const bool v = t == LUA_TNIL ? fallback : lua_toboolean(L, -1) != 0;
                    lua_pop(L, 1);
                    return v;
                };
                b.id = text("id", 64);
                b.icon = text("icon", 12);
                lua_getfield(L, -1, "color");
                b.color = ParseColor(L, -1);
                lua_pop(L, 1);
                b.dim = flag("dim", false);
                b.active = flag("active", false);
                b.enabled = flag("enabled", true);
                list.push_back(std::move(b));
            }
            lua_pop(L, 1);
        }
        Addon* a = Self(L);
        if (list != a->buttons) {
            a->buttons = std::move(list);
            ++g_host->m_hudVersion;
        }
        return 0;
    }
    // fvr.process_running("SlimeVR.exe"): is a program with this exe name running? (Read-only.)
    static int ProcessRunning(lua_State* L)
    {
        std::string want = luaL_checkstring(L, 1);
        for (char& c : want)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        Host& h = *g_host;
        const uint64_t now = GetTickCount64();
        if (h.m_processesAt == 0 || now - h.m_processesAt > 2000) {
            h.m_processesAt = now;
            h.m_processes.clear();
            if (HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0); snap != INVALID_HANDLE_VALUE) {
                PROCESSENTRY32W e{ sizeof(e) };
                for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e)) {
                    std::string name;
                    for (const wchar_t* w = e.szExeFile; *w; ++w)
                        name += *w < 128 ? static_cast<char>(std::tolower(*w)) : '?';
                    h.m_processes.push_back(std::move(name));
                }
                CloseHandle(snap);
            }
        }
        lua_pushboolean(L, std::find(h.m_processes.begin(), h.m_processes.end(), want) != h.m_processes.end());
        return 1;
    }
    // fvr.launch_steam(appid): starts one of the user's Steam games / apps (steam://rungameid/N).
    // The only way an add-on can start anything; at most once every 3 seconds.
    static int LaunchSteam(lua_State* L)
    {
        const lua_Integer id = luaL_checkinteger(L, 1);
        Host& h = *g_host;
        const uint64_t now = GetTickCount64();
        if (id <= 0 || id > 2000000000 || fvr_replaying(L) || g_host->m_testClock > 0 || (h.m_lastLaunch && now - h.m_lastLaunch < 3000)) {
            lua_pushboolean(L, 0);
            return 1;
        }
        h.m_lastLaunch = now;
        h.Log("[" + Self(L)->fileName + "] starting Steam app " + std::to_string(id));
        const std::wstring url = L"steam://rungameid/" + std::to_wstring(id);
        lua_pushboolean(L, reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32);
        return 1;
    }
    static bool fvr_replaying(lua_State* L)
    {
        lua_getglobal(L, "fvr");
        lua_getfield(L, -1, "replaying");
        const bool r = lua_toboolean(L, -1) != 0;
        lua_pop(L, 2);
        return r;
    }
    static int HudClear(lua_State* L)
    {
        Addon* a = Self(L);
        if (!a->hud.empty()) {
            a->hud.clear();
            ++g_host->m_hudVersion;
        }
        return 0;
    }
};

Host::Host()
{
    g_host = this;
}

Host::~Host()
{
    for (auto& a : m_addons)
        Unload(*a);
    g_host = nullptr;
}

// Which file contents we installed (".addon-hashes": "name sha256" per line). An add-on whose current
// contents still match what we installed is untouched by the user, so a newer bundled copy may replace it.
static std::vector<std::pair<std::string, std::string>> ReadHashes(const fs::path& folder)
{
    std::vector<std::pair<std::string, std::string>> out;
    std::istringstream in(ReadFile(folder / ".addon-hashes"));
    for (std::string line; std::getline(in, line);) {
        line.erase(line.find_last_not_of("\r ") + 1);
        const size_t sp = line.find(' ');
        if (sp != std::string::npos && sp > 0)
            out.emplace_back(line.substr(0, sp), line.substr(sp + 1));
    }
    return out;
}

static void WriteHashes(const fs::path& folder, const std::vector<std::pair<std::string, std::string>>& h)
{
    std::ofstream out(folder / ".addon-hashes", std::ios::binary | std::ios::trunc);
    for (const auto& e : h)
        out << e.first << ' ' << e.second << "\n";
}

void RecordInstalledHash(const fs::path& folder, const std::string& file, const std::string& sha256)
{
    auto h = ReadHashes(folder);
    auto it = std::find_if(h.begin(), h.end(), [&](const auto& e) { return e.first == file; });
    if (it != h.end())
        it->second = sha256;
    else
        h.emplace_back(file, sha256);
    WriteHashes(folder, h);
}

void Host::Start(const fs::path& bundled)
{
    m_folder = KnownFolder(FOLDERID_Documents) / "FragmentsVR" / "Add-ons";
    {
        // Testing: FVR_ADDONS_DIR=<folder> uses that folder instead of the real one.
        wchar_t over[1024]{};
        if (const DWORD n = GetEnvironmentVariableW(L"FVR_ADDONS_DIR", over, 1024); n > 0 && n < 1024)
            m_folder = over;
    }
    std::error_code ec;
    fs::create_directories(m_folder, ec);

    // Install the bundled examples once each: never over a file the user changed, and
    // never again after they delete one.
    const fs::path marker = m_folder / ".installed-examples";
    std::string installed = ReadFile(marker);
    bool markerChanged = false;
    for (const auto& e : fs::directory_iterator(bundled, ec)) {
        const std::string name = e.path().filename().string();
        if (name != "README.md") // add-ons come from the store; only the guide for writing your own goes here
            continue;
        if (installed.find(name + "\n") != std::string::npos)
            continue;
        if (!fs::exists(m_folder / name)) {
            fs::copy_file(e.path(), m_folder / name, ec);
            std::string h;
            if (!ec && net::Sha256File(m_folder / name, h))
                RecordInstalledHash(m_folder, name, h);
        }
        installed += name + "\n";
        markerChanged = true;
        Log("add-ons: installed example " + name);
    }
    if (markerChanged)
        std::ofstream(marker, std::ios::binary) << installed;

    // Newer bundled copies (an app update) replace the installed ones, but only for files the user
    // hasn't touched: contents still exactly what we installed. An edited file is never overwritten
    // (the store's Update button is the way to take a newer one, and it keeps a .bak).
    {
        auto hashes = ReadHashes(m_folder);
        bool hashesChanged = false;
        auto find = [&](const std::string& n) { return std::find_if(hashes.begin(), hashes.end(), [&](const auto& e) { return e.first == n; }); };
        for (const auto& e : fs::directory_iterator(bundled, ec)) {
            const std::string name = e.path().filename().string();
            if (e.path().extension() != ".lua" && name != "README.md")
                continue;
            const fs::path mine = m_folder / name;
            std::string bundledHash, userHash;
            if (!fs::exists(mine, ec) || !net::Sha256File(e.path(), bundledHash) || !net::Sha256File(mine, userHash))
                continue; // the user deleted it, or unreadable: leave it
            auto it = find(name);
            if (userHash == bundledHash) {
                if (it == hashes.end()) {
                    hashes.emplace_back(name, bundledHash);
                    hashesChanged = true;
                } else if (it->second != bundledHash) {
                    it->second = bundledHash;
                    hashesChanged = true;
                }
            } else if (it != hashes.end() && it->second == userHash) {
                fs::copy_file(e.path(), mine, fs::copy_options::overwrite_existing, ec);
                if (!ec) {
                    it->second = bundledHash;
                    hashesChanged = true;
                    Log("add-ons: updated " + name + " to the bundled version");
                }
            }
        }
        if (hashesChanged)
            WriteHashes(m_folder, hashes);
    }

    std::istringstream disabled(ReadFile(m_folder / "disabled.txt"));
    for (std::string line; std::getline(disabled, line);) {
        line.erase(line.find_last_not_of("\r ") + 1);
        if (!line.empty())
            m_disabled.push_back(line);
    }

    // Start reading VRChat's current log at its end; each add-on gets what's already in
    // it replayed when it loads (so a round already in progress is picked up).
    m_logDir = KnownFolder(FOLDERID_LocalAppDataLow) / "VRChat" / "VRChat";
    ReadLog();
    Scan();
}

void Host::Scan()
{
    m_lastScan = Now();
    std::error_code ec;
    std::vector<fs::path> files;
    for (const auto& e : fs::directory_iterator(m_folder, ec))
        if (e.path().extension() == ".lua")
            files.push_back(e.path());
    std::sort(files.begin(), files.end());

    // Gone: unload.
    for (auto it = m_addons.begin(); it != m_addons.end();) {
        if (std::find(files.begin(), files.end(), (*it)->file) == files.end()) {
            Unload(**it);
            it = m_addons.erase(it);
            ++m_hudVersion;
        } else {
            ++it;
        }
    }
    // New or changed: (re)load.
    for (const fs::path& f : files) {
        auto it = std::find_if(m_addons.begin(), m_addons.end(), [&](const auto& a) { return a->file == f; });
        if (it == m_addons.end()) {
            auto a = std::make_unique<Addon>();
            a->file = f;
            a->fileName = f.filename().string();
            a->name = f.stem().string();
            a->enabled = std::find(m_disabled.begin(), m_disabled.end(), a->fileName) == m_disabled.end();
            a->modified = FileTime(f);
            if (a->enabled)
                Load(*a);
            m_addons.push_back(std::move(a));
        } else if (FileTime(f) != (*it)->modified) {
            (*it)->modified = FileTime(f);
            if ((*it)->enabled) {
                Log("add-ons: " + (*it)->fileName + " changed, reloading");
                Unload(**it);
                Load(**it);
            }
        }
    }
    std::sort(m_addons.begin(), m_addons.end(), [](const auto& a, const auto& b) { return a->fileName < b->fileName; });
}

void Host::Load(Addon& a)
{
    a.error.clear();
    const std::string code = ReadFile(a.file);
    lua_State* L = luaL_newstate();
    if (!L) {
        a.error = "out of memory";
        return;
    }
    a.L = L;
    *static_cast<Addon**>(lua_getextraspace(L)) = &a;

    // Sandbox: the language and its pure libraries only. No files, programs, network or
    // loading other code; os is cut down to its clock and date functions.
    const luaL_Reg libs[] = { { LUA_GNAME, luaopen_base }, { LUA_TABLIBNAME, luaopen_table },
        { LUA_STRLIBNAME, luaopen_string }, { LUA_MATHLIBNAME, luaopen_math }, { LUA_UTF8LIBNAME, luaopen_utf8 },
        { LUA_COLIBNAME, luaopen_coroutine } };
    for (const luaL_Reg& lib : libs) {
        luaL_requiref(L, lib.name, lib.func, 1);
        lua_pop(L, 1);
    }
    for (const char* unsafe : { "dofile", "loadfile", "load" }) {
        lua_pushnil(L);
        lua_setglobal(L, unsafe);
    }
    luaL_requiref(L, "os_full", luaopen_os, 0);
    lua_newtable(L);
    for (const char* keep : { "time", "clock", "date", "difftime" }) {
        lua_getfield(L, -2, keep);
        lua_setfield(L, -2, keep);
    }
    lua_setglobal(L, "os");
    lua_pop(L, 1);

    const luaL_Reg fvr[] = { { "time", Api::Time }, { "log", Api::LogFn }, { "format_duration", Api::FormatDuration },
        { "world", Api::World }, { "process_running", Api::ProcessRunning }, { "launch_steam", Api::LaunchSteam },
        { nullptr, nullptr } };
    luaL_newlib(L, fvr);
    lua_pushboolean(L, 0);
    lua_setfield(L, -2, "replaying");
    lua_setglobal(L, "fvr");
    const luaL_Reg hud[] = { { "set", Api::HudSet }, { "clear", Api::HudClear }, { nullptr, nullptr } };
    luaL_newlib(L, hud);
    lua_setglobal(L, "hud");
    const luaL_Reg panel[] = { { "show", Api::PanelShow }, { "hide", Api::PanelHide }, { "is_open", Api::PanelIsOpen }, { nullptr, nullptr } };
    luaL_newlib(L, panel);
    lua_setglobal(L, "panel");
    const luaL_Reg watch[] = { { "buttons", Api::WatchButtons }, { nullptr, nullptr } };
    luaL_newlib(L, watch);
    lua_setglobal(L, "watch");

    lua_sethook(L, Watchdog, LUA_MASKCOUNT, 10000);

    // Text only: precompiled Lua bytecode can crash the interpreter.
    if (luaL_loadbufferx(L, code.data(), code.size(), ("@" + a.fileName).c_str(), "t") != LUA_OK) {
        a.error = lua_tostring(L, -1);
        Log("add-ons: " + a.error);
        Unload(a);
        return;
    }
    if (!Call(a, "loading", 0))
        return;

    if (lua_getglobal(L, "addon") == LUA_TTABLE) {
        auto field = [&](const char* key, std::string* out) {
            if (lua_getfield(L, -1, key) == LUA_TSTRING)
                *out = lua_tostring(L, -1);
            lua_pop(L, 1);
        };
        field("name", &a.name);
        field("description", &a.description);
        field("version", &a.version);
    }
    lua_pop(L, 1);

    if (lua_getglobal(L, "on_load") == LUA_TFUNCTION) {
        if (!Call(a, "on_load", 0))
            return;
    } else {
        lua_pop(L, 1);
    }
    ReplayTo(a);
    Log("add-ons: loaded " + a.fileName + (a.error.empty() ? "" : " (" + a.error + ")"));
}

void Host::Unload(Addon& a)
{
    if (a.L) {
        lua_close(a.L);
        a.L = nullptr;
    }
    if (!a.hud.empty() || !a.panels.empty() || !a.buttons.empty()) {
        a.hud.clear();
        a.buttons.clear();
        a.panels.clear();
        ++m_hudVersion;
    }
}

// The user pressed one of the add-on's buttons (style "button") on the wrist.
void Host::PressButton(Addon& a, const std::string& id)
{
    if (!a.L || !a.enabled)
        return;
    if (lua_getglobal(a.L, "on_button") == LUA_TFUNCTION) {
        lua_pushlstring(a.L, id.data(), id.size());
        Call(a, "on_button", 1);
    } else {
        lua_pop(a.L, 1);
    }
}

// The user closed one of the add-on's panels (its x button): it's told, so it can stop updating it.
void Host::ClosePanel(Addon& a, const std::string& panelId)
{
    const std::string id = panelId; // (a copy: the panel owning it is about to go)
    for (auto it = a.panels.begin(); it != a.panels.end(); ++it)
        if (it->id == id) {
            a.panels.erase(it);
            ++m_hudVersion;
            break;
        }
    if (!a.L || !a.enabled)
        return;
    if (lua_getglobal(a.L, "on_panel_closed") == LUA_TFUNCTION) {
        lua_pushlstring(a.L, id.data(), id.size());
        Call(a, "on_panel_closed", 1);
    } else {
        lua_pop(a.L, 1);
    }
}

Host::SlotPanel Host::PanelAt(int slot)
{
    for (auto& a : m_addons)
        if (a->enabled)
            for (Panel& p : a->panels)
                if (p.slot == slot)
                    return { a.get(), &p };
    return {};
}

// Runs the function and its `args` arguments sitting on top of the stack. On an error
// the add-on is paused (unloaded) with the message shown on its card until it reloads.
bool Host::Call(Addon& a, const char* what, int args)
{
    a.callStart = Now();
    const int r = lua_pcall(a.L, args, 0, 0);
    a.callStart = 0;
    if (r == LUA_OK)
        return true;
    const char* msg = lua_tostring(a.L, -1);
    a.error = std::string(msg ? msg : "error") + " (in " + what + ")";
    Log("add-ons: " + a.fileName + ": " + a.error);
    Unload(a);
    return false;
}

void Host::Deliver(Addon& a, const LogLine& line)
{
    if (!a.L)
        return;
    static const char kRoom[] = "[Behaviour] Entering Room: ";
    if (line.message.compare(0, sizeof(kRoom) - 1, kRoom) == 0) {
        if (lua_getglobal(a.L, "on_world") == LUA_TFUNCTION) {
            lua_pushstring(a.L, line.message.c_str() + sizeof(kRoom) - 1);
            lua_pushnumber(a.L, line.time);
            if (!Call(a, "on_world", 2))
                return;
        } else {
            lua_pop(a.L, 1);
        }
    }
    if (lua_getglobal(a.L, "on_vrchat_log") == LUA_TFUNCTION) {
        lua_pushlstring(a.L, line.message.data(), line.message.size());
        lua_pushnumber(a.L, line.time);
        lua_pushlstring(a.L, line.level.data(), line.level.size());
        Call(a, "on_vrchat_log", 3);
    } else {
        lua_pop(a.L, 1);
    }
}

// Everything already in the current VRChat log, so an add-on loaded mid-session knows
// what happened before (fvr.replaying is true meanwhile).
void Host::ReplayTo(Addon& a)
{
    if (!a.L || m_logFile.empty())
        return;
    std::string text = ReadFile(m_logFile);
    text.resize(std::min<size_t>(text.size(), m_logOffset));
    const size_t lastNewline = text.rfind('\n');
    text.resize(lastNewline == std::string::npos ? 0 : lastNewline + 1);
    LogLine last;
    const auto lines = ParseLines(text, &last, nullptr);
    lua_getglobal(a.L, "fvr");
    lua_pushboolean(a.L, 1);
    lua_setfield(a.L, -2, "replaying");
    lua_pop(a.L, 1);
    for (const LogLine& line : lines) {
        if (!a.L)
            return; // an error stopped it
        Deliver(a, line);
    }
    if (a.L) {
        lua_getglobal(a.L, "fvr");
        lua_pushboolean(a.L, 0);
        lua_setfield(a.L, -2, "replaying");
        lua_pop(a.L, 1);
    }
}

std::vector<Host::LogLine> Host::ParseLines(const std::string& text, LogLine* last, std::string* partial)
{
    std::vector<LogLine> out;
    size_t start = 0;
    while (start < text.size()) {
        const size_t nl = text.find('\n', start);
        if (nl == std::string::npos) {
            if (partial)
                *partial = text.substr(start);
            break;
        }
        std::string line = text.substr(start, nl - start);
        start = nl + 1;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty())
            continue;
        LogLine l;
        if (ParseHeader(line, &l.time, &l.level, &l.message)) {
            *last = l;
        } else {
            l.time = last->time; // a continuation of a multi-line entry
            l.message = std::move(line);
        }
        out.push_back(std::move(l));
    }
    return out;
}

void Host::ReadLog()
{
    m_lastLogPoll = Now();
    std::error_code ec;
    fs::path newest;
    fs::file_time_type newestTime{};
    for (const auto& e : fs::directory_iterator(m_logDir, ec)) {
        const std::string name = e.path().filename().string();
        if (name.rfind("output_log_", 0) != 0 || e.path().extension() != ".txt")
            continue;
        const auto t = e.last_write_time(ec);
        if (newest.empty() || t > newestTime) {
            newest = e.path();
            newestTime = t;
        }
    }
    if (newest.empty())
        return;
    const uint64_t size = fs::file_size(newest, ec);
    if (ec)
        return;
    if (newest != m_logFile) {
        const bool first = m_logFile.empty();
        m_logFile = newest;
        m_logName = newest.filename().string();
        m_partial.clear();
        // At startup, skip what's already there (replayed per add-on instead); a log that
        // appears later is a new VRChat session: read it from the start.
        m_logOffset = first ? size : 0;
        if (first) {
            LogLine last;
            for (const LogLine& l : ParseLines(ReadFile(m_logFile).substr(0, size), &last, nullptr)) {
                if (l.message.rfind("[Behaviour] Entering Room: ", 0) == 0)
                    m_world = l.message.substr(27);
                if (m_lineListener)
                    m_lineListener(l.message, l.time);
            }
        }
        Log("add-ons: reading VRChat log " + m_logName);
    }
    if (size < m_logOffset)
        m_logOffset = 0; // replaced
    if (size == m_logOffset)
        return;

    std::ifstream f(m_logFile, std::ios::binary);
    f.seekg(static_cast<std::streamoff>(m_logOffset));
    std::string chunk(static_cast<size_t>(size - m_logOffset), '\0');
    f.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
    chunk.resize(static_cast<size_t>(f.gcount()));
    m_logOffset += chunk.size();

    std::string text = m_partial + chunk;
    m_partial.clear();
    for (const LogLine& line : ParseLines(text, &m_last, &m_partial)) {
        if (line.message.rfind("[Behaviour] Entering Room: ", 0) == 0)
            m_world = line.message.substr(27);
        if (m_lineListener)
            m_lineListener(line.message, line.time);
        for (auto& a : m_addons)
            if (a->enabled)
                Deliver(*a, line);
    }
}

void Host::Update()
{
    if (m_demo)
        return; // fake add-ons for screenshots: nothing to scan or run
    const double now = Now();
    if (now - m_lastScan > 1.0)
        Scan(); // new, changed or removed files
    if (now - m_lastLogPoll > 0.25)
        ReadLog();
    for (auto& [addon, id] : std::exchange(m_evicted, {})) // panels a newer one pushed out
        for (auto& a : m_addons) {
            if (a.get() != addon || !a->L || !a->enabled)
                continue;
            if (lua_getglobal(a->L, "on_panel_closed") == LUA_TFUNCTION) {
                lua_pushlstring(a->L, id.data(), id.size());
                Call(*a, "on_panel_closed", 1);
            } else {
                lua_pop(a->L, 1);
            }
        }
    if (now - m_lastTick >= 0.1) {
        const double dt = m_lastTick > 0 ? std::min(now - m_lastTick, 1.0) : 0.1;
        m_lastTick = now;
        for (auto& a : m_addons) {
            if (!a->enabled || !a->L)
                continue;
            if (lua_getglobal(a->L, "on_update") == LUA_TFUNCTION) {
                lua_pushnumber(a->L, dt);
                Call(*a, "on_update", 1);
            } else {
                lua_pop(a->L, 1);
            }
        }
    }
}

void Host::SetEnabled(Addon& a, bool enabled)
{
    if (a.enabled == enabled)
        return;
    a.enabled = enabled;
    m_disabled.erase(std::remove(m_disabled.begin(), m_disabled.end(), a.fileName), m_disabled.end());
    if (!enabled)
        m_disabled.push_back(a.fileName);
    SaveDisabled();
    if (enabled)
        Load(a);
    else
        Unload(a);
    ++m_hudVersion;
}

void Host::ReloadAll()
{
    for (auto& a : m_addons) {
        Unload(*a);
        a->modified = FileTime(a->file);
        if (a->enabled)
            Load(*a);
    }
    Scan();
}

void Host::SaveDisabled()
{
    std::ofstream f(m_folder / "disabled.txt", std::ios::binary);
    f << "# Add-ons turned off in the FragmentsVR panel, one file name per line.\n";
    for (const std::string& d : m_disabled)
        f << d << "\n";
}

bool Host::HasHud() const
{
    for (const auto& a : m_addons)
        if (a->enabled && !a->hud.empty())
            return true;
    return false;
}

void Host::TestRun(const fs::path& folder, const fs::path& vrchatLog, double until)
{
    m_folder = folder;
    m_demo = true; // no live log reading
    LogLine last;
    const auto lines = ParseLines(ReadFile(vrchatLog), &last, nullptr);
    if (lines.empty()) {
        Log("no lines in " + vrchatLog.string());
        return;
    }
    m_testClock = lines.front().time;
    Scan();
    for (const auto& a : m_addons)
        Log("loaded " + a->fileName + (a->error.empty() ? "" : ": " + a->error));
    auto report = [&](double t) {
        static uint64_t shown = 0;
        if (shown == m_hudVersion)
            return;
        shown = m_hudVersion;
        char stamp[32];
        const time_t tt = static_cast<time_t>(t);
        std::strftime(stamp, sizeof(stamp), "%H:%M:%S", std::localtime(&tt));
        std::string s = std::string(stamp) + "  wrist:";
        for (const auto& a : m_addons)
            for (const HudLine& l : a->hud)
                s += " | " + l.text;
        Log(s);
    };
    double nextTick = m_testClock;
    auto tick = [&](double t) {
        m_testClock = t;
        for (auto& a : m_addons) {
            if (a->L && lua_getglobal(a->L, "on_update") == LUA_TFUNCTION) {
                lua_pushnumber(a->L, 10.0);
                Call(*a, "on_update", 1);
            } else if (a->L) {
                lua_pop(a->L, 1);
            }
        }
        report(t);
    };
    for (const LogLine& line : lines) {
        if (until > 0 && line.time > until)
            break;
        // Ticks in between, as if time passed (every 10 s, enough to see timers move).
        while (nextTick + 10 <= line.time) {
            nextTick += 10;
            tick(nextTick);
        }
        m_testClock = std::max(m_testClock, line.time);
        if (line.message.rfind("[Behaviour] Entering Room: ", 0) == 0)
            m_world = line.message.substr(27);
        if (m_lineListener)
            m_lineListener(line.message, line.time);
        for (auto& a : m_addons)
            if (a->enabled)
                Deliver(*a, line);
        report(line.time);
    }
    if (until > 0)
        tick(until); // the wrist exactly as it was then (fvr.time() stays there)
    for (const auto& a : m_addons)
        if (!a->error.empty())
            Log(a->fileName + " stopped: " + a->error);
}

void Host::FillDemo()
{
    m_demo = true;
    m_folder = "C:\\Users\\you\\Documents\\FragmentsVR\\Add-ons";
    m_logName = "output_log_2026-11-28_21-48-20.txt";
    auto a = std::make_unique<Addon>();
    a->fileName = "slashco.lua";
    a->name = "SlashCo";
    a->description = "Round timer and the round's special items, on your wrist. The final time stays up for a minute after a round ends.";
    a->version = "1.4";
    HudLine items{ "", 0.7f, 0xF5BE4F, "chips" };
    items.chips = { "The Rock", "The Baby \xC3\x97" "2", "Deathward", "Airport Jungle Juice" };
    HudLine health{ "Health 8", 0.8f, 0x6BE38A, "meter" };
    health.value = 8;
    health.max = 10;
    a->hud = { { "SlashCo round", 0.75f, 0, "label" }, { "7:42", 2.6f, 0 }, health, items };
    m_addons.push_back(std::move(a));
    auto b = std::make_unique<Addon>();
    b->fileName = "my_test.lua";
    b->name = "my_test";
    b->error = "my_test.lua:12: attempt to call a nil value (global 'hud_set') (in on_vrchat_log)";
    m_addons.push_back(std::move(b));
    auto c = std::make_unique<Addon>();
    c->fileName = "world_clock.lua";
    c->name = "World clock";
    c->description = "How long you've been in the current world.";
    c->enabled = false;
    m_addons.push_back(std::move(c));
    ++m_hudVersion;
}

} // namespace addons
