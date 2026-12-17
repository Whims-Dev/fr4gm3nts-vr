// Add-ons page: installed add-ons and the add-on store, as compact rows with an icon tile each.

#include "panel.h"
#include "alerts.h"

namespace panel {

constexpr float kAddonIcon = 54; // the icon tile's size (scaled by S())

// A rounded colored square with the add-on's first letter. The color comes from its file name,
// so an add-on keeps its color everywhere.
static void AddonIcon(ImDrawList* dl, ImVec2 p, const std::string& name, const std::string& key)
{
    const float size = kAddonIcon * S();
    unsigned h = 2166136261u;
    for (char c : key)
        h = (h ^ static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(c)))) * 16777619u;
    const ImVec4* colors[4] = { &col::Accent2, &col::Good, &col::Accent, &col::Warn };
    dl->AddRectFilled(p, ImVec2(p.x + size, p.y + size), U32(*colors[h % 4]), 14 * S());
    char letter[2] = { name.empty() ? '?' : static_cast<char>(std::toupper(static_cast<unsigned char>(name[0]))), 0 };
    if (static_cast<unsigned char>(letter[0]) >= 0x80)
        letter[0] = '?'; // (a name starting with a non-ASCII character)
    const float fs = g_fonts.base * 1.35f;
    const ImVec2 ts = g_fonts.bold->CalcTextSizeA(fs, FLT_MAX, 0.0f, letter);
    dl->AddText(g_fonts.bold, fs, ImVec2(p.x + (size - ts.x) * 0.5f, p.y + (size - ts.y) * 0.5f), U32(col::Ink), letter);
}

// The row frame shared by installed and store add-ons: icon, then `text` drawn in a column
// beside it, then `control` on the right edge (centered on the row). A hairline above all but
// the first row.
template <typename TextFn, typename ControlFn>
static void AddonRow(const std::string& name, const std::string& key, bool first, TextFn text, ControlFn control, float controlW)
{
    const float inner = ImGui::GetContentRegionAvail().x, left = ImGui::GetCursorPosX(), right = left + inner;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (!first) {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        dl->AddLine(ImVec2(p.x, p.y - 6 * S()), ImVec2(p.x + inner, p.y - 6 * S()), U32(col::Line), 1.0f);
        ImGui::Dummy(ImVec2(0, 6 * S()));
    }
    const float top = ImGui::GetCursorPosY();
    AddonIcon(dl, ImGui::GetCursorScreenPos(), name, key);
    const float textX = left + (kAddonIcon + 20) * S();
    ImGui::SetCursorPos(ImVec2(textX, top));
    ImGui::BeginGroup();
    ImGui::PushTextWrapPos(right - controlW - 24 * S());
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 3 * S()));
    text();
    ImGui::PopStyleVar();
    ImGui::PopTextWrapPos();
    ImGui::EndGroup();
    const float bottom = std::max(ImGui::GetItemRectMax().y - ImGui::GetWindowPos().y + ImGui::GetScrollY(), top + kAddonIcon * S());
    const float rowH = bottom - top;
    control(right, top, rowH);
    ImGui::SetCursorPos(ImVec2(left, bottom + 16 * S()));
    ImGui::Dummy(ImVec2(0, 0)); // (ImGui wants an item after moving the cursor)
}

// Name with a version tag after it.
static void NameLine(const std::string& name, const std::string& version, bool on)
{
    Text(g_fonts.semibold, g_fonts.base * 1.1f, on ? col::Text : col::Dim, name.c_str());
    if (!version.empty()) {
        ImGui::SameLine(0, 10 * S());
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 4 * S());
        Tag(("v" + version).c_str(), col::Dim);
    }
}

// A status line with a dot in front ("Running · following output_log_...").
static void StatusLine(const char* text, const ImVec4& color)
{
    const float size = g_fonts.base * 0.85f, dot = 4 * S();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float lh = LineHeightOf(g_fonts.semibold, size);
    ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(p.x + dot, p.y + lh * 0.5f), dot, U32(color), 12);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + dot * 2 + 8 * S());
    Text(g_fonts.semibold, size, color, text);
}

