#pragma once

// The Files card: a small Explorer that floats in front of you, for anything that needs a file
// from the PC while you're in VR. Whoever opens it fills in a Request: what to show, the title,
// extra places, and what the main button does with the selected file. The card itself knows
// nothing about sounds or any other feature.

#include "keys.h"

#include <imgui.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace files {

namespace fs = std::filesystem;

enum class Icon { Folder, Grid, Music, Drive, Audio, File, Video, Image };

struct Place
{
    std::string label;
    fs::path path; // empty = This PC (the drives)
    Icon icon = Icon::Folder;
    std::string badge; // small text at the right ("7")
};

// A search result from an online Source.
struct Result
{
    std::string id, title, channel;
    float seconds = 0; // 0 = unknown
    std::string thumb; // picture URL ("" = none)
};

// Somewhere online to search, listed under ONLINE in the side pane (a video site, say). Picking it
// turns the address bar into a search box and the list into its results; the source does the
// searching and fetching, the card only shows it.
struct Source
{
    std::string label;
    Icon icon = Icon::Video;
    std::string hint; // the empty search box ("Search YouTube")
    // Not ready yet (a tool to download first, say): what to tell the person, and the button that
    // gets it ready ("" = ready). setupBusy: 0..1 while getting ready, < 0 not.
    std::function<std::string()> setupNote;
    std::function<std::string()> setupButton;
    std::function<float()> setupBusy;
    std::function<void()> setup;
    std::function<void(const std::string& query)> search;
    std::function<uint64_t()> version; // goes up when anything below changes
    std::function<bool()> busy;        // searching
    std::function<std::vector<Result>()> results;
    std::function<std::string()> note; // why there's nothing ("Nothing found"), "" = none
    // Like Request's, for the selected result.
    std::function<std::string(const Result&)> action;
    std::function<void(const Result&)> pick;
    std::function<std::string(const Result&)> status; // under its title ("Saving... 62%"), "" = none
    std::function<void(const Result&)> preview;
    std::function<float(const Result&)> previewState;
};

struct Request
{
    std::string title;               // "Add a sound"
    std::vector<std::wstring> types; // extensions, lower case with the dot (".mp3"); empty = every file
    std::vector<Place> places;       // listed first under Quick access
    fs::path start;                  // first folder shown; empty = Downloads
    // The selected file's main button: its label ("" = no button), whether it needs a second
    // press first (e.g. removing something), and what pressing it does.
    std::function<std::string(const fs::path&)> action;
    std::function<bool(const fs::path&)> confirm;
    std::function<void(const fs::path&)> pick;
    std::function<std::string(const fs::path&)> tag; // a note after a file's name ("on board"), "" = none
    // A play / stop button for the selected file (null = none), and how that's going:
    // < 0 not playing, -2 getting ready, 0..1 playing (how far in).
    std::function<void(const fs::path&)> preview;
    std::function<float(const fs::path&)> previewState;
    std::function<void()> closed; // the card was closed
    // Pictures: files show as thumbnails in a grid, newest first, and pressing one picks it
    // straight away (no second press on the main button).
    bool gallery = false;
    // Picking a folder: the main button is for the folder being shown (action and pick get it); the
    // files in it are only there to see it's the right one.
    bool folders = false;
    std::vector<Source> online;   // listed under ONLINE
};

struct Item
{
    fs::path path;
    std::string name, type; // type as Explorer says it ("MP3 File", "File folder")
    bool folder = false;
    Icon icon = Icon::File;
    unsigned long long size = 0, time = 0; // bytes, FILETIME
};

// What the pointer can press on the card, in the card's pixels (rebuilt every time it's drawn).
enum class Spot { Back, Forward, Up, Refresh, Crumb, Place, Row, Preview, Action, Source, SearchBox, SearchGo, Setup, Result, Menu };

// The menu the right thumbstick click opens on the card (like a right-click in Explorer).
enum class MenuCmd { Open, Copy, Delete, SelectAll, ClearSelection, Refresh };
struct MenuItem
{
    MenuCmd cmd;
    std::string label;
    bool danger = false; // drawn in the warning color (Delete)
};
struct Target
{
    ImVec4 rect;
    Spot kind;
    int index = 0; // which crumb / place / row
    std::filesystem::path path; // a row's file: the list is rebuilt every few seconds, so a press looks it up again (Press)
};

class Browser
{
public:
    void Open(Request request);
    void Close();
    bool IsOpen() const { return m_open; }
    const Request& Req() const { return m_req; }

    void Update();         // UI thread, every loop: lists the folder again when needed
    void Press(int target); // index into targets
    void Scroll(float px);
    void Refresh() { m_relist = true; }
    void Say(std::string text); // a short note in the card's footer ("Added X")
    void Select(const fs::path& p); // (screenshots) select that file, once listed

