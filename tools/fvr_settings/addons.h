#pragma once

// Add-ons: small Lua scripts that react to what happens in VRChat (its log file) and
// show a few lines on the wrist display. They live in Documents\FragmentsVR\Add-ons as
// .lua files; see addons/README.md for the API. Everything here runs on the panel's
// main thread.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

struct lua_State;
namespace stems { class Player; }
class AppVolume;
class OscCopy;

namespace addons {

// Remembers that `file` in the add-ons folder holds exactly this content (so a newer bundled copy may replace it).
void RecordInstalledHash(const std::filesystem::path& folder, const std::string& file, const std::string& sha256);

// One line on the wrist display.
struct HudLine
{
    std::string text;
    float size = 1.0f;   // 1 = normal, 2 = twice as big
    uint32_t color = 0;  // 0xRRGGBB, 0 = default text color
    std::string style;   // "" (plain), "label", "badge", "chips", "meter", "button" or "item" (see addons/README.md)
    std::vector<std::string> chips; // style "chips"
    float value = 0, max = 0, change = 0; // style "meter": filled, out of, just gained (+) / lost (-)
    std::string id;      // style "button": passed to the add-on's on_button(id) when pressed
    std::string right;   // style "item": text at the row's right end
    std::string icon;    // style "item": "+", "-" or a short symbol in a dot at its left

    bool operator==(const HudLine& o) const
    {
        return text == o.text && size == o.size && color == o.color && style == o.style && chips == o.chips &&
            value == o.value && max == o.max && change == o.change && id == o.id && right == o.right && icon == o.icon;
    }
};

// A button an add-on puts on the watch (watch.buttons; dock.h).
struct WatchButton
{
    std::string id;     // passed to the add-on's on_button(id) when pressed
    std::string icon;   // up to 3 characters, drawn on the button
    uint32_t color = 0; // 0xRRGGBB, 0 = default
    bool dim = false;   // grayed out (still pressable)
    bool active = false; // lit up
    bool enabled = true; // false: grayed out and not pressable
    bool more = false;   // starts on the Buttons card only (behind the dots), not as a favorite; the user can still star it
    std::string name;    // on the Buttons card and when pointed at ("" = the add-on's name)
    std::string info;    // the live line under it on the Buttons card