// Sub-tabs under a page title: pills, the open one pale with dark text. Left-aligned at the cursor.
static void SubTabs(std::initializer_list<const char*> labels, int* selected)
{
    ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.95f);
    const float padX = 20 * S(), h = ImGui::GetTextLineHeight() + 14 * S();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 start = ImGui::GetCursorScreenPos();
    float total = 4 * S();
    for (const char* l : labels)
        total += ImGui::CalcTextSize(l).x + padX * 2;
    dl->AddRectFilled(start, ImVec2(start.x + total, start.y + h + 4 * S()), U32(ImVec4(0.086f, 0.071f, 0.122f, 1)), (h + 4 * S()) * 0.5f);
    dl->AddRect(start, ImVec2(start.x + total, start.y + h + 4 * S()), U32(col::Track), (h + 4 * S()) * 0.5f, 0, std::max(1.5f, 1.5f * S()));
    float x = start.x + 2 * S();
    int i = 0;
    for (const char* l : labels) {
        const float w = ImGui::CalcTextSize(l).x + padX * 2;
        ImGui::SetCursorScreenPos(ImVec2(x, start.y + 2 * S()));
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("subtab", ImVec2(w, h)))
            *selected = i;
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        const bool on = *selected == i;
        if (on)
            dl->AddRectFilled(ImVec2(x, start.y + 2 * S()), ImVec2(x + w, start.y + 2 * S() + h), U32(col::Pale), h * 0.5f);
        else if (hovered)
            dl->AddRectFilled(ImVec2(x, start.y + 2 * S()), ImVec2(x + w, start.y + 2 * S() + h), U32(ImVec4(1, 1, 1, 0.06f)), h * 0.5f);
        dl->AddText(ImVec2(x + padX, CapsY(g_fonts.semibold, g_fonts.base * 0.95f, start.y + 2 * S() + h * 0.5f)), on ? U32(col::Ink) : U32(hovered ? col::Text : col::Dim), l);
        x += w;
        ++i;
    }
    ImGui::SetCursorScreenPos(ImVec2(start.x, start.y + h + 4 * S()));
    ImGui::Dummy(ImVec2(total, 0));
    ImGui::PopFont();
}

// Add-ons whose settings are open (their row's Settings button).
static std::set<std::string> g_openSettings = [] {
    std::set<std::string> s;
    if (std::getenv("FVR_SHOT_ADDON_SETTINGS")) // (screenshots: the demo Battery add-on's open)
        s.insert({ "battery.lua", "reactive_slashco.lua" });
    return s;
}();

// Settings whose guide is open ("file.lua/setting").
static std::set<std::string> g_openGuides = [] {
    std::set<std::string> s;
    if (std::getenv("FVR_SHOT_ADDON_SETTINGS"))
        s.insert("reactive_slashco.lua/boost_song");
    return s;
}();

