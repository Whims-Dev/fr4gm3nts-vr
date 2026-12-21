#include "addons.h"
#include "netutil.h"
#include "stems.h"
#include "appvolume.h"
#include "osc_copy.h"
#include "updater.h"
#include "text.h"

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

// A file name as text. The way it always was (the ANSI code page: names saved in settings and the disabled list
// still match), but a name that code page can't spell (an emoji) comes as UTF-8 instead of throwing.
std::string PathText(const fs::path& p)
{
    try {
        return p.string();
    } catch (const std::system_error&) {
        return text::Utf8(p.wstring());
    }
}

// A global, read without running any metamethod. The host reads add-ons' globals outside a protected call, where
// an error ends the whole panel: an add-on's own __index on _G (the "strict mode" idiom) would throw there.
int RawGlobal(lua_State* L, const char* name)
{
    lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_GLOBALS);
    lua_pushstring(L, name);
    const int type = lua_rawget(L, -2);
    lua_remove(L, -2);
    return type;
}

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
        constexpr int kLogLines = 30;
        Addon* a = Self(L);
        const uint64_t now = GetTickCount64();
        if (now - a->logWindowAt >= 10000) {
            if (a->logLines > kLogLines)
                g_host->Log("[" + a->fileName + "] (" + std::to_string(a->logLines - kLogLines) + " more lines left out)");
            a->logWindowAt = now;
            a->logLines = 0;
        }
        if (++a->logLines > kLogLines && !fvr_replaying(L)) // (a test replay prints everything)
            return 0;
        std::string s;
        for (int i = 1, n = lua_gettop(L); i <= n; ++i) {
            if (i > 1)
                s += ' ';
            s += luaL_tolstring(L, i, nullptr);
            lua_pop(L, 1);
        }
        g_host->Log("[" + a->fileName + "] " + s);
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
    // ---- the plugin setup: log sources and events (addons/README.md, "Add-ons that talk to each other")
    static bool NameOk(const std::string& n)
    {
        if (n.empty() || n.size() > 32)
            return false;
        for (char ch : n)
            if (!(std::islower(static_cast<unsigned char>(ch)) || std::isdigit(static_cast<unsigned char>(ch)) || ch == '_'))
                return false;
        return true;
    }
    static bool TopicOk(const std::string& t, std::string* ns)
    {
        const size_t dot = t.find('.');
        if (t.size() > 64 || dot == std::string::npos || dot == 0 || dot + 1 >= t.size())
            return false;
        for (char ch : t)
            if (!(std::islower(static_cast<unsigned char>(ch)) || std::isdigit(static_cast<unsigned char>(ch)) || ch == '_' || ch == '.'))
                return false;
        if (ns)
            *ns = t.substr(0, dot);
        return true;
    }
    static bool WildMatch(const std::string& pat, const std::string& name)
    {
        // '*' matches anything, everything else must match exactly.
        size_t p = 0, n = 0, star = std::string::npos, mark = 0;
        while (n < name.size()) {
            if (p < pat.size() && pat[p] == '*') {
                star = p++;
                mark = n;
            } else if (p < pat.size() && pat[p] == name[n]) {
                ++p;
                ++n;
            } else if (star != std::string::npos) {
                p = star + 1;
                n = ++mark;
            } else {
                return false;
            }
        }
        while (p < pat.size() && pat[p] == '*')
            ++p;
        return p == pat.size();
    }
    // logs.follow{ id = "vrchat", label = "VRChat", root = "locallow", dir = "VRChat/VRChat", pattern = "output_log_*.txt" }
    // Follows the newest file in that folder matching the pattern. Read-only, text logs only.
    // Every line goes to this add-on's on_log_line(id, line); the file's current contents first, with fvr.replaying set.
    static int LogsFollow(lua_State* L)
    {
        luaL_checktype(L, 1, LUA_TTABLE);
        auto str = [&](const char* key, size_t limit) {
            std::string s;
            if (lua_getfield(L, 1, key) == LUA_TSTRING)
                s = lua_tostring(L, -1);
            lua_pop(L, 1);
            if (s.size() > limit)
                s.resize(limit + 1); // too long: fails the checks below
            return s;
        };
        LogSource src;
        src.id = str("id", 32);
        src.label = str("label", 40);
        src.root = str("root", 20);
        src.dir = str("dir", 120);
        src.pattern = str("pattern", 60);
        if (!NameOk(src.id))
            return luaL_error(L, "logs.follow: id must be 1-32 lower-case letters, digits or _");
        if (src.root != "locallow" && src.root != "localappdata" && src.root != "appdata" && src.root != "documents")
            return luaL_error(L, "logs.follow: root must be locallow, localappdata, appdata or documents");
        if (src.dir.size() > 120 || src.dir.find("..") != std::string::npos || src.dir.find(':') != std::string::npos ||
            src.dir.find(char(92)) != std::string::npos || (!src.dir.empty() && src.dir[0] == '/'))
            return luaL_error(L, "logs.follow: dir must be a relative folder path with / separators");
        bool patOk = src.pattern.size() > 4 && src.pattern.size() <= 60;
        for (char ch : src.pattern)
            patOk = patOk && (std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '-' || ch == '.' || ch == '*');
        const bool txt = src.pattern.size() > 4 && (src.pattern.compare(src.pattern.size() - 4, 4, ".txt") == 0 ||
                                                     src.pattern.compare(src.pattern.size() - 4, 4, ".log") == 0);
        if (!patOk || !txt)
            return luaL_error(L, "logs.follow: pattern must be a file name pattern ending in .txt or .log (e.g. output_log_*.txt)");
        if (src.label.empty())
            src.label = src.id;
        Addon* a = Self(L);
        for (LogSource& existing : a->sources)
            if (existing.id == src.id) {
                existing = src;
                return 0;
            }
        if (a->sources.size() >= 4)
            return luaL_error(L, "logs.follow: at most 4 logs per add-on");
        a->sources.push_back(std::move(src));
        return 0;
    }
    // events.emit(topic, table): publish an event for other add-ons. The topic's first part (before the first
    // dot) must be a namespace this add-on provides (addon.provides). The table holds up to 16 string,
    // number or boolean fields.
    static int EventsEmit(lua_State* L)
    {
        const std::string topic = luaL_checkstring(L, 1);
        Addon* a = Self(L);
        Event ev;
        if (!TopicOk(topic, &ev.ns))
            return luaL_error(L, "events.emit: topic must look like vrchat.world (lower-case letters, digits, _ and .)");
        if (std::find(a->provides.begin(), a->provides.end(), ev.ns) == a->provides.end())
            return luaL_error(L, "events.emit: this add-on doesn't provide \"%s\" (put provides = \"%s\" in its addon table)", ev.ns.c_str(), ev.ns.c_str());
        ev.topic = topic;
        ev.replayed = fvr_replaying(L);
        if (lua_type(L, 2) == LUA_TTABLE) {
            lua_pushnil(L);
            while (lua_next(L, 2) != 0 && ev.fields.size() < 16) {
                if (lua_type(L, -2) == LUA_TSTRING && lua_rawlen(L, -2) <= 32) {
                    Value v;
                    bool ok = true;
                    if (lua_type(L, -1) == LUA_TSTRING) {
                        size_t n = 0;
                        const char* s = lua_tolstring(L, -1, &n);
                        v.kind = Value::Kind::String;
                        v.s.assign(s, std::min<size_t>(n, 2000));
                    } else if (lua_type(L, -1) == LUA_TNUMBER) {
                        v.kind = Value::Kind::Number;
                        v.n = lua_tonumber(L, -1);
                    } else if (lua_type(L, -1) == LUA_TBOOLEAN) {
                        v.kind = Value::Kind::Bool;
                        v.b = lua_toboolean(L, -1) != 0;
                    } else {
                        ok = false;
                    }
                    if (ok)
                        ev.fields.emplace_back(lua_tostring(L, -2), std::move(v));
                }
                lua_pop(L, 1);
            }
            lua_settop(L, 2);
        }
        g_host->Emit(*a, std::move(ev));
        return 0;
    }
    // events.on(topic, fn): fn(event) is called for every event with that topic (a table of its fields), the
    // ones from before this add-on loaded first (fvr.replaying is true while it catches up). Call it while the
    // add-on loads.
    static int EventsOn(lua_State* L)
    {
        const std::string topic = luaL_checkstring(L, 1);
        luaL_checktype(L, 2, LUA_TFUNCTION);
        if (!TopicOk(topic, nullptr))
            return luaL_error(L, "events.on: topic must look like vrchat.world");
        Addon* a = Self(L);
        if (a->handlers.size() >= 32 && !a->handlers.count(topic))
            return luaL_error(L, "events.on: at most 32 topics per add-on");
        lua_pushvalue(L, 2);
        a->handlers[topic].push_back(luaL_ref(L, LUA_REGISTRYINDEX));
        return 0;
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
                    if (style == "label" || style == "badge" || style == "chips" || style == "meter" || style == "button" || style == "item" || style == "stats")
                        line.style = style;
                }
                lua_pop(L, 1);
                auto text = [&](const char* key, size_t limit) {
                    std::string s;
                    if (lua_getfield(L, -1, key) == LUA_TSTRING || lua_isnumber(L, -1))
                        s = lua_tostring(L, -1);
                    lua_pop(L, 1);
                    if (s.size() > limit) {
                        while (limit > 0 && (static_cast<unsigned char>(s[limit]) & 0xC0) == 0x80)
                            --limit; // whole characters
                        s.resize(limit);
                    }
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
    // watch.buttons(list): buttons on the watch, replacing this add-on's earlier ones.
    // { id, icon, name, info, color, dim, active, enabled, more }; up to 6 each.
    static int WatchButtons(lua_State* L)
    {
        luaL_checktype(L, 1, LUA_TTABLE);
        std::vector<WatchButton> list;
        const lua_Integer n = luaL_len(L, 1);
        for (lua_Integer i = 1; i <= n && i <= 6; ++i) {
            lua_geti(L, 1, i);
            if (lua_type(L, -1) == LUA_TTABLE) {
                WatchButton b;
                auto text = [&](const char* key, size_t limit) {
                    std::string s;
                    if (lua_getfield(L, -1, key) == LUA_TSTRING || lua_isnumber(L, -1))
                        s = lua_tostring(L, -1);
                    lua_pop(L, 1);
                    if (s.size() > limit) {
                        while (limit > 0 && (static_cast<unsigned char>(s[limit]) & 0xC0) == 0x80)
                            --limit; // whole characters
                        s.resize(limit);
                    }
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
                b.name = text("name", 40);
                b.info = text("info", 60);
                lua_getfield(L, -1, "color");
                b.color = ParseColor(L, -1);
                lua_pop(L, 1);
                b.dim = flag("dim", false);
                b.active = flag("active", false);
                b.enabled = flag("enabled", true);
                b.more = flag("more", false);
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
    // ---- notifications (addons/README.md, "Notifications")
    // A string field of the table at index, cut to limit bytes ("" if missing).
    static std::string Field(lua_State* L, int index, const char* key, size_t limit)
    {
        std::string s;
        if (lua_getfield(L, index, key) == LUA_TSTRING || lua_isnumber(L, -1))
            s = lua_tostring(L, -1);
        lua_pop(L, 1);
        if (s.size() > limit) { // (not in the middle of a UTF-8 character)
            size_t n = limit;
            while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80)
                --n;
            s.resize(n);
        }
        return s;
    }
    // notify.kinds{ { id = "invite", label = "Invites and friend requests", popup = true }, ... }: what this
    // add-on posts. Each kind gets a switch on the Notifications page (pop up in front of me, or only
    // in the list); popup is the starting choice. Up to 12.
    static int NotifyKinds(lua_State* L)
    {
        luaL_checktype(L, 1, LUA_TTABLE);
        std::vector<NotifyKind> kinds;
        const lua_Integer n = luaL_len(L, 1);
        for (lua_Integer i = 1; i <= n && i <= 12; ++i) {
            if (lua_geti(L, 1, i) == LUA_TTABLE) {
                NotifyKind k;
                k.id = Field(L, -1, "id", 32);
                k.label = Field(L, -1, "label", 80);
                if (lua_getfield(L, -1, "popup") != LUA_TNIL)
                    k.popup = lua_toboolean(L, -1) != 0;
                lua_pop(L, 1);
                if (k.label.empty())
                    k.label = k.id;
                if (NameOk(k.id))
                    kinds.push_back(std::move(k));
            }
            lua_pop(L, 1);
        }
        Addon* a = Self(L);
        a->notifyKinds = std::move(kinds);
        a->notifying = true;
        return 0;
    }
    // notify.post{ kind, title, body, detail, key, tone = "info" | "problem", time }: one notification.
    // Posted while catching up on old log lines (fvr.replaying), it's only listed, never pops up.
    // key merges repeats into one with a count (x3). At most kNotifyPerMinute a minute (new ones).
    // Returns true if it was taken.
    static int NotifyPost(lua_State* L)
    {
        luaL_checktype(L, 1, LUA_TTABLE);
        Addon* a = Self(L);
        Host& h = *g_host;
        addons::NotifyPost p;
        p.kind = Field(L, 1, "kind", 32);
        p.title = Field(L, 1, "title", 120);
        p.body = Field(L, 1, "body", 500);
        p.detail = Field(L, 1, "detail", 300);
        p.key = Field(L, 1, "key", 200);
        p.problem = Field(L, 1, "tone", 16) == "problem";
        if (lua_getfield(L, 1, "time") == LUA_TNUMBER)
            p.time = lua_tonumber(L, -1);
        lua_pop(L, 1);
        if (p.title.empty())
            return luaL_error(L, "notify.post: needs a title");
        if (lua_getfield(L, 1, "popup") == LUA_TBOOLEAN)
            p.noPopup = lua_toboolean(L, -1) == 0;
        lua_pop(L, 1);
        p.replayed = fvr_replaying(L);
        a->notifying = true;
        if (!p.replayed) {
            const double now = h.m_testClock > 0 ? h.m_testClock : Now(); // (a test run: the log's clock)
            while (!a->postTimes.empty() && now - a->postTimes.front() > 60)
                a->postTimes.pop_front();
            if (static_cast<int>(a->postTimes.size()) >= Host::kNotifyPerMinute) {
                if (!a->postLimited)
                    h.Log("[" + a->fileName + "] notify.post: more than " + std::to_string(Host::kNotifyPerMinute) + " a minute, dropping some");
                a->postLimited = true;
                lua_pushboolean(L, 0);
                return 1;
            }
            a->postTimes.push_back(now);
            a->postLimited = false;
        }
        p.addonFile = a->fileName;
        p.addonName = a->name.empty() ? a->fileName : a->name;
        for (const NotifyKind& k : a->notifyKinds)
            if (k.id == p.kind)
                p.kindPopup = k.popup;
        if (h.m_posts.size() < 2000) // (nobody taking them)
            h.m_posts.push_back(std::move(p));
        lua_pushboolean(L, 1);
        return 1;
    }
    // notify.summary(lines): the right column of this add-on's tab on the Notifications page (lines like
    // panel.show's). notify.summary{} clears it.
    static int NotifySummary(lua_State* L)
    {
        Addon* a = Self(L);
        a->notifySummary = ReadLines(L, 1, 20);
        a->notifying = true;
        return 0;
    }
    // notify.busy(true): you're in the middle of something (a chase, a round): pop-ups wait until
    // notify.busy(false). They still arrive in the list.
    static int NotifyBusy(lua_State* L)
    {
        Addon* a = Self(L);
        const bool busy = lua_toboolean(L, 1) != 0;
        if (busy != a->busy && !fvr_replaying(L)) {
            a->busy = busy;
            g_host->Log("[" + a->fileName + "] " + (busy ? "busy: pop-ups wait" : "no longer busy"));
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
        if (h.m_testClock > 0 && want == "vrchat.exe") { // (a test run replays VRChat's log: it was running)
            lua_pushboolean(L, 1);
            return 1;
        }
        lua_pushboolean(L, std::find(h.m_processes.begin(), h.m_processes.end(), want) != h.m_processes.end());
        return 1;
    }
    // fvr.duck_app(exe, volume, seconds [, fade]): turns a running program down (Windows' volume mixer) to
    // `volume` (0 = silent, 1 = as it was) for that long, 10 minutes at most; then it comes back by itself.
    // It also comes back when the add-on stops or the panel closes (appvolume.h).
    static int DuckApp(lua_State* L)
    {
        const std::string exe = luaL_checkstring(L, 1);
        const double volume = luaL_checknumber(L, 2), seconds = std::clamp(luaL_checknumber(L, 3), 0.0, 600.0);
        const double fade = luaL_optnumber(L, 4, 0.3);
        if (exe.size() < 5 || exe.size() > 64 || exe.find_first_of("\\/:\t\r\n") != std::string::npos)
            return luaL_error(L, "fvr.duck_app: the program's file name, like \"VRChat.exe\"");
        if (fvr_replaying(L))
            return 0;
        if (TestNote(L, "duck " + exe + " to " + std::to_string(static_cast<int>(volume * 100)) + "% for " + std::to_string(seconds).substr(0, 5) + " s"))
            return 0;
        Self(L)->ducked.insert(exe);
        g_host->Apps().Duck(exe, static_cast<float>(volume), seconds, static_cast<float>(fade));
        return 0;
    }
    // fvr.restore_app(exe [, fade]): back to how it was, now.
    static int RestoreApp(lua_State* L)
    {
        const std::string exe = luaL_checkstring(L, 1);
        const double fade = luaL_optnumber(L, 2, 0.3);
        if (fvr_replaying(L) || TestNote(L, "restore " + exe))
            return 0;
        if (Self(L)->ducked.erase(exe))
            g_host->Apps().Restore(exe, static_cast<float>(fade));
        return 0;
    }
    // osc.copy{ from = port, path = "/avatar", to = "192.168.1.20:9001" }: sends the values an app on this PC shares
    // over OSCQuery to another OSCQuery app, once (osc_copy.h). on_osc_copied(sent, error) gets the result.
    // The only way an add-on can reach the network; returns false while one is still running.
    static int OscCopyFn(lua_State* L)
    {
        luaL_checktype(L, 1, LUA_TTABLE);
        lua_getfield(L, 1, "from");
        lua_getfield(L, 1, "path");
        lua_getfield(L, 1, "to");
        const lua_Integer from = luaL_checkinteger(L, 2);
        const std::string path = luaL_optstring(L, 3, "/"), to = luaL_checkstring(L, 4);
        if (from < 1 || from > 65535)
            return luaL_error(L, "osc.copy: `from` must be a port (1 to 65535)");
        if (path.empty() || path[0] != '/' || path.size() > 200 || path.find_first_of("?#% \\\r\n\t") != std::string::npos)
            return luaL_error(L, "osc.copy: `path` must look like /avatar");
        if (fvr_replaying(L) || TestNote(L, "osc copy " + path + " to " + to)) {
            lua_pushboolean(L, 0);
            return 1;
        }
        if (!g_host->m_oscCopy)
            g_host->m_oscCopy = std::make_shared<OscCopy>();
        std::string error;
        const bool ok = g_host->m_oscCopy->Start(Self(L)->fileName, static_cast<uint16_t>(from), path, to, error);
        if (!error.empty())
            return luaL_error(L, "osc.copy: %s", error.c_str());
        lua_pushboolean(L, ok);
        return 1;
    }
    // In a test run things that reach outside are only logged, with the log's clock.
    static bool TestNote(lua_State*, const std::string& what)
    {
        if (!g_host->m_demo)
            return false;
        char at[32];
        const time_t t = static_cast<time_t>(g_host->m_testClock);
        std::strftime(at, sizeof(at), "%H:%M:%S", std::localtime(&t));
        g_host->Log(std::string(at) + "  " + what);
        return true;
    }
    // Settings values travel encoded (see AddonSetting): from / to the Lua value on the stack.
    static bool EncodeValue(lua_State* L, int idx, std::string* out)
    {
        switch (lua_type(L, idx)) {
        case LUA_TBOOLEAN:
            *out = lua_toboolean(L, idx) ? "b1" : "b0";
            return true;
        case LUA_TNUMBER: {
            char b[48];
            snprintf(b, sizeof(b), "n%.17g", lua_tonumber(L, idx));
            *out = b;
            return true;
        }
        case LUA_TSTRING:
            *out = std::string("s") + lua_tostring(L, idx);
            return out->size() <= 200;
        default:
            return false;
        }
    }
    static void PushValue(lua_State* L, const std::string& v)
    {
        if (v.size() >= 2 && v[0] == 'b')
            lua_pushboolean(L, v[1] == '1');
        else if (!v.empty() && v[0] == 'n')
            lua_pushnumber(L, std::strtod(v.c_str() + 1, nullptr));
        else if (!v.empty() && v[0] == 's')
            lua_pushstring(L, v.c_str() + 1);
        else
            lua_pushnil(L);
    }
    // settings.define{ { id, label, detail, default, options = { {"Off", 0}, {"15%", 15}, ... } }, ... }:
    // this add-on's settings, shown on its row on the Add-ons page (a switch when the default is
    // true / false, else a row of choices) and kept between sessions. Up to 16. Call it at the top.
    static int SettingsDefine(lua_State* L)
    {
        luaL_checktype(L, 1, LUA_TTABLE);
        Addon* a = Self(L);
        Host& h = *g_host;
        h.LoadSettings();
        const auto saved = h.m_savedSettings.find(a->fileName);
        std::vector<AddonSetting> list;
        for (lua_Integer i = 1, n = luaL_len(L, 1); i <= n && list.size() < 16; ++i) {
            if (lua_geti(L, 1, i) != LUA_TTABLE) {
                lua_pop(L, 1);
                continue;
            }
            const int e = lua_gettop(L);
            AddonSetting s;
            s.id = Field(L, e, "id", 40);
            s.label = Field(L, e, "label", 80);
            s.detail = Field(L, e, "detail", 200);
            const std::string kind = Field(L, e, "kind", 20);
            s.file = kind == "file";
            s.folder = kind == "folder" || s.file;
            s.buttons = kind == "buttons";
            lua_getfield(L, e, "default");
            bool ok = EncodeValue(L, -1, &s.def);
            lua_pop(L, 1);
            if (s.folder || s.buttons) { // (these have no default)
                s.def = "s";
                ok = true;
            }
            if (s.folder && lua_getfield(L, e, "guide") == LUA_TTABLE) {
                for (lua_Integer j = 1, m = luaL_len(L, -1); j <= m && s.guide.size() < 12; ++j) {
                    if (lua_geti(L, -1, j) == LUA_TTABLE) {
                        std::string part[2];
                        for (int k = 0; k < 2; ++k) {
                            lua_geti(L, -1, k + 1);
                            if (lua_type(L, -1) == LUA_TSTRING)
                                part[k] = lua_tostring(L, -1);
                            lua_pop(L, 1);
                        }
                        s.guide.push_back({ part[0].substr(0, 24), part[1].substr(0, 300) });
                    }
                    lua_pop(L, 1);
                }
            }
            lua_settop(L, e);
            if (!NameOk(s.id) || s.label.empty() || !ok) {
                lua_pop(L, 1);
                return luaL_error(L, "settings.define: entry %d needs an id (letters, digits, _), a label and a default", static_cast<int>(i));
            }
            s.toggle = s.def[0] == 'b';
            if (!s.toggle && !s.folder) {
                if (lua_getfield(L, e, "options") == LUA_TTABLE) {
                    for (lua_Integer j = 1, m = luaL_len(L, -1); j <= m && s.options.size() < 8; ++j) {
                        const int t = lua_geti(L, -1, j);
                        std::string label, value;
                        if (t == LUA_TSTRING) { // a plain string is its own label and value
                            label = lua_tostring(L, -1);
                            EncodeValue(L, -1, &value);
                        } else if (t == LUA_TTABLE) { // { label, value }
                            lua_geti(L, -1, 1);
                            if (lua_type(L, -1) == LUA_TSTRING)
                                label = lua_tostring(L, -1);
                            lua_pop(L, 1);
                            lua_geti(L, -1, 2);
                            EncodeValue(L, -1, &value);
                            lua_pop(L, 1);
                        }
                        lua_pop(L, 1);
                        if (!label.empty() && !value.empty())
                            s.options.push_back({ label.substr(0, 24), value });
                    }
                }
                lua_pop(L, 1);
                if (s.options.empty()) {
                    lua_pop(L, 1);
                    return luaL_error(L, "settings.define: \"%s\" needs options (its default isn't true / false)", s.id.c_str());
                }
            }
            // The saved value if it's still a valid one, else the default.
            s.value = s.def;
            if (saved != h.m_savedSettings.end())
                if (const auto v = saved->second.find(s.id); v != saved->second.end()) {
                    const bool valid = v->second.empty() || s.buttons ? false
                        : s.folder                                   ? v->second[0] == 's'
                        : s.toggle                                   ? v->second[0] == 'b'
                                                : std::any_of(s.options.begin(), s.options.end(), [&](const auto& o) { return o.second == v->second; });
                    if (valid)
                        s.value = v->second;
                }
            list.push_back(std::move(s));
            lua_pop(L, 1);
        }
        a->settings = std::move(list);
        return 0;
    }
    // settings.get(id): that setting's value now (nil for an unknown id).
    static int SettingsGet(lua_State* L)
    {
        const std::string id = luaL_checkstring(L, 1);
        for (const AddonSetting& s : Self(L)->settings)
            if (s.id == id) {
                PushSetting(L, s, s.value);
                return 1;
            }
        lua_pushnil(L);
        return 1;
    }
    // A folder goes to the script as its name only ("" = none picked): where it is is the user's business.
    static void PushSetting(lua_State* L, const AddonSetting& s, const std::string& value)
    {
        if (s.folder)
            lua_pushstring(L, FolderName(value).c_str());
        else
            PushValue(L, value);
    }
    static fs::path FolderPath(const std::string& value)
    {
        return value.size() > 1 ? fs::path(reinterpret_cast<const char8_t*>(value.c_str() + 1)) : fs::path();
    }
    static std::string FolderName(const std::string& value)
    {
        const std::u8string n = FolderPath(value).filename().u8string();
        return std::string(n.begin(), n.end());
    }
    // settings.note(id, text [, "problem"]): a line under that setting ("Found Drums and Bass"); "" removes it.
    static int SettingsNote(lua_State* L)
    {
        const std::string id = luaL_checkstring(L, 1), text = luaL_optstring(L, 2, "");
        const bool problem = std::strcmp(luaL_optstring(L, 3, ""), "problem") == 0;
        for (AddonSetting& s : Self(L)->settings)
            if (s.id == id) {
                s.note = text.substr(0, 200);
                s.noteProblem = problem;
            }
        return 0;
    }
    // stems.load(folder_setting, { drums = "drum", ... }): the song in the folder the user picked for that
    // setting, one file per stem (the word its name ends in). Returns the stems found, as { drums = true, ... }.
    // Only ever a folder the user picked: scripts can't name one.
    static int StemsLoad(lua_State* L)
    {
        const std::string id = luaL_checkstring(L, 1);
        luaL_checktype(L, 2, LUA_TTABLE);
        Addon* a = Self(L);
        const AddonSetting* setting = nullptr;
        for (const AddonSetting& s : a->settings)
            if (s.id == id && s.folder && !s.file)
                setting = &s;
        if (!setting)
            return luaL_error(L, "stems.load: \"%s\" isn't one of this add-on's folder settings", id.c_str());
        std::vector<std::pair<std::string, std::string>> words;
        lua_pushnil(L);
        while (lua_next(L, 2) != 0) {
            if (lua_type(L, -2) == LUA_TSTRING && lua_type(L, -1) == LUA_TSTRING && words.size() < 8) {
                std::string word = lua_tostring(L, -1);
                for (char& c : word)
                    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                words.emplace_back(lua_tostring(L, -2), word);
            }
            lua_pop(L, 1);
        }
        std::vector<stems::Stem> found;
        if (const fs::path folder = FolderPath(setting->value); !folder.empty())
            found = stems::Find(folder, words);
        lua_createtable(L, 0, static_cast<int>(found.size()));
        for (const stems::Stem& s : found) {
            lua_pushboolean(L, 1);
            lua_setfield(L, -2, s.id.c_str());
        }
        if (g_host->m_demo) // (tests and screenshots make no sound)
            return 1;
        if (!a->stems && !found.empty())
            a->stems = std::make_shared<stems::Player>([log = g_host->m_log, file = a->fileName](const std::string& what) {
                if (log)
                    log("[" + file + "] stems: " + what);
            });
        if (a->stems)
            a->stems->Load(std::move(found));
        return 1;
    }
    // stems.mix({ drums = 1, bass = 0.5 } [, seconds]): each stem's volume (0 to 1, not listed = silent),
    // faded to over that long (default 1 s). All silent: the song waits where it is.
    static int StemsMix(lua_State* L)
    {
        luaL_checktype(L, 1, LUA_TTABLE);
        const float fade = std::clamp(static_cast<float>(luaL_optnumber(L, 2, 1.0)), 0.0f, 30.0f);
        std::map<std::string, float> gains;
        lua_pushnil(L);
        while (lua_next(L, 1) != 0) {
            if (lua_type(L, -2) == LUA_TSTRING && lua_isnumber(L, -1))
                if (const float g = std::clamp(static_cast<float>(lua_tonumber(L, -1)), 0.0f, 1.0f); g > 0)
                    gains[lua_tostring(L, -2)] = g;
            lua_pop(L, 1);
        }
        Addon* a = Self(L);
        if (g_host->m_demo) {
            std::string s;
            for (const auto& [id, g] : gains)
                s += " " + id;
            if (s.empty())
                s = " (silent)";
            if (s != a->stemsTest && !(a->stemsTest.empty() && gains.empty())) {
                char at[32];
                const time_t t = static_cast<time_t>(g_host->m_testClock);
                std::strftime(at, sizeof(at), "%H:%M:%S", std::localtime(&t));
                g_host->Log(std::string(at) + "  stems:" + s);
                a->stemsTest = s;
            }
        } else if (a->stems) {
            a->stems->SetMix(std::move(gains), fade);
        }
        return 0;
    }
    // stems.restart(): the song from its beginning.
    static int StemsRestart(lua_State* L)
    {
        if (Addon* a = Self(L); a->stems)
            a->stems->Restart();
        return 0;
    }
    // song.load(file_setting): the sound file the user picked for that setting. Returns its length in seconds,
    // nil if none is picked or it can't be opened.
    static int SongLoad(lua_State* L)
    {
        const std::string id = luaL_checkstring(L, 1);
        Addon* a = Self(L);
        const AddonSetting* setting = nullptr;
        for (const AddonSetting& s : a->settings)
            if (s.id == id && s.file)
                setting = &s;
        if (!setting)
            return luaL_error(L, "song.load: \"%s\" isn't one of this add-on's file settings", id.c_str());
        const fs::path file = FolderPath(setting->value);
        const double seconds = file.empty() ? 0 : stems::Length(file);
        if (seconds > 0)
            lua_pushnumber(L, seconds);
        else
            lua_pushnil(L);
        if (g_host->m_demo)
            return 1;
        if (!a->song && seconds > 0)
            a->song = std::make_shared<stems::Player>([log = g_host->m_log, name = a->fileName](const std::string& what) {
                if (log)
                    log("[" + name + "] song: " + what);
            }, false);
        if (a->song) {
            std::vector<stems::Stem> one;
            if (seconds > 0)
                one.push_back({ "song", file });
            a->song->Load(std::move(one));
        }
        return 1;
    }
    static std::map<std::string, float> SongGain(double volume)
    {
        std::map<std::string, float> g;
        if (volume > 0)
            g["song"] = static_cast<float>(std::min(volume, 1.0));
        return g;
    }
    // song.play(volume [, from [, fade]]): once, from `from` seconds in (default 0).
    static int SongPlay(lua_State* L)
    {
        const double volume = luaL_checknumber(L, 1), from = std::max(0.0, luaL_optnumber(L, 2, 0.0));
        const float fade = std::clamp(static_cast<float>(luaL_optnumber(L, 3, 0.1)), 0.0f, 30.0f);
        char what[80];
        std::snprintf(what, sizeof(what), "song: play at %.0f%% from %.1f s", volume * 100, from);
        if (fvr_replaying(L) || TestNote(L, what))
            return 0;
        if (Addon* a = Self(L); a->song)
            a->song->Play(SongGain(volume), from, fade);
        return 0;
    }
    // song.volume(volume [, fade]): while it plays; 0 stops it.
    static int SongVolume(lua_State* L)
    {
        const double volume = luaL_checknumber(L, 1);
        const float fade = std::clamp(static_cast<float>(luaL_optnumber(L, 2, 0.3)), 0.0f, 30.0f);
        char what[80];
        std::snprintf(what, sizeof(what), "song: to %.0f%% over %.1f s", volume * 100, fade);
        if (fvr_replaying(L) || TestNote(L, what))
            return 0;
        if (Addon* a = Self(L); a->song)
            a->song->SetMix(SongGain(volume), fade);
        return 0;
    }
    // fvr.devices(): SteamVR's connected headset, controllers and trackers, as a list of
    // { kind, role, model, id, battery (0..1, nil if it doesn't report one), charging, tracking }.
    // Read at most every 2 s (like the watch's batteries).
    static int Devices(lua_State* L)
    {
        Host& h = *g_host;
        const uint64_t now = GetTickCount64();
        if (h.m_readDevices && (h.m_devicesAt == 0 || now - h.m_devicesAt > 2000)) {
            h.m_devicesAt = now;
            h.m_devices = h.m_readDevices();
        }
        lua_createtable(L, static_cast<int>(h.m_devices.size()), 0);
        int i = 0;
        for (const DeviceInfo& d : h.m_devices) {
            lua_createtable(L, 0, 7);
            lua_pushstring(L, d.kind.c_str());
            lua_setfield(L, -2, "kind");
            if (!d.role.empty()) {
                lua_pushstring(L, d.role.c_str());
                lua_setfield(L, -2, "role");
            }
            lua_pushstring(L, d.model.c_str());
            lua_setfield(L, -2, "model");
            lua_pushstring(L, d.id.c_str());
            lua_setfield(L, -2, "id");
            if (d.battery >= 0) {
                lua_pushnumber(L, d.battery);
                lua_setfield(L, -2, "battery");
            }
            lua_pushboolean(L, d.charging);
            lua_setfield(L, -2, "charging");
            lua_pushboolean(L, d.tracking);
            lua_setfield(L, -2, "tracking");
            lua_rawseti(L, -2, ++i);
        }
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
        bool r = false;
        if (RawGlobal(L, "fvr") == LUA_TTABLE) {
            lua_pushstring(L, "replaying");
            lua_rawget(L, -2);
            r = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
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

AppVolume& Host::Apps()
{
    if (!m_appVolume)
        m_appVolume = std::make_shared<AppVolume>(m_folder / "app_volume.ini", m_log);
    return *m_appVolume;
}

void Host::TakeOscCopy()
{
    OscCopy::Result r;
    if (!m_oscCopy || !m_oscCopy->Take(r))
        return;
    Log("[" + r.owner + "] osc copy: " + (r.error.empty() ? std::to_string(r.sent) + " values sent" : r.error));
    for (auto& a : m_addons) {
        if (a->fileName != r.owner || !a->enabled || !a->L || a->catchUp != 0)
            continue;
        if (RawGlobal(a->L, "on_osc_copied") == LUA_TFUNCTION) {
            lua_pushinteger(a->L, r.sent);
            if (r.error.empty())
                lua_pushnil(a->L);
            else
                lua_pushlstring(a->L, r.error.data(), r.error.size());
            Call(*a, "on_osc_copied", 2);
        } else {
            lua_pop(a->L, 1);
        }
    }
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

// The `version = "..."` in an add-on's addon table ("" if there isn't one).
static std::string AddonVersion(const std::string& text)
{
    const size_t at = text.find("addon = {");
    if (at == std::string::npos)
        return "";
    const size_t end = text.find("\n}", at);
    const size_t v = text.find("version", at);
    if (v == std::string::npos || (end != std::string::npos && v > end))
        return "";
    const size_t q1 = text.find('"', v), q2 = q1 == std::string::npos ? q1 : text.find('"', q1 + 1);
    if (q2 == std::string::npos || text.find('\n', v) < q1)
        return "";
    return text.substr(q1 + 1, q2 - q1 - 1);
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
    if (fs::exists(m_folder / "app_volume.ini", ec))
        Apps(); // a program was still turned down when the panel last stopped: this puts it back

    // Put the guide for writing add-ons (README.md) in the folder once: never over a copy the user
    // changed, and never again after they delete it. (Add-ons themselves come from the store.)
    const fs::path marker = m_folder / ".installed-examples";
    std::string installed = ReadFile(marker);
    bool markerChanged = false;
    for (const auto& e : fs::directory_iterator(bundled, ec)) {
        const std::string name = PathText(e.path().filename());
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
        Log("add-ons: put " + name + " in the add-ons folder");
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
            const std::string name = PathText(e.path().filename());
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
                // Only for a NEWER bundled copy: one installed from the store (or by hand) may be
                // ahead of what this build shipped with.
                const std::string vb = AddonVersion(ReadFile(e.path())), vm = AddonVersion(ReadFile(mine));
                if (!vb.empty() && !vm.empty() && !Updater::IsNewer(vb, vm)) {
                    Log("add-ons: kept " + name + " " + vm + " (the bundled copy is " + vb + ")");
                    continue;
                }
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

    Scan();
}

std::vector<NotifyPost> Host::TakePosts()
{
    std::vector<NotifyPost> out;
    out.swap(m_posts);
    return out;
}

void Host::LoadSettings()
{
    if (m_settingsLoaded || m_folder.empty())
        return;
    m_settingsLoaded = true;
    std::istringstream in(ReadFile(m_folder / "addon_settings.ini"));
    std::string line;
    while (std::getline(in, line)) { // <file>\t<id>\t<encoded value>
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        const size_t a = line.find('\t'), b = a == std::string::npos ? a : line.find('\t', a + 1);
        if (b != std::string::npos)
            m_savedSettings[line.substr(0, a)][line.substr(a + 1, b - a - 1)] = line.substr(b + 1);
    }
}

void Host::SaveSettings() const
{
    if (m_folder.empty() || m_demo)
        return;
    std::ofstream f(m_folder / "addon_settings.ini", std::ios::binary);
    for (const auto& [file, values] : m_savedSettings)
        for (const auto& [id, v] : values)
            f << file << '\t' << id << '\t' << v << '\n';
}

void Host::SetSetting(Addon& a, const std::string& id, const std::string& value)
{
    for (AddonSetting& s : a.settings) {
        if (s.id != id || (s.value == value && !s.folder)) // (the same folder again: its files may have changed)
            continue;
        s.value = value;
        LoadSettings();
        m_savedSettings[a.fileName][id] = value;
        SaveSettings();
        Log("add-ons: " + a.fileName + " setting " + id + " changed");
        if (a.L && a.error.empty() && RawGlobal(a.L, "on_setting") == LUA_TFUNCTION) {
            lua_pushstring(a.L, id.c_str());
            Api::PushSetting(a.L, s, value);
            Call(a, "on_setting", 2);
        } else if (a.L) {
            lua_pop(a.L, 1);
        }
        ++m_hudVersion;
        return;
    }
}

void Host::PressSetting(Addon& a, const std::string& id, const std::string& value)
{
    if (!a.L || !a.enabled || !a.error.empty())
        return;
    if (RawGlobal(a.L, "on_setting") == LUA_TFUNCTION) {
        lua_pushstring(a.L, id.c_str());
        Api::PushValue(a.L, value);
        Call(a, "on_setting", 2);
    } else {
        lua_pop(a.L, 1);
    }
}

std::string Host::Busy() const
{
    for (const auto& a : m_addons)
        if (a->busy && a->enabled && a->L && a->waiting.empty() && a->error.empty())
            return a->name.empty() ? a->fileName : a->name;
    return {};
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
            a->fileName = PathText(f.filename());
            a->name = PathText(f.stem());
            a->enabled = std::find(m_disabled.begin(), m_disabled.end(), a->fileName) == m_disabled.end();
            a->modified = FileTime(f);
            Addon* raw = a.get();
            m_addons.push_back(std::move(a));
            if (raw->enabled)
                Load(*raw);
        } else if (const int64_t t = FileTime(f); t != (*it)->modified) { // (read once)
            (*it)->modified = t;
            if ((*it)->enabled) {
                Log("add-ons: " + (*it)->fileName + " changed, reloading");
                Unload(**it);
                Load(**it);
            }
        }
    }
    std::sort(m_addons.begin(), m_addons.end(), [](const auto& a, const auto& b) { return a->fileName < b->fileName; });
    ResolveDependencies();
}

void Host::Load(Addon& a)
{
    a.error.clear();
    a.notifyKinds.clear();
    a.notifySummary.clear();
    a.notifying = a.notifyGeneral = a.busy = a.postLimited = false;
    a.postTimes.clear();
    a.settings.clear();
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
        { "process_running", Api::ProcessRunning }, { "launch_steam", Api::LaunchSteam }, { "devices", Api::Devices },
        { "duck_app", Api::DuckApp }, { "restore_app", Api::RestoreApp },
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
    const luaL_Reg logs[] = { { "follow", Api::LogsFollow }, { nullptr, nullptr } };
    luaL_newlib(L, logs);
    lua_setglobal(L, "logs");
    const luaL_Reg events[] = { { "emit", Api::EventsEmit }, { "on", Api::EventsOn }, { nullptr, nullptr } };
    luaL_newlib(L, events);
    lua_setglobal(L, "events");
    const luaL_Reg notify[] = { { "kinds", Api::NotifyKinds }, { "post", Api::NotifyPost }, { "summary", Api::NotifySummary },
        { "busy", Api::NotifyBusy }, { nullptr, nullptr } };
    luaL_newlib(L, notify);
    lua_setglobal(L, "notify");
    const luaL_Reg settings[] = { { "define", Api::SettingsDefine }, { "get", Api::SettingsGet }, { "note", Api::SettingsNote }, { nullptr, nullptr } };
    luaL_newlib(L, settings);
    lua_setglobal(L, "settings");
    const luaL_Reg stemsLib[] = { { "load", Api::StemsLoad }, { "mix", Api::StemsMix }, { "restart", Api::StemsRestart }, { nullptr, nullptr } };
    luaL_newlib(L, stemsLib);
    lua_setglobal(L, "stems");
    const luaL_Reg songLib[] = { { "load", Api::SongLoad }, { "play", Api::SongPlay }, { "volume", Api::SongVolume }, { nullptr, nullptr } };
    luaL_newlib(L, songLib);
    lua_setglobal(L, "song");
    const luaL_Reg oscLib[] = { { "copy", Api::OscCopyFn }, { nullptr, nullptr } };
    luaL_newlib(L, oscLib);
    lua_setglobal(L, "osc");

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

    if (RawGlobal(L, "addon") == LUA_TTABLE) {
        auto field = [&](const char* key, std::string* out) {
            if (lua_getfield(L, -1, key) == LUA_TSTRING)
                *out = lua_tostring(L, -1);
            lua_pop(L, 1);
        };
        field("name", &a.name);
        field("description", &a.description);
        field("version", &a.version);
        // provides = "vrchat" (or a list): the namespaces this add-on publishes events in. requires likewise.
        auto names = [&](const char* key, std::vector<std::string>* out) {
            out->clear();
            const int t = lua_getfield(L, -1, key);
            if (t == LUA_TSTRING && Api::NameOk(lua_tostring(L, -1))) {
                out->push_back(lua_tostring(L, -1));
            } else if (t == LUA_TTABLE) {
                for (lua_Integer i = 1, n = luaL_len(L, -1); i <= n && i <= 8; ++i) {
                    lua_geti(L, -1, i);
                    if (lua_type(L, -1) == LUA_TSTRING && Api::NameOk(lua_tostring(L, -1)))
                        out->push_back(lua_tostring(L, -1));
                    lua_pop(L, 1);
                }
            }
            lua_pop(L, 1);
        };
        names("provides", &a.provides);
        names("requires", &a.requires_);
        // notifications = "general": it posts notifications, into the general list (no tab of its own).
        std::string kind;
        field("notifications", &kind);
        if (kind == "general")
            a.notifying = a.notifyGeneral = true;
    }
    lua_pop(L, 1);

    if (RawGlobal(L, "on_load") == LUA_TFUNCTION) {
        if (!Call(a, "on_load", 0))
            return;
    } else {
        lua_pop(L, 1);
    }
    // Older add-ons were handed VRChat's log lines directly (on_vrchat_log / on_world). That moved into the
    // VRChat add-on's events, so they'd wait for lines that never come: say so on the card.
    a.note.clear();
    for (const char* legacy : { "on_vrchat_log", "on_world" }) {
        if (RawGlobal(L, legacy) == LUA_TFUNCTION)
            a.note = std::string("Written for an older FragmentsVR (it defines ") + legacy + "): that is no longer called. Update it from the store, or see the README to move it to events.on(\"vrchat.log\", ...).";
        lua_pop(L, 1);
    }
    // What it needs: what it requires plus every namespace it listens to.
    a.needs.clear();
    for (const std::string& ns : a.requires_)
        a.needs.insert(ns);
    for (const auto& h : a.handlers)
        a.needs.insert(h.first.substr(0, h.first.find('.')));
    // Followed logs: what's in the current file is replayed first (so an add-on loaded mid-session
    // knows what happened before), then the events already published, then it's live. A long VRChat
    // log takes seconds to go through, so it's done a slice per Update (CatchUp), not all now.
    a.catchUp = m_demo ? 2 : 1;
    a.replaySeq = 0;
    a.liveFromSeq = m_eventSeq;
    a.catchUpStart = Now();
    Log("add-ons: loaded " + a.fileName + (a.error.empty() ? "" : " (" + a.error + ")"));
    if (a.L)
        CatchUp(a, m_demo ? 1e300 : Now() + 0.002);
    ResolveDependencies();
}

void Host::Unload(Addon& a)
{
    if (a.callDepth > 0) { // its state is still running further up the stack: closed when that call returns
        a.unloadPending = true;
        return;
    }
    a.unloadPending = false;
    a.stems.reset(); // (its music stops with it)
    a.song.reset();
    a.stemsTest.clear();
    for (const std::string& exe : a.ducked)
        Apps().Restore(exe, 0.3f);
    a.ducked.clear();
    if (a.L) {
        lua_close(a.L);
        a.L = nullptr;
        a.handlers.clear();
        a.sources.clear();
        a.catchUp = 0;
        // Whatever this add-on published goes with it, and add-ons built on it stop until it's back
        // (they'd keep stale state otherwise): they replay everything when it loads again.
        for (const std::string& ns : a.provides) {
            const auto id = m_nameIds.find(ns);
            if (id != m_nameIds.end()) {
                const uint32_t n = id->second;
                m_events.erase(std::remove_if(m_events.begin(), m_events.end(), [&](const StoredEvent& e) { return e.ns == n; }), m_events.end());
                for (auto it = m_pinned.begin(); it != m_pinned.end();)
                    it = it->second.ns == n ? m_pinned.erase(it) : std::next(it);
                for (auto it = m_newestSeq.begin(); it != m_newestSeq.end();) // (its topics: "ns.")
                    it = m_names[it->first].compare(0, ns.size() + 1, ns + ".") == 0 ? m_newestSeq.erase(it) : std::next(it);
                m_eventBytes = 0;
                for (const StoredEvent& e : m_events)
                    m_eventBytes += sizeof(StoredEvent) + e.data.capacity();
                for (const auto& [t, e] : m_pinned)
                    m_eventBytes += sizeof(StoredEvent) + e.data.capacity();
            }
            for (auto& other : m_addons)
                if (other.get() != &a && other->L && other->needs.count(ns)) {
                    Unload(*other);
                    other->waiting = ns;
                }
        }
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
    if (RawGlobal(a.L, "on_button") == LUA_TFUNCTION) {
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
    if (RawGlobal(a.L, "on_panel_closed") == LUA_TFUNCTION) {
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
    if (a.unloadPending) { // (stopping: an error further down; nothing more runs)
        lua_pop(a.L, args + 1);
        return false;
    }
    const double outer = a.callStart; // (called back from inside one of its own calls: that one's clock goes on)
    a.callStart = outer > 0 ? outer : Now();
    ++a.callDepth;
    const int r = lua_pcall(a.L, args, 0, 0);
    --a.callDepth;
    a.callStart = outer;
    if (r != LUA_OK) {
        const char* msg = lua_tostring(a.L, -1);
        a.error = std::string(msg ? msg : "error") + " (in " + what + ")";
        Log("add-ons: " + a.fileName + ": " + a.error);
        lua_pop(a.L, 1);
        Unload(a); // (waits for its outermost call, if this was inside one)
        return false;
    }
    if (a.unloadPending && a.callDepth == 0) {
        Unload(a);
        return false;
    }
    return !a.unloadPending;
}

void Host::SetReplaying(Addon& a, bool on)
{
    if (!a.L)
        return;
    if (RawGlobal(a.L, "fvr") == LUA_TTABLE) { // (an add-on may have replaced or wrapped it: never throw here)
        lua_pushstring(a.L, "replaying");
        lua_pushboolean(a.L, on ? 1 : 0);
        lua_rawset(a.L, -3);
    }
    lua_pop(a.L, 1);
}

// One raw line of a followed log goes to the add-on's on_log_line(id, line).
void Host::DeliverLine(Addon& a, const std::string& id, const std::string& line)
{
    if (!a.L)
        return;
    if (RawGlobal(a.L, "on_log_line") != LUA_TFUNCTION) {
        lua_pop(a.L, 1);
        return;
    }
    lua_pushlstring(a.L, id.data(), id.size());
    lua_pushlstring(a.L, line.data(), line.size());
    Call(a, "on_log_line", 2);
}

uint32_t Host::NameId(const std::string& name, bool field)
{
    const auto it = m_nameIds.find(name);
    if (it != m_nameIds.end())
        return it->second;
    if (field && m_names.size() >= 4096) // (an add-on making up field names as it goes: those are stored as text)
        return UINT32_MAX;
    m_names.push_back(name);
    m_nameIds.emplace(name, static_cast<uint32_t>(m_names.size() - 1));
    return static_cast<uint32_t>(m_names.size() - 1);
}

// Packed fields: per field a u32 name id (UINT32_MAX: a u8 length and the name follow), a kind byte
// (s, n, b) and the value (u32 length + bytes, a double, or one byte).
StoredEvent Host::Pack(const Event& ev)
{
    StoredEvent st;
    st.seq = ev.seq;
    st.topic = NameId(ev.topic, false);
    st.ns = NameId(ev.ns, false);
    st.replayed = ev.replayed;
    auto put = [&](const void* p, size_t n) { st.data.append(static_cast<const char*>(p), n); };
    size_t size = 0;
    for (const auto& f : ev.fields)
        size += 4 + 1 + 1 + f.first.size() + 4 + f.second.s.size() + 8;
    st.data.reserve(size);
    for (const auto& f : ev.fields) {
        const uint32_t id = NameId(f.first, true);
        put(&id, 4);
        if (id == UINT32_MAX) {
            const uint8_t n = static_cast<uint8_t>(std::min<size_t>(f.first.size(), 255));
            put(&n, 1);
            put(f.first.data(), n);
        }
        switch (f.second.kind) {
        case Value::Kind::String: {
            st.data += 's';
            const uint32_t n = static_cast<uint32_t>(f.second.s.size());
            put(&n, 4);
            put(f.second.s.data(), n);
            break;
        }
        case Value::Kind::Number:
            st.data += 'n';
            put(&f.second.n, 8);
            break;
        case Value::Kind::Bool:
            st.data += f.second.b ? 'T' : 'F';
            break;
        }
    }
    st.data.shrink_to_fit();
    return st;
}

void Host::PushFields(lua_State* L, const StoredEvent& ev) const
{
    lua_createtable(L, 0, 4);
    const char* p = ev.data.data();
    const char* end = p + ev.data.size();
    std::string inlineName;
    while (p + 5 <= end) {
        uint32_t id = 0;
        std::memcpy(&id, p, 4);
        p += 4;
        const char* name = nullptr;
        if (id == UINT32_MAX) {
            const uint8_t n = static_cast<uint8_t>(*p++);
            inlineName.assign(p, std::min<size_t>(n, end - p));
            p += n;
            name = inlineName.c_str();
        } else {
            name = id < m_names.size() ? m_names[id].c_str() : "?";
        }
        if (p >= end)
            break;
        const char kind = *p++;
        if (kind == 's' && p + 4 <= end) {
            uint32_t n = 0;
            std::memcpy(&n, p, 4);
            p += 4;
            n = static_cast<uint32_t>(std::min<size_t>(n, end - p));
            lua_pushlstring(L, p, n);
            p += n;
        } else if (kind == 'n' && p + 8 <= end) {
            double d = 0;
            std::memcpy(&d, p, 8);
            p += 8;
            lua_pushnumber(L, d);
        } else if (kind == 'T' || kind == 'F') {
            lua_pushboolean(L, kind == 'T');
        } else {
            break;
        }
        lua_setfield(L, -2, name);
    }
}

void Host::Retain(const StoredEvent& ev)
{
    m_newestSeq[ev.topic] = ev.seq;
    if (const auto it = m_pinned.find(ev.topic); it != m_pinned.end()) { // a newer one of its topic is here now
        m_eventBytes -= sizeof(StoredEvent) + it->second.data.capacity();
        m_pinned.erase(it);
    }
    m_events.push_back(ev);
    m_eventBytes += sizeof(StoredEvent) + ev.data.capacity();
    while (m_eventBytes > kEventBytes && m_events.size() > 1) {
        StoredEvent& old = m_events.front();
        const auto newest = m_newestSeq.find(old.topic);
        if (newest != m_newestSeq.end() && newest->second == old.seq && m_pinned.size() < 256) {
            m_pinnedMaxSeq = std::max(m_pinnedMaxSeq, old.seq);
            m_pinned[old.topic] = std::move(old); // (still counted)
        } else {
            m_eventBytes -= sizeof(StoredEvent) + old.data.capacity();
        }
        m_events.pop_front();
    }
}

void Host::Emit(Addon& from, Event ev)
{
    ev.seq = ++m_eventSeq;
    const StoredEvent st = Pack(ev);
    Retain(st);
    for (auto& a : m_addons) {
        // (one still catching up gets it in turn, from the retained events: see CatchUp)
        if (a.get() == &from || !a->enabled || !a->L || a->catchUp != 0)
            continue;
        if (a->handlers.count(ev.topic))
            DeliverEvent(*a, st, st.replayed);
    }
}

void Host::DeliverEvent(Addon& a, const StoredEvent& ev, bool replaying)
{
    if (!a.L || a.unloadPending || ev.topic >= m_names.size())
        return;
    const std::string topic = m_names[ev.topic]; // (a copy: a handler that emits a new name can move m_names)
    const auto it = a.handlers.find(topic);
    if (it == a.handlers.end())
        return;
    const std::vector<int> refs = it->second; // (a handler could change the list)
    for (int ref : refs) {
        if (!a.L || a.unloadPending)
            return; // an error stopped it
        lua_rawgeti(a.L, LUA_REGISTRYINDEX, ref);
        PushFields(a.L, ev);
        if (replaying)
            SetReplaying(a, true);
        const std::string what = "event " + topic;
        Call(a, what.c_str(), 1);
        if (replaying)
            SetReplaying(a, false);
    }
}

const StoredEvent* Host::NextEvent(uint64_t afterSeq) const
{
    // The pinned ones are all older than the window.
    const StoredEvent* best = nullptr;
    if (afterSeq < m_pinnedMaxSeq) // (past all of them: skip the walk)
        for (const auto& [topic, e] : m_pinned)
            if (e.seq > afterSeq && (!best || e.seq < best->seq))
                best = &e;
    if (best)
        return best;
    const auto it = std::upper_bound(m_events.begin(), m_events.end(), afterSeq, [](uint64_t s, const StoredEvent& e) { return s < e.seq; });
    return it == m_events.end() ? nullptr : &*it;
}

// A slice of an add-on's catching up (until `deadline`): first its followed logs' contents (in 8 KB
// pieces), then every event retained so far, in order; then it's live. Returns true once it is.
bool Host::CatchUp(Addon& a, double deadline)
{
    constexpr uint64_t kPiece = 8 * 1024;
    while (a.L && a.catchUp == 1) {
        bool more = false;
        for (size_t i = 0; i < a.sources.size() && a.L; ++i)
            more |= ReadSource(a, i, kPiece);
        if (!more)
            a.catchUp = 2;
        else if (Now() >= deadline)
            return false;
    }
    for (uint32_t n = 0; a.L && a.catchUp == 2; ++n) {
        // No handlers: nothing to deliver, straight to the end.
        const StoredEvent* next = a.handlers.empty() ? nullptr : NextEvent(a.replaySeq);
        if (!next && !ProvidersLive(a)) {
            // What it builds on is still catching up (its replayed events keep coming): wait for it,
            // so this one doesn't go live on half the history.
            return false;
        }
        if (!next) {
            a.catchUp = 0;
            ++m_hudVersion; // (its wrist lines show again)
            if (!m_demo) {
                char s[160];
                std::snprintf(s, sizeof(s), "add-ons: %s caught up (%.1f s)", a.fileName.c_str(), Now() - a.catchUpStart);
                Log(s);
            }
            break;
        }
        a.replaySeq = next->seq;
        if (next->topic < m_names.size() && a.handlers.count(m_names[next->topic])) {
            const StoredEvent ev = *next; // (a handler can publish, which can move the retained ones)
            DeliverEvent(a, ev, ev.replayed || ev.seq <= a.liveFromSeq);
            if (Now() >= deadline)
                return a.catchUp == 0;
        } else if (n % 512 == 511 && Now() >= deadline) {
            return false;
        }
    }
    return a.catchUp == 0;
}

bool Host::ProvidersLive(const Addon& a) const
{
    for (const std::string& ns : a.needs)
        for (const auto& p : m_addons)
            if (p.get() != &a && p->L && p->catchUp != 0 && std::find(p->provides.begin(), p->provides.end(), ns) != p->provides.end())
                return false;
    return true;
}

bool Host::Provided(const std::string& ns, const Addon* except) const
{
    for (const auto& a : m_addons)
        if (a.get() != except && a->enabled && a->L && std::find(a->provides.begin(), a->provides.end(), ns) != a->provides.end())
            return true;
    return false;
}

// Add-ons that need a namespace nobody provides stop (and say so on their card); when something provides
// it again they start, with everything replayed.
void Host::ResolveDependencies()
{
    if (m_resolving)
        return;
    m_resolving = true;
    for (int pass = 0, changed = 1; changed && pass < 8; ++pass) {
        changed = 0;
        for (auto& up : m_addons) {
            Addon& a = *up;
            if (!a.enabled)
                continue;
            std::string missing;
            for (const std::string& ns : a.needs)
                if (!Provided(ns, &a)) {
                    missing = ns;
                    break;
                }
            if (a.L && !missing.empty()) {
                Unload(a);
                a.waiting = missing;
                changed = 1;
            } else if (!a.L && !a.waiting.empty() && missing.empty()) {
                a.waiting.clear();
                Load(a);
                changed = 1;
            } else if (!a.L && !a.waiting.empty()) {
                a.waiting = missing;
            }
        }
    }
    m_resolving = false;
}

std::vector<std::string> Host::SourceStatus() const
{
    std::vector<std::string> out;
    for (const auto& a : m_addons)
        if (a->enabled && (a->L || m_demo))
            for (const LogSource& s : a->sources)
                out.push_back(s.label + ": " + (s.fileName.empty() ? "waiting for a log file (start the game)" : "following " + s.fileName));
    return out;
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
        l.raw = line;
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

static fs::path SourceFolder(const LogSource& s)
{
    const KNOWNFOLDERID* id = &FOLDERID_LocalAppDataLow;
    if (s.root == "localappdata")
        id = &FOLDERID_LocalAppData;
    else if (s.root == "appdata")
        id = &FOLDERID_RoamingAppData;
    else if (s.root == "documents")
        id = &FOLDERID_Documents;
    // Testing: FVR_LOGS_ROOT=<folder> stands in for every root, so a test can follow a copy of a log.
    wchar_t over[1024]{};
    if (const DWORD n = GetEnvironmentVariableW(L"FVR_LOGS_ROOT", over, 1024); n > 0 && n < 1024)
        return fs::path(over) / fs::path(s.dir);
    return KnownFolder(*id) / fs::path(s.dir);
}

// Follows one log: the newest file matching its pattern. The first time, what's in the file is delivered
// (with fvr.replaying on); after that, what's new, and a newer file is read from its start. At most
// `maxBytes` at a time: returns true if more is waiting.
bool Host::ReadSource(Addon& a, size_t index, uint64_t maxBytes)
{
    std::error_code ec;
    const fs::path dir = SourceFolder(a.sources[index]);
    const std::string pattern = a.sources[index].pattern;
    fs::path newest;
    fs::file_time_type newestTime{};
    // Catching up: finish the file it started on (no folder listing per piece; a newer file VRChat started
    // meanwhile is then found live, as new).
    if (a.catchUp == 1 && !a.sources[index].file.empty())
        newest = a.sources[index].file;
    else for (const auto& e : fs::directory_iterator(dir, ec)) {
        if (!Api::WildMatch(pattern, PathText(e.path().filename())))
            continue;
        const auto t = e.last_write_time(ec);
        if (newest.empty() || t > newestTime) {
            newest = e.path();
            newestTime = t;
        }
    }
    if (newest.empty())
        return false;
    const uint64_t size = fs::file_size(newest, ec);
    if (ec)
        return false;
    LogSource* src = &a.sources[index];
    const std::string id = src->id;
    if (newest != src->file) {
        const bool first = src->file.empty();
        src->file = newest;
        src->fileName = PathText(newest.filename());
        src->partial.clear();
        src->offset = 0;
        Log("add-ons: " + a.fileName + " is reading " + src->fileName);
        if (a.L && RawGlobal(a.L, "on_log_file") == LUA_TFUNCTION) {
            lua_pushlstring(a.L, id.data(), id.size());
            lua_pushlstring(a.L, src->fileName.data(), src->fileName.size());
            if (!Call(a, "on_log_file", 2))
                return false;
        } else if (a.L) {
            lua_pop(a.L, 1);
        }
        if (index >= a.sources.size())
            return false;
        src = &a.sources[index];
        // The first file's contents up to its current end are what happened before (replayed); a newer
        // file found later is new.
        src->replayEnd = first ? size : 0;
    }
    if (size < src->offset) {
        src->offset = src->replayEnd = 0; // replaced: all of it is new
        src->partial.clear();
    }
    if (size == src->offset)
        return false;
    std::string chunk(static_cast<size_t>(std::min(size - src->offset, maxBytes)), '\0');
    {
        std::ifstream f(src->file, std::ios::binary);
        f.seekg(static_cast<std::streamoff>(src->offset));
        f.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        chunk.resize(static_cast<size_t>(f.gcount()));
    }
    if (chunk.empty())
        return false;
    const uint64_t textStart = src->offset - src->partial.size(); // (where `text` starts in the file)
    src->offset += chunk.size();
    const bool more = src->offset < size;
    const uint64_t replayEnd = src->replayEnd;
    std::string text = src->partial + chunk;
    src->partial.clear();
    size_t start = 0;
    bool replaying = false;
    while (start < text.size() && a.L) {
        const size_t nl = text.find('\n', start);
        if (nl == std::string::npos) {
            if (index < a.sources.size())
                a.sources[index].partial = text.substr(start);
            break;
        }
        std::string line = text.substr(start, nl - start);
        start = nl + 1;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty())
            continue;
        const bool old = textStart + start <= replayEnd;
        if (old != replaying) {
            replaying = old;
            SetReplaying(a, old);
        }
        DeliverLine(a, id, line);
    }
    if (replaying)
        SetReplaying(a, false);
    return more && a.L && index < a.sources.size();
}

void Host::ReadSources()
{
    m_lastLogPoll = Now();
    for (auto& a : m_addons)
        if (a->enabled && a->L && a->catchUp == 0) // (one catching up reads its logs in CatchUp)
            for (size_t i = 0; i < a->sources.size() && a->L; ++i)
                ReadSource(*a, i);
}

void Host::Update()
{
    if (m_demo)
        return; // fake add-ons for screenshots: nothing to scan or run
    const double now = Now();
    if (now - m_lastScan > 1.0)
        Scan(); // new, changed or removed files
    if (now - m_lastLogPoll > 0.25)
        ReadSources();
    // Add-ons that just loaded catch up a slice at a time: about a quarter of the time since the last
    // Update (2-12 ms), shared between them, so the panel and the wrist keep moving meanwhile.
    {
        const double since = m_lastUpdate > 0 ? now - m_lastUpdate : 0.016;
        m_lastUpdate = now;
        std::vector<Addon*> catching;
        for (auto& a : m_addons)
            if (a->enabled && a->L && a->catchUp != 0)
                catching.push_back(a.get());
        if (!catching.empty()) {
            // Each gets an even share of what is left, so time one doesn't use (one waiting for the add-on
            // it builds on returns at once) goes to the others.
            const double end = Now() + std::clamp(since * 0.25, 0.002, 0.012);
            for (int pass = 0; pass < 4 && Now() < end; ++pass) { // (more passes while time is left over)
                bool worked = false;
                for (size_t i = 0; i < catching.size(); ++i) {
                    Addon* a = catching[i];
                    const double left = end - Now();
                    if (left <= 0)
                        break;
                    if (!a->L || a->catchUp == 0)
                        continue;
                    const double t0 = Now();
                    CatchUp(*a, t0 + left / static_cast<double>(catching.size() - i));
                    worked |= Now() - t0 > 0.0002;
                }
                if (!worked)
                    break;
            }
        }
    }
    for (auto& [addon, id] : std::exchange(m_evicted, {})) // panels a newer one pushed out
        for (auto& a : m_addons) {
            if (a.get() != addon || !a->L || !a->enabled)
                continue;
            if (RawGlobal(a->L, "on_panel_closed") == LUA_TFUNCTION) {
                lua_pushlstring(a->L, id.data(), id.size());
                Call(*a, "on_panel_closed", 1);
            } else {
                lua_pop(a->L, 1);
            }
        }
    TakeOscCopy();
    if (now - m_lastTick >= 0.1) {
        const double dt = m_lastTick > 0 ? std::min(now - m_lastTick, 1.0) : 0.1;
        m_lastTick = now;
        for (auto& a : m_addons) {
            if (!a->enabled || !a->L || a->catchUp != 0) // (not before it has caught up)
                continue;
            if (RawGlobal(a->L, "on_update") == LUA_TFUNCTION) {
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
    a.waiting.clear();
    if (enabled)
        Load(a);
    else
        Unload(a);
    ResolveDependencies();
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
        if (a->enabled && a->catchUp == 0 && !a->hud.empty()) // (WristContent leaves out ones catching up)
            return true;
    return false;
}

void Host::TestRun(const fs::path& folder, const fs::path& vrchatLog, double until)
{
    m_folder = folder;
    m_demo = true; // no live log reading
    const double started = Now();
    LogLine last;
    const auto lines = ParseLines(ReadFile(vrchatLog), &last, nullptr);
    if (lines.empty()) {
        Log("no lines in " + PathText(vrchatLog));
        return;
    }
    m_testClock = lines.front().time;
    Scan();
    for (const auto& a : m_addons)
        Log("loaded " + a->fileName + (a->error.empty() ? "" : ": " + a->error));
    auto report = [&](double t) {
        for (const NotifyPost& p : m_posts) { // what would arrive in the notification list (a test: the text is shown)
            char at[32];
            const time_t pt = static_cast<time_t>(p.time > 0 ? p.time : t);
            std::strftime(at, sizeof(at), "%H:%M:%S", std::localtime(&pt));
            Log(std::string(at) + "  notify [" + p.kind + (p.problem ? ", problem" : "") + "] " + p.title + (p.body.empty() ? "" : " | " + p.body) +
                (p.key.empty() ? "" : "  {" + p.key + "}"));
        }
        m_posts.clear();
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
            if (a->L && RawGlobal(a->L, "on_update") == LUA_TFUNCTION) {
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
        // The raw line goes to every add-on that follows a log, as if it had been read from the file.
        for (auto& a : m_addons)
            for (size_t i = 0; i < a->sources.size() && a->enabled && a->L; ++i)
                DeliverLine(*a, a->sources[i].id, line.raw);
        report(line.time);
    }
    if (until > 0)
        tick(until); // the wrist exactly as it was then (fvr.time() stays there)
    for (const auto& a : m_addons)
        if (!a->error.empty())
            Log(a->fileName + " stopped: " + a->error);
    // FVR_TEST_TIMING=1: what the run cost, how much the event log holds, and what catching one
    // add-on up on it would cost (as when it loads mid-session). Not in the usual output: the
    // numbers change from run to run.
    if (std::getenv("FVR_TEST_TIMING")) {
        const double ranMs = (Now() - started) * 1000.0;
        char s[200];
        std::snprintf(s, sizeof(s), "timing: %zu lines in %.0f ms; event log %zu events + %zu pinned, ~%.1f MB", lines.size(), ranMs,
            m_events.size(), m_pinned.size(), m_eventBytes / 1048576.0);
        Log(s);
        for (auto& a : m_addons) {
            if (!a->L || a->handlers.empty())
                continue;
            const double t0 = Now();
            a->catchUp = 2;
            a->replaySeq = 0;
            CatchUp(*a, 1e300);
            std::snprintf(s, sizeof(s), "timing: replaying the event log to %s: %.0f ms", a->fileName.c_str(), (Now() - t0) * 1000.0);
            Log(s);
        }
        m_posts.clear();
    }
}

void Host::FillDemo()
{
    m_demo = true;
    m_folder = "C:\\Users\\you\\Documents\\FragmentsVR\\Add-ons";
    auto a = std::make_unique<Addon>();
    a->fileName = "slashco.lua";
    a->name = "SlashCo";
    a->description = "Round timer and the round's special items, on your wrist, plus your health.";
    a->version = "2.0";
    HudLine items{ "", 0.7f, 0xF5BE4F, "chips" };
    items.chips = { "The Rock", "The Baby \xC3\x97" "2", "Deathward", "Airport Jungle Juice" };
    HudLine health{ "Health 8", 0.8f, 0x8AC087, "badge" }; // as slashco.lua shows it (SlashCo's 'stable' color)
    LogSource demoLog;
    demoLog.id = "vrchat";
    demoLog.label = "VRChat";
    demoLog.fileName = "output_log_2026-11-28_21-48-20.txt";
    a->sources.push_back(demoLog);
    a->hud = { { "SlashCo round", 0.75f, 0, "label" }, { "7:42", 2.6f, 0 }, health, items };
    m_addons.push_back(std::move(a));
    auto b = std::make_unique<Addon>();
    b->fileName = "my_test.lua";
    b->name = "my_test";
    b->error = "my_test.lua:12: attempt to call a nil value (global 'hud_set') (in event vrchat.log)";
    m_addons.push_back(std::move(b));
    {   // An add-on with settings and general notifications (its settings open with FVR_SHOT_ADDON_SETTINGS=1).
        auto d = std::make_unique<Addon>();
        d->fileName = "battery.lua";
        d->name = "Battery";
        d->version = "1.0";
        d->description = "A notification when your headset, a controller or a tracker runs low. Each kind of device has its own level: open Settings.";
        d->notifying = d->notifyGeneral = true;
        const std::vector<std::pair<std::string, std::string>> levels = { { "Off", "n0" }, { "10%", "n10" }, { "15%", "n15" }, { "20%", "n20" },
            { "30%", "n30" }, { "40%", "n40" } };
        d->settings = { { "headset", "Headset", "Warn when the headset gets this low.", false, levels, "n30", "n30" },
            { "controller", "Controllers", "Each controller on its own.", false, levels, "n30", "n30" },
            { "tracker", "Full body trackers", "Each tracker on its own (SlimeVR, Vive trackers...).", false, levels, "n15", "n15" },
            { "last", "Last warning at 5%", "Once more, just before it turns off.", true, {}, "b1", "b1" } };
        m_addons.insert(m_addons.begin(), std::move(d));
    }
    if (const char* which = std::getenv("FVR_SHOT_ADDON_SETTINGS"); which && std::string(which) == "stems") { // folder and button settings
        auto d = std::make_unique<Addon>();
        d->fileName = "reactive_slashco.lua";
        d->name = "ReactiveSlashCo";
        d->version = "1.0";
        d->description = "Your own song, in stems, building up as your health drops in SlashCo.";
        AddonSetting song;
        song.id = "song";
        song.label = "Song";
        song.detail = "The folder with the song's stems: files named Drums, Bass, Other and Vocals.";
        song.folder = true;
        song.value = "sC:\\Music\\My Song (4 stems)";
        song.note = "Found Drums, Bass, Other, Vocals";
        AddonSetting volume;
        volume.id = "volume";
        volume.label = "Volume";
        volume.options = { { "10%", "n0.1" }, { "20%", "n0.2" }, { "35%", "n0.35" }, { "50%", "n0.5" }, { "75%", "n0.75" }, { "100%", "n1" } };
        volume.value = "n0.5";
        AddonSetting test;
        test.id = "try";
        test.label = "Try it";
        test.detail = "Plays that mix for 20 seconds.";
        test.options = { { "Scathed", "sscathed" }, { "Hurt", "shurt" }, { "Critical", "scritical" }, { "Stop", "sstop" } };
        test.buttons = true;
        AddonSetting on;
        on.id = "boost_on";
        on.label = "Your song during boosts";
        on.detail = "When you use a Balkan Boost or Rascal Rage: plays the song below and mutes VRChat, voices too, while the boost's own is loud (0:32 to 2:42).";
        on.toggle = true;
        on.value = "b1";
        AddonSetting boost = song;
        boost.id = "boost_song";
        boost.label = "Boost song";
        boost.detail = "Line it up yourself: 0:00 is when you use it, the drop is at 0:32, it ends at 2:42.";
        boost.file = true;
        boost.value = "sC:\\Music\\My boost song.mp3";
        boost.note = "2:45 long";
        AddonSetting boostVolume = volume;
        boostVolume.id = "boost_volume";
        boostVolume.label = "Boost song volume";
        AddonSetting hear = test;
        hear.id = "boost_try";
        hear.label = "Try the boost song";
        hear.detail = "The start, just before the drop, or the ending.";
        hear.options = { { "Start", "n0" }, { "Drop", "n27" }, { "Ending", "n152" }, { "Stop", "n-1" } };
        d->settings = { song, volume, test, on, boost, boostVolume, hear };
        m_addons.insert(m_addons.begin(), std::move(d));
    }
    auto c = std::make_unique<Addon>();
    c->fileName = "world_clock.lua";
    c->name = "World clock";
    c->description = "How long you've been in the current world.";
    c->enabled = false;
    m_addons.push_back(std::move(c));
    ++m_hudVersion;
}

} // namespace addons