    bool operator==(const WatchButton& o) const
    {
        return id == o.id && icon == o.icon && color == o.color && dim == o.dim && active == o.active && enabled == o.enabled && more == o.more &&
               name == o.name && info == o.info;
    }
};

// One open add-on panel.
struct Panel
{
    std::string id;     // "" unless the add-on opens several (panel.show's third argument)
    std::string title;
    std::vector<HudLine> lines;
    int slot = 0;       // which of the watch's panel cards shows it
    uint64_t openedAt = 0;
};

// A value in an event's payload: a string, number or boolean (events carry flat tables of these).
struct Value
{
    enum class Kind { String, Number, Bool } kind = Kind::String;
    std::string s;
    double n = 0;
    bool b = false;
};

// Something an add-on published with events.emit (see addons/README.md, "Add-ons that talk to each other").
struct Event
{
    uint64_t seq = 0;
    std::string topic;                           // "vrchat.world"
    std::string ns;                              // "vrchat": the namespace the publisher provides
    std::vector<std::pair<std::string, Value>> fields;
    bool replayed = false;                       // published while the publisher was catching up on old log lines
};

// An event as the host keeps it (Host::m_events): names interned and the fields packed into one string,
// so a long VRChat session's hundreds of thousands of log events take a fraction of the memory.
struct StoredEvent
{
    uint64_t seq = 0;
    uint32_t topic = 0, ns = 0; // Host::m_names
    bool replayed = false;
    std::string data;           // per field: name, kind, value (Host::Pack)
};

// A log file an add-on follows (logs.follow): the newest file in a folder matching a pattern, read as it grows.
struct LogSource
{
    std::string id, label;
    std::string root, dir, pattern;              // known folder alias, sub folder, "output_log_*.txt"
    std::filesystem::path file;                  // the file being followed now
    std::string fileName;
    uint64_t offset = 0;
    std::string partial;                         // an unfinished last line
    uint64_t replayEnd = 0;                      // lines ending at or before this were in the file when it loaded (fvr.replaying)
};

// Notifications from add-ons (notify.*, see addons/README.md): the kinds an add-on posts (each gets a
// "pop up in front of me" switch on the Notifications page), and one posted notification.
// A SteamVR device, as fvr.devices() gives it to add-ons.
struct DeviceInfo
{
    std::string kind;   // "headset", "controller", "tracker"
    std::string role;   // controllers "left" / "right"; trackers "hips", "chest", "left_foot", "left_knee", ... ("" unknown)
    std::string model;  // e.g. "SlimeVR Tracker", "Meta Quest Pro"
    std::string id;     // its serial (stable across restarts: tells trackers apart)
    float battery = -1; // 0..1, -1 = doesn't report one
    bool charging = false;
    bool tracking = false; // its position is good right now
};

// One of an add-on's settings (settings.define), shown on its row on the Add-ons page. Values are
// kept encoded: "b1" / "b0" (true / false), "n<number>", "s<text>".
struct AddonSetting
{
    std::string id, label, detail;
    bool toggle = false; // a switch; else a row of choices
    std::vector<std::pair<std::string, std::string>> options; // choices: label, encoded value
    std::string def, value;
    // kind = "folder": a folder the user picks on the Files card; value "s<path>" ("s" = none yet). The
    // script only ever sees its name. kind = "buttons": options are buttons to press, nothing is kept.
    // kind = "file": `folder`, but it's one sound file that's picked (`file` is set too).
    bool folder = false, buttons = false, file = false;
    // guide = { { "0:32", "The drop" }, ... } (folder and file settings): a Guide button beside the other one
    // opens these under it, the first part in bold.
    std::vector<std::pair<std::string, std::string>> guide;
    std::string note; // settings.note: a line under it ("Found Drums, Bass")
    bool noteProblem = false;
};

struct NotifyKind
{
    std::string id, label;
    bool popup = true; // the add-on's default; the user can change it
};
struct NotifyPost
{
    std::string addonFile, addonName; // who posted it ("vrchat_notify.lua", "VRChat notifications")
    std::string kind, title, body, detail, key;
    bool problem = false;  // tone = "problem"
    double time = 0;       // Unix seconds (from the log line); 0 = now
    bool replayed = false; // posted while catching up on old log lines: list only, never pops up
    bool kindPopup = true; // that kind's default (notify.kinds)
    bool noPopup = false;  // popup = false on this one post (old news, like an invite re-sent at login)
};

struct Addon
{
    std::filesystem::path file;
    std::string fileName;
    std::string name, description, version; // from the script's `addon` table
    bool enabled = true;
    std::string error;                      // last error; the add-on is paused until it reloads
    std::vector<HudLine> hud;
    std::vector<WatchButton> buttons;       // its watch buttons
    // Its panels (panel.show): cards above the watch, or popped out into the room. Each open
    // one has one of the host's kPanelSlots slots (its own card, position and scroll).
    std::vector<Panel> panels;
    int64_t modified = 0;                   // file time, for reloading on change
    lua_State* L = nullptr;
    double callStart = 0;                   // for stopping scripts that hang
    int callDepth = 0;                      // its calls in progress (events can call back into it from inside one)
    bool unloadPending = false;             // to unload once its outermost call returns (its state is still running)
    // Plugin setup: an add-on can provide a namespace ("vrchat": it publishes "vrchat.*" events) and
    // require others. `waiting` is set while it's stopped because something it needs isn't running.
    std::vector<std::string> provides, requires_;
    std::set<std::string> needs;     // namespaces it uses: what it requires plus every topic it listens to
    std::map<std::string, std::vector<int>> handlers; // events.on: topic -> Lua registry refs
    std::vector<LogSource> sources;
    // Just loaded, it catches up a slice per Update (Host::CatchUp): 1 = its logs' current contents,
    // 2 = the events published so far (up to replaySeq given), 0 = live. Events published after
    // liveFromSeq happened after it loaded: not replays.
    int catchUp = 0;
    uint64_t replaySeq = 0, liveFromSeq = 0;
    double catchUpStart = 0;
    std::string waiting;
    std::string note;                       // shown on its card while it runs (e.g. written for an older FragmentsVR)
    // Notifications (notify.*): its kinds, its summary (the right column of its tab on the
    // Notifications page), whether it says you're busy (pop-ups wait), and its recent posts' times
    // (at most kNotifyPerMinute a minute).
    std::vector<NotifyKind> notifyKinds;
    std::vector<HudLine> notifySummary;
    bool notifying = false; // it used notify.kinds or notify.post: it gets a tab
    bool notifyGeneral = false; // addon.notifications = "general": its posts go in the general list, no tab of its own
    bool busy = false;
    std::vector<AddonSetting> settings;
    std::shared_ptr<stems::Player> stems; // stems.load: its song (stems.h)
    std::shared_ptr<stems::Player> song;  // song.load: one whole sound file
    std::set<std::string> ducked;         // programs it turned down (fvr.duck_app): put back when it stops
    std::string stemsTest;                // (test runs play nothing: the last mix, to log changes)
    // fvr.log: at most kLogLines lines per 10 s, so a script logging every frame can't flood the log file.
    uint64_t logWindowAt = 0;
    int logLines = 0; // settings.define
    std::deque<double> postTimes;
    bool postLimited = false; // (logged once)
};

class Host
{
public:
    Host();
    ~Host();