// An add-on's settings (settings.define), under its row from the text column to the right edge:
// each a label with a line under it, and a switch or a row of choices at the right.
static void AddonSettings(Ui& ui, addons::Host& host, addons::Addon& a, float x0, float right)
{
    for (const addons::AddonSetting& s : a.settings) {
        ImGui::PushID(s.id.c_str());
        const float y = ImGui::GetCursorPosY();
        const float segH = LineHeightOf(g_fonts.semibold, g_fonts.base * 0.9f) + 16 * S();
        float controlW = 54 * S();
        std::vector<std::string> labels;
        const std::string guideKey = a.fileName + "/" + s.id;
        const bool guideOpen = !s.guide.empty() && g_openGuides.count(guideKey) > 0;
        if (s.folder || s.buttons) { // one or more buttons to press
            if (!s.guide.empty())
                labels.push_back(guideOpen ? "Hide guide" : "Guide");
            if (s.folder)
                labels.push_back(s.value.size() > 1 ? "Change" : s.file ? "Choose file" : "Choose folder");
            else
                for (const auto& o : s.options)
                    labels.push_back(o.first);
            ImGui::PushFont(g_fonts.semibold, g_fonts.base);
            controlW = -8 * S();
            for (const std::string& l : labels)
                controlW += ImGui::CalcTextSize(l.c_str()).x + (2 * 16 + 8) * S();
            ImGui::PopFont();
        } else if (!s.toggle) {
            ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.9f);
            controlW = 8 * S();
            for (const auto& o : s.options) {
                labels.push_back(o.first);
                controlW += ImGui::CalcTextSize(o.first.c_str()).x + 32 * S();
            }
            ImGui::PopFont();
        }
        ImGui::SetCursorPos(ImVec2(x0, y));
        ImGui::BeginGroup();
        ImGui::PushTextWrapPos(right - controlW - 24 * S());
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 3 * S())); // (as in the rows above)
        Text(g_fonts.semibold, g_fonts.base * 0.95f, col::Text, s.label.c_str());
        if (!s.detail.empty())
            Text(g_fonts.regular, g_fonts.base * 0.82f, col::Dim, s.detail.c_str());
        if (s.folder && s.value.size() > 1) {
            const std::u8string name = std::filesystem::path(reinterpret_cast<const char8_t*>(s.value.c_str() + 1)).filename().u8string();
            Text(g_fonts.semibold, g_fonts.base * 0.86f, col::Text, reinterpret_cast<const char*>(name.c_str()));
        }
        if (!s.note.empty())
            Text(g_fonts.semibold, g_fonts.base * 0.82f, s.noteProblem ? col::Warn : col::Good, s.note.c_str());
        ImGui::PopStyleVar();
        ImGui::PopTextWrapPos();
        ImGui::EndGroup();
        const float h = std::max(ImGui::GetItemRectSize().y, s.toggle ? 28 * S() : segH);
        if (s.folder || s.buttons) {
            const float bh = LineHeightOf(g_fonts.semibold, g_fonts.base) + 12 * S();
            float x = right - controlW;
            int pressed = -1;
            for (int i = 0; i < static_cast<int>(labels.size()); ++i) {
                ImGui::PushFont(g_fonts.semibold, g_fonts.base);
                const float w = ImGui::CalcTextSize(labels[i].c_str()).x + 2 * 16 * S();
                ImGui::PopFont();
                ImGui::SetCursorPos(ImVec2(x, CenteredY(y, h, bh)));
                if (GhostButton(labels[i].c_str(), ImVec2(16, 6)))
                    pressed = i;
                x += w + 8 * S();
            }
            if (pressed == 0 && !s.guide.empty()) {
                if (guideOpen)
                    g_openGuides.erase(guideKey);
                else
                    g_openGuides.insert(guideKey);
            } else if (pressed >= 0 && s.folder) {
                ui.folderForAddon = a.fileName; // the Files card, in front of you
                ui.folderForSetting = s.id;
            } else if (pressed >= 0) {
                const std::string value = s.options[static_cast<size_t>(pressed)].second;
                host.PressSetting(a, s.id, value); // (an error in it unloads the add-on, but its settings stay)
            }
        } else if (s.toggle) {
            ImGui::SetCursorPos(ImVec2(right - 54 * S(), CenteredY(y, h, 28 * S())));
            bool on = s.value == "b1";
            if (Switch("v", &on))
                host.SetSetting(a, s.id, on ? "b1" : "b0");
        } else {
            float idx = 0;
            for (size_t i = 0; i < s.options.size(); ++i)
                if (s.options[i].second == s.value)
                    idx = static_cast<float>(i);
            ImGui::SetCursorPos(ImVec2(x0, CenteredY(y, h, segH) + 6 * S())); // (Segmented lifts itself by 6)
            if (Segmented(labels, &idx, right))
                host.SetSetting(a, s.id, s.options[static_cast<size_t>(idx + 0.5f)].second);
        }
        float end = y + h;
        if (guideOpen) { // two columns: the times, what goes there
            float first = 0;
            ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.9f);
            for (const auto& g : s.guide)
                first = std::max(first, ImGui::CalcTextSize(g.first.c_str()).x);
            ImGui::PopFont();
            end += 10 * S();
            for (const auto& g : s.guide) {
                ImGui::SetCursorPos(ImVec2(x0 + 16 * S(), end));
                Text(g_fonts.semibold, g_fonts.base * 0.9f, col::Accent2, g.first.c_str());
                ImGui::SetCursorPos(ImVec2(x0 + first + 36 * S(), end));
                ImGui::PushTextWrapPos(right);
                Text(g_fonts.regular, g_fonts.base * 0.9f, col::Text, g.second.c_str());
                ImGui::PopTextWrapPos();
                end += ImGui::GetItemRectSize().y + 8 * S();
            }
        }
        ImGui::SetCursorPos(ImVec2(x0, end + 14 * S()));
        ImGui::Dummy(ImVec2(0, 0));
        ImGui::PopID();
    }
}

