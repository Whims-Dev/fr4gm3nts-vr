// The panel's connection to the driver: settings, stats and commands over SteamVR's driver debug channel.
#pragma once

#include "system_probe.h"

#include <openvr.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace panel {

struct SettingRow
{
    std::string key, group, label, unit, kind, description;
    float min = 0, max = 1, value = 0, defaultValue = 0;
    bool live = true;
    bool pending = false; // restart-only and changed since SteamVR started
};

// Talks to the driver on its own thread, so the panel's drawing never waits on SteamVR.
// The UI works on its own copy of the settings and calls Sync() to pick up new data.
// The driver's numbers by name. std::less<> lets find() take a const char* without making a std::string each time.
using StatMap = std::map<std::string, std::string, std::less<>>;

class DriverLink
{
public:
    void Start()
    {
        m_running = true;
        m_thread = std::thread([this] { Worker(); });
    }
    void Stop()
    {
        m_running = false;
        if (m_thread.joinable())
            m_thread.join();
    }
    void SetWanted(bool wanted) { m_wanted = wanted; }
    void SetLevelsWanted(bool wanted) { m_levelsWanted = wanted; } // audio meters (Audio page open)

    // Copies the latest data into the UI fields. True if anything but the audio levels changed; those (20 a second
    // while wanted: meters, the watch's mic glow) set levelsChanged instead, so they don't redraw the whole panel.
    bool Sync()
    {
        std::lock_guard l(m_mutex);
        levelsChanged = m_levelsVersion != m_syncedLevelsVersion;
        if (levelsChanged) {
            m_syncedLevelsVersion = m_levelsVersion;
            levels = m_levels;
        }
        if (m_version == m_syncedVersion)
            return false;
        m_syncedVersion = m_version;
        ++syncs;
        connected = m_connected;
        stats = m_stats;
        statsVersion = m_statsVersion;
        system = m_system;
        if (!m_lastError.empty())
            lastError = m_lastError;
        std::vector<SettingRow> rows = m_settings;
        for (SettingRow& r : rows) {
            const bool pending = m_pending.count(r.key) != 0;
            for (const SettingRow& old : settings) {
                if (old.key == r.key && (old.key == editing || pending))
                    r.value = old.value; // keep what the user is dragging / just sent
            }
        }
        settings = std::move(rows);
        return true;
    }

    // Sends a driver command ("restart", "tune start") on the worker thread.
    void Command(const std::string& cmd)
    {
        std::lock_guard l(m_mutex);
        m_commands.push_back(cmd);
    }

    void Set(const SettingRow& r)
    {
        std::lock_guard l(m_mutex);
        m_pending[r.key] = r.value;
    }

    const std::string& Stat(const char* key) const // (no string built per lookup: StatMap compares with the key as it is)
    {
        static const std::string none;
        auto it = stats.find(key);
        return it == stats.end() ? none : it->second;
    }
    float StatF(const char* key) const { return std::strtof(Stat(key).c_str(), nullptr); }
    float Level(const char* key) const // dBFS, -100 = silent / unknown
    {
        auto it = levels.find(key);
        return it == levels.end() ? -100.0f : std::strtof(it->second.c_str(), nullptr);
    }
    bool StatB(const char* key) const { return Stat(key) == "1"; }

    // The driver's Quest app update state ("", "sending", "sent <code>", "failed"): any thread,
    // kept fresh every few seconds even while the panel is hidden (for the "update ready" pop-up).
    std::string QuestAppUpdate()
    {
        std::lock_guard l(m_mutex);
        return m_appUpdate;
    }

    // UI-side copies (UI thread only).
    std::vector<SettingRow> settings;
    StatMap stats;
    StatMap levels;
    bool levelsChanged = false; // the last Sync brought new levels
    SystemSnapshot system; // CPU / RAM / GPU / VRAM, refreshed every 2 s
    std::string lastError;
    bool connected = false;
    std::string editing;
    uint64_t syncs = 0; // bumps whenever new data arrives
    uint64_t statsVersion = 0; // bumps only when `stats` is refreshed (~2x a second)

private:
    static bool Request(const std::string& request, std::string* reply)
    {
        vr::IVRDebug* debug = vr::VRDebug();
        if (!debug)
            return false;
        thread_local std::vector<char> buf(32 * 1024); // (kept: asked for up to 20 times a second)
        buf[0] = 0; // (an empty reply if the driver writes nothing)
        debug->DriverDebugRequest(vr::k_unTrackedDeviceIndex_Hmd, request.c_str(), buf.data(), static_cast<uint32_t>(buf.size()));
        buf.back() = 0; // (ends inside the buffer whatever came back)
        *reply = buf.data();
        return true;
    }

    static std::string StatOf(const StatMap& m, const char* key)
    {
        auto it = m.find(key);
        return it == m.end() ? std::string() : it->second;
    }

