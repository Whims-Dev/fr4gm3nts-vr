#pragma once
// Notifications (the Notifications tab, and later the pop-ups in front of you): one store that
// sources feed and the panel reads. Sources: Windows (what pops up on the desktop, read with
// Windows' notification listener, polled once a second) and Apps (XSOverlay's notification port,
// UDP 127.0.0.1:42069: VRCX, Vencord and others send there). Add-ons come later (notify.post).
//
// Privacy: message text stays in memory. Nothing here writes it to disk or to the log.
// (Not "notify": that's the desktop warning helper, notify.h.)

#include <atomic>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace alerts {

enum class Source { Windows = 0, Apps = 1, Addon = 2 };
enum class Tone { Info = 0, Problem = 1 };

struct Alert
{
    uint64_t id = 0;
    Source source = Source::Windows;
    std::string app;           // "Discord", "VRCX"; for an add-on, its name
    std::string title, body;   // UTF-8
    std::string detail;        // a raw line, shown small (add-ons); empty for most
    std::string key;           // repeats with the same key merge (count goes up)
    Tone tone = Tone::Info;
    int64_t time = 0;          // Unix seconds, when it (last) arrived
    int count = 1;
    bool read = false;
    bool history = false;      // was already there when we started looking: never pops up
    bool quiet = false;        // its kind is set to list only: never pops up
    std::string addonFile, kind; // add-ons: which one ("vrchat_notify.lua") and the kind it posted
    std::string icon;          // a picture for its tile (UTF-8 path): the sender's avatar (Discord); empty: the letter
};

// How a source is doing, for the tab.
struct SourceState
{
    enum Kind { Off, Starting, Ok, Denied, Busy, Failed } kind = Off;
    std::string text; // "Allowed", "In use by XSOverlay", ...
};

struct Settings
{
    bool windows = true;   // read Windows notifications
    bool apps = true;      // listen on XSOverlay's port
    bool hideText = false; // lists show who it's from, not what they said
    bool popup = true;     // new ones pop up in front of you (in VR)
    bool quietBusy = true; // pop-ups wait while an add-on says you're busy (notify.busy)
    bool eyes = true;      // eye tracking: pop-ups wait at the top left, open with a look, buttons by look + trigger
    bool voiceInView = false; // Discord voice: who's talking shows at the top right of your view (else only the watch's Voice card)
    bool eyesFollow = true; // with eyes: the pop-up stays at the top left of your view as you turn (head-locked)
    std::map<std::string, bool> addonOn;   // add-on file -> its notifications are wanted (the bell on the Add-ons page; default off)
    std::map<std::string, bool> kindPopup; // "<add-on file>/<kind>" -> pops up (set on the page; else the add-on's default)
    std::map<std::string, int64_t> mutedUntil; // app -> Unix seconds
};

class Store
{
public:
    ~Store();
    // Loads notifications.ini from `folder` (the add-ons folder, like wrist.ini) and starts the sources.
    void Start(const std::filesystem::path& folder);
    void Stop();
    // Main thread: takes in what the sources found. True when the list or a source's state changed.
    bool Update();

    uint64_t Version() const { return m_version; }
    const std::deque<Alert>& List() const { return m_list; } // newest first
    int Unread() const;
    SourceState State(Source s) const;

    const Settings& Get() const { return m_settings; }
    void Set(const Settings& s); // saves, starts/stops sources
    void Mute(const std::string& app, int minutes);
    void Unmute(const std::string& app);
    bool Muted(const std::string& app) const;

    void MarkAllRead();
    void MarkRead(uint64_t id);
    const Alert* Find(uint64_t id) const;
    // New ones that should pop up in front of you, oldest first, since the last call: not history,
    // not muted (a repeat merging into one counts again). Empty while pop-ups are off.
    std::vector<uint64_t> TakeFresh();
    void Clear();
    void Remove(uint64_t id);

    // Any thread: a source (or an add-on) hands one over.
    void Post(Alert a);
    // An add-on's notify.post (main thread): its kind's pop-up choice decides whether it may pop up.
    void PostFromAddon(const std::string& file, const std::string& name, const std::string& kind, bool kindDefault, const std::string& title,
        const std::string& body, const std::string& detail, const std::string& key, bool problem, int64_t time, bool replayed, bool noPopup = false);
    bool KindPopup(const std::string& file, const std::string& kind, bool kindDefault) const;
    bool AddonOn(const std::string& file) const;
    void SetAddonOn(const std::string& file, bool on);
    void SetKindPopup(const std::string& file, const std::string& kind, bool on);    // Screenshots: a believable list, no sources started; a source shown in some state.
    void Demo();
    void ShotState(Source s, SourceState::Kind k, const char* text) { SetState(s, k, text); }

private:
    uint64_t Merge(Alert a); // the id it went into
    void Save() const;
    void StartWindows();
    void StartApps();
    void StopWindows();
    void StopApps();
    void SetState(Source s, SourceState::Kind k, std::string text);

    std::filesystem::path m_folder;
    Settings m_settings;
    std::deque<Alert> m_list;
    std::vector<uint64_t> m_fresh;
    uint64_t m_version = 1, m_nextId = 1;

    mutable std::mutex m_mutex; // guards the fields below (sources write them)
    std::vector<Alert> m_incoming;
    SourceState m_state[3];
    bool m_stateChanged = false;

    std::thread m_windows, m_apps;
    std::atomic<bool> m_windowsRun{ false }, m_appsRun{ false };
};

// "now", "4 min", "1 h", "yesterday", "3 Dec"
std::string Ago(int64_t time, int64_t now);
// The first link to a picture in `text` ("https://..." ending .png .jpg .jpeg .gif .webp .bmp, a Discord
// attachment that isn't a video, or a Tenor / Giphy / KLIPY GIF page), with where it sits in `text` (at, length);
// empty when there's none.
// The pop-up shows it as the picture once you open it.
std::string ImageLink(const std::string& text, size_t* at = nullptr, size_t* length = nullptr);

} // namespace alerts