// The Files card set up to pick the folder (or sound file) for one of an add-on's settings. It opens beside the
// folder picked before, or in Music.
files::Request AddonFolderRequest(Ui& ui, const std::string& addonFile, const std::string& setting)
{
    namespace fs = std::filesystem;
    auto find = [&ui, addonFile, setting](addons::Addon** owner) -> addons::AddonSetting* {
        if (ui.addons)
            for (auto& a : ui.addons->List())
                if (a->fileName == addonFile)
                    for (addons::AddonSetting& s : a->settings)
                        if (s.id == setting) {
                            *owner = a.get();
                            return &s;
                        }
        return nullptr;
    };
    files::Request r;
    r.folders = true;
    r.title = "Choose a folder";
    r.types = { L".mp3", L".wav", L".m4a", L".aac", L".flac", L".wma" };
    addons::Addon* owner = nullptr;
    std::error_code ec;
    if (const addons::AddonSetting* s = find(&owner); s && s->value.size() > 1)
        if (const fs::path at = fs::path(reinterpret_cast<const char8_t*>(s->value.c_str() + 1)).parent_path(); fs::is_directory(at, ec))
            r.start = at;
    if (r.start.empty())
        if (const wchar_t* home = _wgetenv(L"USERPROFILE"); home && fs::is_directory(fs::path(home) / "Music", ec))
            r.start = fs::path(home) / "Music";
    if (const addons::AddonSetting* s = find(&owner); s && s->file) {
        r.folders = false;
        r.title = "Choose a song";
    }
    r.action = [folders = r.folders](const fs::path&) -> std::string { return folders ? "Use this folder" : "Use this song"; };
    r.pick = [&ui, find, setting](const fs::path& p) {
        addons::Addon* a = nullptr;
        if (!find(&a))
            return;
        const std::u8string path = p.u8string();
        ui.addons->SetSetting(*a, setting, "s" + std::string(path.begin(), path.end()));
        ui.wrist.cards[kCardFiles].open = false; // done
    };
    return r;
}

// The add-on store: free add-ons from the FragmentsVR repository, the ones you don't have
// (or have an older version of), each with Get / Update.
static void StoreCard(addons::Host& host, float width)
{
    if (g_store.Get().state == Store::State::Idle)
        g_store.Refresh(); // the first time the page is looked at
    const Store::Snapshot s = g_store.Get();
    BeginCard("addonstore", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    {
        // Intro on the left, Refresh on the right, both centered on one row.
        const float y = ImGui::GetCursorPosY(), x = ImGui::GetCursorPosX();
        ImGui::PushFont(g_fonts.semibold, g_fonts.base);
        const float refreshW = ImGui::CalcTextSize("Refresh").x + 2 * 12 * S(), bh = ImGui::GetTextLineHeight() + 8 * S();
        ImGui::PopFont();
        ImGui::SetCursorPosY(CenteredY(y, bh, LineHeightOf(g_fonts.regular, g_fonts.base * 0.9f)));
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim, "Free add-ons from the FragmentsVR repository. Each is checked before it goes in your folder.");
        ImGui::SetCursorPos(ImVec2(x + inner - refreshW, y));
        if (GhostButton("Refresh", ImVec2(12, 4)))
            g_store.Refresh();
        if (ImGui::IsItemHovered())
            Hint("Each add-on is checked against the checksum in the list before it goes in your add-ons folder. An update keeps your old copy as a .bak file.");
        ImGui::SetCursorPos(ImVec2(x, y + bh + 14 * S()));
        ImGui::Dummy(ImVec2(0, 0));
    }
    if (!s.message.empty())
        Text(g_fonts.semibold, g_fonts.base * 0.9f, s.messageBad ? col::Bad : col::Good, s.message.c_str());
    if (s.state == Store::State::Loading || s.state == Store::State::Idle) {
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim, "Loading the list...");
    } else if (s.state == Store::State::Failed) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Warn, ("Could not load the store: " + s.error).c_str());
        ImGui::PopTextWrapPos();
    } else {
        bool first = true;
        for (const StoreEntry& e : s.entries) {
            const addons::Addon* mine = nullptr;
            for (const auto& a : host.List())
                if (_stricmp(a->fileName.c_str(), e.file.c_str()) == 0)
                    mine = a.get();
            const bool update = mine && Updater::IsNewer(e.version, mine->version.empty() ? "0" : mine->version);
            if (mine && !update)
                continue; // you have it: it's in the list above
            ImGui::PushID(e.file.c_str());
            const bool busy = s.busyFile == e.file;
            const char* action = update ? "Update" : "Get";
            ImGui::PushFont(g_fonts.semibold, g_fonts.base);
            const float buttonW = ImGui::CalcTextSize(busy ? "Downloading..." : action).x + 2 * 18 * S();
            ImGui::PopFont();
            AddonRow(
                e.name, e.file, first,
                [&] {
                    NameLine(e.name, e.version, true);
                    Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim, e.description.c_str());
                },
                [&](float right, float top, float rowH) {
                    const float bh = LineHeightOf(g_fonts.semibold, g_fonts.base) + 16 * S();
                    ImGui::SetCursorPos(ImVec2(right - buttonW, CenteredY(top, rowH, bh)));
                    if (busy)
                        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim, "Downloading...");
                    else if (GhostButton(action, ImVec2(18, 8)))
                        g_store.Install(e, host.Folder());
                },
                buttonW);
            ImGui::PopID();
            first = false;
        }
        if (first)
            Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim, "You have every add-on in the store.");
    }
    EndCard();
    ImGui::Dummy(ImVec2(0, 4 * S()));
}