    // Several files at once: a rectangle dragged over the list (trigger held on the list, then
    // moved) marks every file it touches. Points are card pixels; the list scrolls under it.
    void DragStart(ImVec2 at);
    void DragMove(ImVec2 at);
    void DragEnd();
    bool Dragging() const { return m_dragging; }
    ImVec4 DragRect() const; // card pixels, as it's shown now (x0, y0, x1, y1)
    bool Marked(int i) const { return i >= 0 && i < static_cast<int>(m_items.size()) && m_marked.count(m_items[i].path) > 0; }
    int MarkedCount() const { return static_cast<int>(m_marked.size()); }
    void ClearMarks();
    // Filled in by the drawing: where each item sits in the list with no scrolling (card
    // pixels), and the list's visible area. The rectangle is tested against these.
    std::vector<ImVec4> itemRects;
    ImVec4 listRect{};

    // The menu: opened at a point on the card, on the item there (-1 = none; it becomes the
    // selection unless it's already marked). Its items, for drawing; pressing one runs it.
    void OpenMenu(ImVec2 at, int item);
    void CloseMenu() { if (m_menuOpen) { m_menuOpen = false; Bump(); } }
    bool MenuOpen() const { return m_menuOpen; }
    ImVec2 MenuAt() const { return m_menuAt; }
    std::vector<MenuItem> MenuItems() const;
    uint64_t Version() const { return m_version; }

    // Online sources: which one is shown (-1 = the folders), its search box, its results.
    int SourceShown() const { return m_source; }
    void ShowSource(int index); // (screenshots too)
    keys::Field query;
    bool typing = false; // the keyboard is typing into the search box (the caret shows)
    bool TakeKeyboardWanted() { const bool w = m_wantKeys; m_wantKeys = false; return w; }
    void Search(); // search for what's in the box
    const std::vector<Result>& Results() const { return m_results; }
    int SelectedResult() const { return m_resultSel; }
    const Result* SelectedResultItem() const { return m_resultSel >= 0 && m_resultSel < static_cast<int>(m_results.size()) ? &m_results[m_resultSel] : nullptr; }
    void SelectResult(int i) { m_resultSel = i; Bump(); }

    // For drawing.
    const fs::path& Dir() const { return m_dir; }
    const std::vector<Item>& Items() const { return m_items; }
    int Selected() const { return m_selected; }
    const Item* SelectedItem() const { return m_selected >= 0 && m_selected < static_cast<int>(m_items.size()) ? &m_items[m_selected] : nullptr; }
    // What the main button acts on: the selected file, or the folder shown (Request::folders); empty = nothing.
    fs::path PickPath() const { return m_source >= 0 ? fs::path() : m_req.folders ? m_dir : SelectedItem() ? SelectedItem()->path : fs::path(); }
    bool CanBack() const { return m_source >= 0 || !m_back.empty(); }
    bool CanForward() const { return !m_forward.empty(); }
    bool CanUp() const { return !m_dir.empty(); }
    struct Crumb { std::string label; fs::path path; };
    std::vector<Crumb> Crumbs() const;
    const std::vector<Place>& QuickPlaces();
    const std::vector<Place>& Drives();
    int CurrentPlace(); // index into QuickPlaces() then Drives() (counted on), -1 = none
    bool Armed(const fs::path& p) const; // waiting for the confirming press
    std::string Message() const;
    float scroll = 0, scrollMax = 0;
    std::vector<Target> targets;

private:
    void Go(const fs::path& p, bool remember = true);
    const Source* Src() const { return m_source >= 0 && m_source < static_cast<int>(m_req.online.size()) ? &m_req.online[m_source] : nullptr; }
    void List();
    void Bump() { ++m_version; }

    bool m_open = false;
    Request m_req;
    fs::path m_dir;
    std::vector<Item> m_items;
    int m_selected = -1;
    bool m_relist = true;
    fs::path m_listed;
    bool m_listedOnce = false;
    std::vector<fs::path> m_back, m_forward;
    std::vector<Place> m_quick, m_drives;
    double m_placesAt = -100;
    fs::path m_armed;
    double m_armedUntil = 0;
    std::string m_message;
    double m_messageAt = -100;
    uint64_t m_version = 1;
    int m_source = -1;
    bool m_wantKeys = false;
    std::vector<Result> m_results;
    int m_resultSel = -1;
    std::set<fs::path> m_marked; // the files selected together (the rectangle, or the menu's Select all)
    bool m_dragging = false;
    ImVec2 m_dragFrom{}, m_dragTo{}; // list pixels: card pixels with the scroll added to y
    bool m_menuOpen = false;
    ImVec2 m_menuAt{};
    fs::path m_menuFolder; // the menu was opened on this folder ("" = on files)
    double m_deleteArmedUntil = 0; // Delete was pressed once: the second press within 3 s deletes
    void RunMenu(MenuCmd cmd);
    std::vector<fs::path> Chosen() const; // the marked files, or the selected one
    uint64_t m_sourceSeen = 0, m_querySeen = 0;
};

std::string DriveName(const fs::path& root); // "Happy (C:)", "Local Disk (C:)"
bool CopyToClipboard(const std::vector<fs::path>& paths); // as files, ready to paste (Explorer, Discord...)
bool Recycle(const std::vector<fs::path>& paths);         // to the Recycle Bin

} // namespace files
