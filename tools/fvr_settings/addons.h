#pragma once

// Add-ons: small Lua scripts that react to what happens in VRChat (its log file) and
// show a few lines on the wrist display. They live in Documents\FragmentsVR\Add-ons as
// .lua files; see addons/README.md for the API. Everything here runs on the panel's
// main thread.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct lua_State;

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

// A round button an add-on puts on the watch, next to the performance button (watch.buttons).
struct WatchButton
{
    std::string id;     // passed to the add-on's on_button(id) when pressed
    std::string icon;   // up to 3 characters, drawn inside the circle
    uint32_t color = 0; // 0xRRGGBB, 0 = default
    bool dim = false;   // grayed out (still pressable)
    bool active = false; // lit up
    bool enabled = true; // false: grayed out and not pressable

    bool operator==(const WatchButton& o) const
    {
        return id == o.id && icon == o.icon && color == o.color && dim == o.dim && active == o.active && enabled == o.enabled;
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

struct Addon
{
    std::filesystem::path file;
    std::string fileName;
    std::string name, description, version; // from the script's `addon` table
    bool enabled = true;
    std::string error;                      // last error; the add-on is paused until it reloads
    std::vector<HudLine> hud;
    std::vector<WatchButton> buttons;       // round buttons beside the performance button
    // Its panels (panel.show): cards above the watch, or popped out into the room. Each open
    // one has one of the host's kPanelSlots slots (its own card, position and scroll).
    std::vector<Panel> panels;
    int64_t modified = 0;                   // file time, for reloading on change
    lua_State* L = nullptr;
    double callStart = 0;                   // for stopping scripts that hang
};

class Host
{
public:
    Host();
    ~Host();

    void SetLogger(std::function<void(const std::string&)> log) { m_log = std::move(log); }
    // Every VRChat log line as it's read (the panel's own features use them too, like the
    // join/leave feed). At startup the current log's earlier lines arrive first.
    void SetLineListener(std::function<void(const std::string& message, double time)> listener)
    {
        m_lineListener = std::move(listener);
    }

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
    const std::string& VrchatLogName() const { return m_logName; }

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
        std::string message, level;
        double time = 0; // Unix seconds, from the line's timestamp
    };

    void Scan();
    void Load(Addon& a);
    void Unload(Addon& a);
    bool Call(Addon& a, const char* what, int args); // runs the function + args on top of the stack
    void Deliver(Addon& a, const LogLine& line);
    void ReplayTo(Addon& a);
    void ReadLog();
    // Splits log text into lines; `last` carries the timestamp for continuation lines,
    // `partial` (if given) receives an unfinished last line.
    static std::vector<LogLine> ParseLines(const std::string& text, LogLine* last, std::string* partial);
    void SaveDisabled();
    void Log(const std::string& s) { if (m_log) m_log(s); }

    std::function<void(const std::string&)> m_log;
    std::function<void(const std::string&, double)> m_lineListener;
    std::filesystem::path m_folder;
    std::vector<std::unique_ptr<Addon>> m_addons;
    std::vector<std::string> m_disabled;
    uint64_t m_hudVersion = 1;
    std::vector<std::string> m_processes; // lower-case exe names running now (fvr.process_running), refreshed every 2 s
    uint64_t m_processesAt = 0;           // GetTickCount64 of that
    uint64_t m_lastLaunch = 0;            // ... and of the last fvr.launch_steam
    uint64_t m_panelCounter = 0; // orders panels by when they were opened
    std::vector<std::pair<Addon*, std::string>> m_evicted; // panels pushed out by newer ones: their add-ons are told in Update
    double m_lastTick = 0, m_lastScan = 0, m_lastLogPoll = 0;
    bool m_demo = false;
    double m_testClock = 0; // TestRun: fvr.time() returns this

    // VRChat's log: the newest output_log_*.txt, read as it grows.
    std::filesystem::path m_logDir, m_logFile;
    std::string m_logName;
    uint64_t m_logOffset = 0;
    std::string m_partial;      // an unfinished last line
    LogLine m_last;             // for continuation lines (no timestamp of their own)
    std::string m_world;        // current world, from "Entering Room:"
};

} // namespace addons