void DrawAddonsPage(Ui& ui, float width)
{
    if (!ui.addons) {
        Text(g_fonts.regular, g_fonts.base, col::Dim, "Add-ons run in the SteamVR panel.");
        return;
    }
    addons::Host& host = *ui.addons;

    // Title row: how many, whether they all run, and the folder buttons.
    int running = 0, off = 0, stopped = 0;
    for (const auto& a : host.List()) {
        if (!a->enabled)
            ++off;
        else if (!a->error.empty() || !a->waiting.empty())
            ++stopped;
        else
            ++running;
    }
    char sub[96];
    const int total = running + off + stopped;
    if (total == 0)
        snprintf(sub, sizeof(sub), "none installed");
    else if (running == total)
        snprintf(sub, sizeof(sub), "%d installed \xc2\xb7 all running", total);
    else
        snprintf(sub, sizeof(sub), "%d installed \xc2\xb7 %d running%s", total, running, stopped ? " \xc2\xb7 some need attention" : "");
    const int clicked = PageTitleRow("Add-ons", sub, width, { { "Open folder", true }, { "Reload all", true } });
    if (clicked == 0)
        ShellExecuteW(nullptr, L"open", host.Folder().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    const bool reload = clicked == 1;

    // Installed / Store, as sub-tabs: the store only loads (and shows) when you open it.
    static int tab = 0;
    if (g_shotStore)
        tab = 1; // (screenshots of the store)
    int updates = 0;
    {
        const Store::Snapshot st = g_store.Get();
        for (const StoreEntry& e : st.entries)
            for (const auto& a : host.List())
                if (_stricmp(a->fileName.c_str(), e.file.c_str()) == 0 && Updater::IsNewer(e.version, a->version.empty() ? "0" : a->version))
                    ++updates;
    }
    char installedLabel[32], storeLabel[48];
    snprintf(installedLabel, sizeof(installedLabel), "Installed  %d", total);
    snprintf(storeLabel, sizeof(storeLabel), updates ? "Store  \xc2\xb7  %d update%s" : "Store", updates, updates == 1 ? "" : "s");
    SubTabs({ installedLabel, storeLabel }, &tab);
    ImGui::Dummy(ImVec2(0, 6 * S()));
    if (tab == 1) {
        StoreCard(host, width);
        if (reload)
            host.ReloadAll();
        return;
    }
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
    Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim, "Small Lua scripts that show things on your wrist. What they show appears under the watch.");
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, 2 * S()));

    BeginCard("installed", width);
    if (host.List().empty())
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim, "No add-ons installed yet. Get some from the Store tab.");
    bool first = true;
    for (const auto& a : host.List()) {
        ImGui::PushID(a->fileName.c_str());
        const float rowLeft = ImGui::GetCursorPosX(), rowRight = rowLeft + ImGui::GetContentRegionAvail().x;
        AddonRow(
            a->name, a->fileName, first,
            [&] {
                NameLine(a->name, a->version, a->enabled);
                if (!a->error.empty()) {
                    StatusLine(("Stopped: " + a->error).c_str(), col::Bad);
                } else if (a->enabled && !a->waiting.empty()) {
                    StatusLine(("Waiting for the \"" + a->waiting + "\" add-on, which this one gets its events from. Turn it on, or add it from the store.").c_str(),
                        col::Warn);
                } else if (a->enabled) {
                    std::string status = "Running";
                    for (const auto& src : a->sources) {
                        std::string file = src.fileName;
                        if (file.size() > 4 && (file.ends_with(".txt") || file.ends_with(".log")))
                            file.resize(file.size() - 4);
                        status += file.empty() ? " \xc2\xb7 waiting for a log file (start the game)" : " \xc2\xb7 following " + file;
                    }
                    StatusLine(status.c_str(), col::Good);
                } else {
                    StatusLine("Off", col::Dim);
                }
                if (!a->description.empty())
                    Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim, a->description.c_str());
                if (a->enabled && a->L && !a->note.empty())
                    Text(g_fonts.regular, g_fonts.base * 0.85f, col::Warn, a->note.c_str());
                if (a->enabled && !a->settings.empty()) { // its settings open under the row
                    ImGui::Dummy(ImVec2(0, 4 * S()));
                    const bool open = g_openSettings.count(a->fileName) > 0;
                    if (GhostButton(open ? "Hide settings" : "Settings", ImVec2(14, 5))) {
                        if (open)
                            g_openSettings.erase(a->fileName);
                        else
                            g_openSettings.insert(a->fileName);
                    }
                }
            },
            [&](float right, float top, float rowH) {
                // Its notifications (only for add-ons that post them): a bell left of the switch, off by default.
                if (ui.alerts && a->enabled && a->notifying) {
                    const bool bell = ui.alerts->AddonOn(a->fileName);
                    const float d = 44 * S();
                    ImGui::SetCursorPos(ImVec2(right - 54 * S() - 14 * S() - d, CenteredY(top, rowH, d)));
                    const ImVec2 p = ImGui::GetCursorScreenPos();
                    if (ImGui::InvisibleButton("bell", ImVec2(d, d)))
                        ui.alerts->SetAddonOn(a->fileName, !bell);
                    const bool hovered = ImGui::IsItemHovered();
                    ImDrawList* dl = ImGui::GetWindowDrawList();
                    const ImVec2 c(p.x + d * 0.5f, p.y + d * 0.5f);
                    // Off: an opaque fill (the row's color, lighter when hovered) so the slash can cut the bell.
                    const float lift = hovered ? 0.07f : 0.0f;
                    const ImVec4 under(col::Bg.x + (1 - col::Bg.x) * lift, col::Bg.y + (1 - col::Bg.y) * lift, col::Bg.z + (1 - col::Bg.z) * lift, 1); // (rows have no fill: the page's)
                    dl->AddCircleFilled(c, d * 0.5f, bell ? U32(col::Accent, hovered ? 0.32f : 0.22f) : U32(under), 32);
                    dl->AddCircle(c, d * 0.5f - 1, U32(bell ? col::Accent : col::Track), 32, std::max(1.5f, 1.5f * S()));
                    const ImU32 ink = U32(bell ? col::Text : col::Dim);
                    DrawBellIcon(dl, ImVec2(c.x, c.y + 1 * S()), 24 * S(), ink);
                    if (!bell) { // a slash through it, with a gap cut into the bell on each side: off
                        const ImVec2 s0(c.x - 12 * S(), c.y - 12 * S()), s1(c.x + 12 * S(), c.y + 12 * S());
                        dl->AddLine(s0, s1, U32(under), 7.0f * S());
                        dl->AddLine(s0, s1, ink, 2.4f * S());
                    }
                    if (hovered)
                        Hint(bell ? "Notifications from this add-on are on: they go in the Notifications list (and may pop up). Click to turn them off."
                                  : ("Notifications from this add-on are off. Click to turn them on: they'll go in the Notifications list, " + std::string(a->notifyGeneral ? "with the others." : "with its own tab.")).c_str());
                }
                ImGui::SetCursorPos(ImVec2(right - 54 * S(), CenteredY(top, rowH, 28 * S())));
                bool on = a->enabled;
                if (Switch("on", &on))
                    host.SetEnabled(*a, on);
            },
            ui.alerts && a->enabled && a->notifying ? (54 + 14 + 44) * S() : 54 * S());
        if (a->enabled && !a->settings.empty() && g_openSettings.count(a->fileName)) {
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 4 * S());
            AddonSettings(ui, host, *a, rowLeft + (kAddonIcon + 20) * S(), rowRight);
        }
        ImGui::PopID();
        first = false;
    }
    EndCard();
    ImGui::Dummy(ImVec2(0, 4 * S()));
    Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim, "Writing your own: README.md in the add-ons folder has the whole API and an example.");
    if (reload)
        host.ReloadAll(); // after the list: it can add and remove entries
}

} // namespace panel
