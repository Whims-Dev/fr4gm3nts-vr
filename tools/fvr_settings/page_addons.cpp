// Add-ons page and the add-on store card.

#include "panel.h"

namespace panel {

// The add-on store: free add-ons from the FragmentsVR repository. Get / Update downloads one into the add-ons folder.
static void StoreCard(addons::Host& host, float width)
{
    if (g_store.Get().state == Store::State::Idle)
        g_store.Refresh(); // the first time the page is looked at
    const Store::Snapshot s = g_store.Get();
    BeginCard("addonstore", width);
    const float inner = ImGui::GetContentRegionAvail().x;
    const float headY = ImGui::GetCursorPosY();
    CardLabel("ADD-ON STORE");
    const float after0 = ImGui::GetCursorPosY();
    ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + inner - 78 * S(), headY - 4 * S()));
    if (GhostButton("Refresh", ImVec2(12, 4)))
        g_store.Refresh();
    ImGui::SetCursorPosY(after0);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner - 90 * S());
    if (s.state == Store::State::Loading || (s.state == Store::State::Idle)) {
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim, "Loading the list...");
    } else if (s.state == Store::State::Failed) {
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Warn, ("Could not load the store: " + s.error).c_str());
    } else {
        Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim,
            "Free. Each add-on is checked against the checksum in the list before it goes in your add-ons folder. "
            "An update keeps your old copy as a .bak file.");
    }
    if (!s.message.empty()) {
        Text(g_fonts.semibold, g_fonts.base * 0.9f, s.messageBad ? col::Bad : col::Good, s.message.c_str());
    }
    ImGui::PopTextWrapPos();
    for (const StoreEntry& e : s.entries) {
        const addons::Addon* mine = nullptr;
        for (const auto& a : host.List())
            if (_stricmp(a->fileName.c_str(), e.file.c_str()) == 0)
                mine = a.get();
        const bool update = mine && Updater::IsNewer(e.version, mine->version.empty() ? "0" : mine->version);
        ImGui::Dummy(ImVec2(0, 0));
        ImGui::PushID(e.file.c_str());
        const float y = ImGui::GetCursorPosY();
        Text(g_fonts.semibold, g_fonts.base * 1.05f, col::Text, e.name.c_str());
        if (!e.version.empty()) {
            ImGui::SameLine(0, 10 * S());
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 3 * S());
            Tag(("v" + e.version).c_str(), col::Dim);
        }
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner - 130 * S());
        Text(g_fonts.regular, g_fonts.base * 0.88f, col::Dim, e.description.c_str());
        ImGui::PopTextWrapPos();
        const float after = ImGui::GetCursorPosY();
        ImGui::SetCursorPos(ImVec2(inner - 100 * S() + ImGui::GetStyle().WindowPadding.x * 0, y));
        const bool busy = s.busyFile == e.file;
        if (busy) {
            Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim, "Downloading...");
        } else if (mine && !update) {
            Text(g_fonts.semibold, g_fonts.base * 0.85f, col::Good, "Installed");
        } else if (GhostButton(update ? "Update" : "Get", ImVec2(14, 5))) {
            g_store.Install(e, host.Folder());
        }
        ImGui::SetCursorPosY(std::max(after, ImGui::GetCursorPosY()));
        ImGui::Dummy(ImVec2(0, 0)); // (ImGui wants an item after moving the cursor)
        ImGui::PopID();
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
    BeginCard("addons_intro", width);
    CardLabel("ADD-ONS");
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
    Text(g_fonts.regular, g_fonts.base, col::Text,
        "Small Lua scripts that show things on your wrist. Some read a game's log (the VRChat add-on does), others build on what those find. "
        "Put .lua files in the add-ons folder: changes load right away. What they show appears under the watch "
        "(placed on the Watch page).");
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, 6 * S()));
    if (GhostButton("Open add-ons folder"))
        ShellExecuteW(nullptr, L"open", host.Folder().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (ImGui::IsItemHovered())
        Hint("Opens it on the desktop. README.md in there explains how to write your own.");
    ImGui::SameLine(0, 12 * S());
    const bool reload = GhostButton("Reload all");
    ImGui::SameLine(0, 18 * S());
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 10 * S());
    std::string following;
    for (const std::string& line : host.SourceStatus())
        following += (following.empty() ? "" : "   ") + line;
    if (following.empty())
        following = "No add-on is following a log right now.";
    Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim, following.c_str());
    EndCard();
    ImGui::Dummy(ImVec2(0, 4 * S()));
    StoreCard(host, width);

    if (host.List().empty()) {
        ImGui::Dummy(ImVec2(0, 4 * S()));
        Text(g_fonts.regular, g_fonts.base, col::Dim, "No add-ons installed yet. Get some from the store above.");
    }
    for (const auto& a : host.List()) {
        ImGui::Dummy(ImVec2(0, 4 * S()));
        ImGui::PushID(a->fileName.c_str());
        BeginCard("addon", width);
        const float inner = ImGui::GetContentRegionAvail().x;
        const ImVec2 start = ImGui::GetCursorPos();
        Text(g_fonts.semibold, g_fonts.base * 1.1f, a->enabled ? col::Text : col::Dim, a->name.c_str());
        if (!a->version.empty()) {
            ImGui::SameLine(0, 10 * S());
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 4 * S());
            Tag(("v" + a->version).c_str(), col::Dim);
        }
        Text(g_fonts.regular, g_fonts.base * 0.8f, col::Dim, a->fileName.c_str());
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner - 90 * S());
        if (!a->description.empty()) {
            ImGui::Dummy(ImVec2(0, 2 * S()));
            Text(g_fonts.regular, g_fonts.base * 0.9f, col::Text, a->description.c_str());
        }
        ImGui::Dummy(ImVec2(0, 4 * S()));
        if (!a->error.empty())
            Text(g_fonts.regular, g_fonts.base * 0.85f, col::Bad, ("Stopped: " + a->error).c_str());
        else if (a->enabled && !a->waiting.empty())
            Text(g_fonts.regular, g_fonts.base * 0.85f, col::Warn,
                ("Waiting for the \"" + a->waiting + "\" add-on, which this one gets its events from. Turn it on, or add it from the store.").c_str());
        else
            Text(g_fonts.semibold, g_fonts.base * 0.8f, a->enabled ? col::Good : col::Dim, a->enabled ? "Running" : "Off");
        if (a->enabled && a->L && !a->note.empty())
            Text(g_fonts.regular, g_fonts.base * 0.85f, col::Warn, a->note.c_str());
        ImGui::PopTextWrapPos();
        if (a->enabled && !a->hud.empty()) {
            // What it shows on your wrist right now.
            ImGui::Dummy(ImVec2(0, 6 * S()));
            const float pw = 300 * S(), scale = 0.55f * S();
            const float h = DrawHudContent({ { a.get(), &a->hud } }, nullptr, ImVec2(0, 0), pw, scale);
            const ImVec2 p = ImGui::GetCursorScreenPos();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(p, ImVec2(p.x + pw + 28 * S(), p.y + h + 24 * S()), U32(ImVec4(0.055f, 0.06f, 0.08f, 0.94f)), 14 * S());
            dl->AddRect(p, ImVec2(p.x + pw + 28 * S(), p.y + h + 24 * S()), U32(col::Accent, 0.45f), 14 * S(), 0, 1.5f * S());
            // This add-on's lines only.
            const float y = p.y + 12 * S() + DrawHudContent({ { a.get(), &a->hud } }, dl, ImVec2(p.x + 14 * S(), p.y + 12 * S()), pw, scale);
            ImGui::Dummy(ImVec2(pw + 28 * S(), y - p.y + 12 * S()));
        }
        const ImVec2 end = ImGui::GetCursorPos();
        // Centered on the name's line.
        ImGui::SetCursorPos(ImVec2(start.x + inner - 50 * S(),
            CenteredY(start.y, LineHeightOf(g_fonts.semibold, g_fonts.base * 1.1f), 28 * S()) + 3 * S()));
        bool on = a->enabled;
        if (Switch("on", &on))
            host.SetEnabled(*a, on);
        ImGui::SetCursorPos(end);
        ImGui::Dummy(ImVec2(0, 0)); // the switch was placed out of flow; this restores the card's extent
        EndCard();
        ImGui::PopID();
    }
    ImGui::Dummy(ImVec2(0, 8 * S()));
    Text(g_fonts.regular, g_fonts.base * 0.85f, col::Dim, "Writing your own: README.md in the add-ons folder has the whole API and an example.");
    if (reload)
        host.ReloadAll(); // after the list: it can add and remove entries
}

} // namespace panel