    void SetLogger(std::function<void(const std::string&)> log) { m_log = std::move(log); }
    // Where fvr.devices() gets SteamVR's devices (the overlay sets it; elsewhere add-ons get an empty list).
    void SetDevices(std::function<std::vector<DeviceInfo>()> read) { m_readDevices = std::move(read); }
    // Every VRChat log line as it's read (the panel's own features use them too, like the
    // join/leave feed). At startup the current log's earlier lines arrive first.
    // Finds the folder, installs the bundled examples (once each) from `bundled`, loads all.
    void Start(const std::filesystem::path& bundled);
    // Reads new VRChat log lines, ticks add-ons (~10 Hz) and reloads changed files.
    // Call often; it throttles itself.
    void Update();

    std::vector<std::unique_ptr<Addon>>& List() { return m_addons; }
    const std::vector<std::unique_ptr<Addon>>& List() const { return m_addons; }
    void SetEnabled(Addon& a, bool enabled);
    void ReloadAll();
    const std::filesystem::path& Folder() const { return m_folder; }
    // What the add-ons' log sources are reading now, one line each ("VRChat: output_log_...txt"), for the Add-ons page.
    std::vector<std::string> SourceStatus() const;

    // Bumped whenever any add-on's wrist lines or panel change (or one is enabled/disabled).
    uint64_t HudVersion() const { return m_hudVersion; }
    bool HasHud() const;
    // Add-on buttons and panels (see addons/README.md): a button was pressed; the user
    // closed a panel; the panel to show (the most recently opened one), or null.
    void PressButton(Addon& a, const std::string& id);
    static constexpr int kPanelSlots = 3; // add-on panels open at once
    // The user closed a panel (its x button): the add-on is told (on_panel_closed(id)).
    void ClosePanel(Addon& a, const std::string& id);
    struct SlotPanel
    {
        Addon* addon = nullptr;
        Panel* panel = nullptr;
    };
    SlotPanel PanelAt(int slot); // the panel in that slot, if any

    // The user changed one of an add-on's settings (encoded value, see AddonSetting): saved,
    // and the add-on is told (on_setting(id, value)).
    void SetSetting(Addon& a, const std::string& id, const std::string& value);
    // A press of one of its kind = "buttons" settings: on_setting(id, value), nothing saved.
    void PressSetting(Addon& a, const std::string& id, const std::string& value);
    // Notifications posted since the last call (notify.post), oldest first.
    std::vector<NotifyPost> TakePosts();
    // Some running add-on says you're busy (notify.busy): its name, else "".
    std::string Busy() const;
    static constexpr int kNotifyPerMinute = 30;
    // Fake add-ons for --screenshot --demo.
    void FillDemo();

    // `fvr_settings --test-addons <VRChat log>`: runs the add-ons in `folder` over a saved
    // log with the clock following the log's timestamps, and reports every change to the
    // wrist display. For testing add-ons without playing.
    // With `until` (Unix time), stops there and leaves the wrist as it was at that moment.
    void TestRun(const std::filesystem::path& folder, const std::filesystem::path& vrchatLog, double until = 0);

private:
    friend struct Api;
    struct LogLine
    {
        std::string message, level, raw;
        double time = 0; // Unix seconds, from the line's timestamp
    };