    static std::vector<SettingRow> ParseSettings(const std::string& text)
    {
        std::vector<SettingRow> rows;
        std::istringstream in(text);
        std::string line;
        while (std::getline(in, line)) {
            std::vector<std::string> f;
            std::stringstream ls(line);
            std::string part;
            while (std::getline(ls, part, '|'))
                f.push_back(part);
            if (f.size() < 10)
                continue;
            SettingRow r;
            r.key = f[0]; r.group = f[1]; r.label = f[2]; r.unit = f[3]; r.kind = f[4];
            r.min = std::strtof(f[5].c_str(), nullptr);
            r.max = std::strtof(f[6].c_str(), nullptr);
            r.value = std::strtof(f[7].c_str(), nullptr);
            r.live = f[8] == "1";
            r.defaultValue = std::strtof(f[9].c_str(), nullptr);
            if (f.size() > 10)
                r.description = f[10];
            if (f.size() > 11)
                r.pending = f[11] == "1";
            rows.push_back(r);
        }
        return rows;
    }

    static StatMap ParseStats(const std::string& text)
    {
        StatMap m;
        std::istringstream in(text);
        std::string line;
        while (std::getline(in, line)) {
            const size_t eq = line.find('=');
            if (eq != std::string::npos)
                m[line.substr(0, eq)] = line.substr(eq + 1);
        }
        return m;
    }

    void Worker()
    {
        auto lastRefresh = std::chrono::steady_clock::now() - std::chrono::seconds(10);
        auto lastLevels = lastRefresh;
        auto lastSystem = lastRefresh;
        SystemProbe probe;
        while (m_running) {
            std::map<std::string, float> pending;
            std::vector<std::string> commands;
            {
                std::lock_guard l(m_mutex);
                pending.swap(m_pending);
                commands.swap(m_commands);
            }
            for (const std::string& c : commands) {
                std::string reply;
                Request(c, &reply);
                if (reply.rfind("error", 0) == 0) {
                    std::lock_guard l(m_mutex);
                    m_lastError = reply;
                }
            }
            std::string error;
            for (const auto& [key, value] : pending) {
                char req[256];
                snprintf(req, sizeof(req), "set %s %g", key.c_str(), value);
                std::string reply;
                Request(req, &reply);
                if (reply.rfind("error", 0) == 0)
                    error = reply;
            }
            const auto now = std::chrono::steady_clock::now();
            // (also while the watch is in view: its mic button shows the mic setting)
            if (!pending.empty() || !commands.empty() || ((m_wanted || m_levelsWanted) && now - lastRefresh > std::chrono::milliseconds(500))) {
                lastRefresh = now;
                std::string text, statsText; // not `stats`: that member belongs to the UI thread
                const bool ok = Request("settings", &text) && text.find('|') != std::string::npos;
                std::vector<SettingRow> rows = ok ? ParseSettings(text) : std::vector<SettingRow>{};
                Request("stats", &statsText);
                std::lock_guard l(m_mutex);
                m_connected = ok;
                if (ok)
                    m_settings = std::move(rows);
                m_stats = ParseStats(statsText);
                m_appUpdate = StatOf(m_stats, "questAppUpdate");
                ++m_statsVersion;
                if (!error.empty())
                    m_lastError = error;
                ++m_version;
            } else if (now - lastRefresh > std::chrono::seconds(5)) {
                // Hidden: only the app update state, and no UI refresh (m_version stays).
                lastRefresh = now;
                std::string statsText;
                Request("stats", &statsText);
                const std::string update = StatOf(ParseStats(statsText), "questAppUpdate");
                std::lock_guard l(m_mutex);
                m_appUpdate = update;
            }
            if (m_wanted && now - lastSystem > std::chrono::seconds(2)) {
                lastSystem = now;
                SystemSnapshot snap = probe.Read(); // tens of ms, on this thread only
                std::lock_guard l(m_mutex);
                m_system = std::move(snap);
                ++m_version;
            }
            if (m_levelsWanted && now - lastLevels > std::chrono::milliseconds(50)) {
                lastLevels = now;
                std::string text;
                Request("levels", &text);
                std::lock_guard l(m_mutex);
                m_levels = ParseStats(text);
                ++m_levelsVersion;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
    }

    std::thread m_thread;
    std::atomic<bool> m_running{ false };
    std::atomic<bool> m_wanted{ false };
    std::atomic<bool> m_levelsWanted{ false };
    std::mutex m_mutex;
    std::map<std::string, float> m_pending;
    std::vector<SettingRow> m_settings;
    StatMap m_stats;
    StatMap m_levels;
    SystemSnapshot m_system;
    std::vector<std::string> m_commands;
    uint64_t m_statsVersion = 0;
    std::string m_appUpdate; // questAppUpdate from the last stats request
    std::string m_lastError;
    bool m_connected = false;
    uint64_t m_version = 0;
    uint64_t m_syncedVersion = 0;
    uint64_t m_levelsVersion = 0, m_syncedLevelsVersion = 0;
};

} // namespace panel