    void Scan();
    void Load(Addon& a);
    void Unload(Addon& a);
    bool Call(Addon& a, const char* what, int args); // runs the function + args on top of the stack
    // Log sources and events (the plugin setup).
    void ReadSources();                                  // polls every add-on's followed logs
    bool ReadSource(Addon& a, size_t index, uint64_t maxBytes = UINT64_MAX); // true: more is waiting
    void DeliverLine(Addon& a, const std::string& id, const std::string& line);
    void SetReplaying(Addon& a, bool on);
    void Emit(Addon& from, Event ev);                    // events.emit
    void DeliverEvent(Addon& a, const StoredEvent& ev, bool replaying);
    bool CatchUp(Addon& a, double deadline);             // a slice of a new add-on's catching up; true once it's live
    const StoredEvent* NextEvent(uint64_t afterSeq) const; // the oldest retained event after that one
    void Retain(const StoredEvent& ev);                  // keeps it (within kEventBytes), for add-ons loaded later
    uint32_t NameId(const std::string& name, bool field); // (field names stop being interned past 4096 names)
    StoredEvent Pack(const Event& ev);
    void PushFields(lua_State* L, const StoredEvent& ev) const; // the event's fields as a Lua table
    void ResolveDependencies();                          // stop add-ons whose provider isn't running, start them again when it is
    bool Provided(const std::string& ns, const Addon* except) const;
    bool ProvidersLive(const Addon& a) const; // every add-on providing what `a` needs has caught up
    // Splits log text into lines; `last` carries the timestamp for continuation lines,
    // `partial` (if given) receives an unfinished last line.
    static std::vector<LogLine> ParseLines(const std::string& text, LogLine* last, std::string* partial);
    void SaveDisabled();
    void Log(const std::string& s) { if (m_log) m_log(s); }

    std::function<void(const std::string&)> m_log;
    std::filesystem::path m_folder;
    std::vector<std::unique_ptr<Addon>> m_addons;
    std::vector<std::string> m_disabled;
    uint64_t m_hudVersion = 1;
    std::vector<std::string> m_processes; // lower-case exe names running now (fvr.process_running), refreshed every 2 s
    uint64_t m_processesAt = 0;           // GetTickCount64 of that
    // Add-on settings as saved (addon_settings.ini in the folder): file -> id -> encoded value.
    std::map<std::string, std::map<std::string, std::string>> m_savedSettings;
    bool m_settingsLoaded = false;
    void LoadSettings();
    void SaveSettings() const;
    std::function<std::vector<DeviceInfo>()> m_readDevices;
    std::vector<DeviceInfo> m_devices;    // fvr.devices(), refreshed at most every 2 s
    uint64_t m_devicesAt = 0;
    uint64_t m_lastLaunch = 0;            // ... and of the last fvr.launch_steam
    uint64_t m_panelCounter = 0; // orders panels by when they were opened
    std::vector<std::pair<Addon*, std::string>> m_evicted; // panels pushed out by newer ones: their add-ons are told in Update
    double m_lastTick = 0, m_lastScan = 0, m_lastLogPoll = 0;
    bool m_demo = false;
    double m_testClock = 0; // TestRun: fvr.time() returns this

    bool m_resolving = false;
    // Events retained so an add-on loaded later catches up: the newest kEventBytes of them, plus the
    // newest of each topic that's older than that (so e.g. the world you're in is never forgotten).
    static constexpr size_t kEventBytes = 24u << 20;
    std::deque<StoredEvent> m_events;
    std::map<uint32_t, StoredEvent> m_pinned;  // topic -> its newest event, once the window moved past it
    uint64_t m_pinnedMaxSeq = 0;                // no pinned event is newer (may be stale-high after erasing: only a shortcut)
    std::map<uint32_t, uint64_t> m_newestSeq;  // topic -> its newest event's seq
    size_t m_eventBytes = 0;
    std::vector<std::string> m_names;          // topics, namespaces and field names (NameId)
    std::map<std::string, uint32_t> m_nameIds;
    double m_lastUpdate = 0;
    std::shared_ptr<AppVolume> m_appVolume; // fvr.duck_app (made when first needed)
    AppVolume& Apps();
    std::shared_ptr<OscCopy> m_oscCopy;     // osc.copy (made when first needed)
    void TakeOscCopy();
    std::vector<NotifyPost> m_posts; // notify.post, until TakePosts
    uint64_t m_eventSeq = 0;
};

} // namespace addons
