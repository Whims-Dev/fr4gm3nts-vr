// Notifications page: everything that came in (Windows, apps), newest first, and where it comes from.

#include "panel.h"
#include "alerts.h"

#include <shellapi.h>

#include <ctime>
#include <map>

namespace panel {

namespace {

const ImVec4 kSourceTone[] = { col::Accent2, col::Good, col::Pale }; // Windows, Apps, Add-ons

// A tab strip on the left: All 6 | Windows 3 | Apps 2. Wider than `maxW` (many add-on tabs, big counts): it carries
// on in a second strip under the first, so it never runs into the settings column. Returns the chosen one.
int SourceTabs(int selected, const std::vector<std::pair<std::string, int>>& tabs, float maxW)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.9f);
    const float padX = 18 * S(), h = ImGui::GetTextLineHeight() + 14 * S(), countGap = 7 * S(), countSize = g_fonts.base * 0.68f;
    const float pad = 3 * S(), rowGap = 8 * S();
    std::vector<float> widths;
    for (const auto& t : tabs) {
        const std::string n = std::to_string(t.second);
        widths.push_back(ImGui::CalcTextSize(t.first.c_str()).x + countGap + g_fonts.bold->CalcTextSizeA(countSize, FLT_MAX, 0, n.c_str()).x + padX * 2);
    }
    // Which tabs go in which strip.
    std::vector<std::pair<size_t, size_t>> rows; // [first, end)
    float used = 0, widest = 0;
    for (size_t i = 0; i < tabs.size(); ++i) {
        if (rows.empty() || (used + widths[i] + 2 * pad > maxW && i > rows.back().first)) {
            rows.push_back({ i, i });
            used = 0;
        }
        used += widths[i];
        rows.back().second = i + 1;
        widest = std::max(widest, used + 2 * pad);
    }
    const ImVec2 p = ImGui::GetCursorScreenPos();
    int chosen = selected;
    float y = p.y;
    for (const auto& [first, end] : rows) {
        float total = 0;
        for (size_t i = first; i < end; ++i)
            total += widths[i];
        dl->AddRectFilled(ImVec2(p.x, y), ImVec2(p.x + total + 2 * pad, y + h + 2 * pad), U32(ImVec4(0.086f, 0.071f, 0.122f, 1)), (h + 2 * pad) * 0.5f);
        dl->AddRect(ImVec2(p.x, y), ImVec2(p.x + total + 2 * pad, y + h + 2 * pad), U32(col::Track), (h + 2 * pad) * 0.5f, 0, std::max(1.5f, 1.5f * S()));
        float x = p.x + pad;
        for (size_t i = first; i < end; ++i) {
            ImGui::SetCursorScreenPos(ImVec2(x, y + pad));
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::InvisibleButton("tab", ImVec2(widths[i], h)))
                chosen = static_cast<int>(i);
            const bool hovered = ImGui::IsItemHovered();
            ImGui::PopID();
            const bool on = static_cast<int>(i) == selected;
            if (on)
                dl->AddRectFilled(ImVec2(x, y + pad), ImVec2(x + widths[i], y + pad + h), U32(col::Pale), h * 0.5f);
            else if (hovered)
                dl->AddRect(ImVec2(x, y + pad), ImVec2(x + widths[i], y + pad + h), U32(col::Line), h * 0.5f, 0, 1.5f * S());
            const ImU32 ink = U32(on ? col::Ink : hovered ? col::Text : col::Dim);
            const float ty = y + pad + (h - ImGui::GetTextLineHeight()) * 0.5f;
            dl->AddText(ImVec2(x + padX, ty), ink, tabs[i].first.c_str());
            const float nx = x + padX + ImGui::CalcTextSize(tabs[i].first.c_str()).x + countGap;
            dl->AddText(g_fonts.bold, countSize, ImVec2(nx, ty + (ImGui::GetTextLineHeight() - countSize) * 0.62f), ink, std::to_string(tabs[i].second).c_str());
            x += widths[i];
        }
        y += h + 2 * pad + rowGap;
    }
    ImGui::PopFont();
    ImGui::SetCursorScreenPos(ImVec2(p.x, y - rowGap));
    ImGui::Dummy(ImVec2(std::min(widest, maxW), 0));
    return chosen;
}
// One on/off row (like the Watch page's): title and help on the left, the switch at the right edge.
bool OptionRow(const char* id, const char* title, const char* detail, bool* value, bool first)
{
    const float inner = ImGui::GetContentRegionAvail().x, left = ImGui::GetCursorPosX(), right = left + inner;
    if (!first) {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x, p.y - 8 * S()), ImVec2(p.x + inner, p.y - 8 * S()), U32(col::Line), 1.0f);
        ImGui::Dummy(ImVec2(0, 4 * S()));
    }
    const float y = ImGui::GetCursorPosY();
    ImGui::PushTextWrapPos(left + inner - 80 * S());
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 3 * S()));
    Text(g_fonts.semibold, g_fonts.base, col::Text, title);
    if (detail && *detail)
        BriefHelp(title, detail, left + inner - 80 * S(), g_fonts.base * 0.82f);
    ImGui::PopStyleVar();
    ImGui::PopTextWrapPos();
    const float after = ImGui::GetCursorPosY();
    ImGui::SetCursorPos(ImVec2(right - 54 * S(), CenteredY(y, after - y - 3 * S(), 28 * S())));
    const bool changed = Switch(id, value);
    ImGui::SetCursorPos(ImVec2(left, std::max(after, ImGui::GetCursorPosY()) + 10 * S()));
    ImGui::Dummy(ImVec2(0, 0));
    return changed;
}

// A status line: "Windows  ● Allowed  reads what pops up on the desktop".
void SourceLine(const char* name, const alerts::SourceState& st, const char* what)
{
    using K = alerts::SourceState;
    const ImVec4 tone = st.kind == K::Ok ? col::Good : st.kind == K::Off || st.kind == K::Starting ? col::Dim : col::Warn;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float size = g_fonts.base * 0.85f, nameW = 96 * S(), dot = 4.5f * S();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float lh = LineHeightOf(g_fonts.semibold, size);
    dl->AddText(g_fonts.semibold, size, p, U32(col::Text), name);
    dl->AddCircleFilled(ImVec2(p.x + nameW + dot, p.y + lh * 0.55f), dot, U32(tone), 12);
    const float sx = p.x + nameW + dot * 2 + 8 * S();
    dl->AddText(g_fonts.semibold, size, ImVec2(sx, p.y), U32(tone), st.text.c_str());
    const float wx = sx + g_fonts.semibold->CalcTextSizeA(size, FLT_MAX, 0, st.text.c_str()).x + 10 * S();
    const float room = p.x + ImGui::GetContentRegionAvail().x - wx;
    if (what && room > 60 * S()) {
        dl->PushClipRect(ImVec2(wx, p.y), ImVec2(wx + room, p.y + lh), true);
        dl->AddText(g_fonts.regular, size, ImVec2(wx, p.y), U32(col::Dim), what);
        dl->PopClipRect();
    }
    ImGui::Dummy(ImVec2(ImGui::GetContentRegionAvail().x, lh + 8 * S()));
}

} // namespace

void TakeAddonNotifications(addons::Host& host, alerts::Store& store)
{
    for (const addons::NotifyPost& p : host.TakePosts())
        store.PostFromAddon(p.addonFile, p.addonName, p.kind, p.kindPopup, p.title, p.body, p.detail, p.key, p.problem, static_cast<int64_t>(p.time), p.replayed, p.noPopup);
}

void DrawNotificationsPage(Ui& ui, float width)
{
    alerts::Store* store = ui.alerts;
    if (!store) {
        PageTitleRow("Notifications", "", width, {});
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim, "Notifications aren't available here.");
        return;
    }
    const auto& list = store->List();
    const int unread = store->Unread();
    char sub[64];
    if (list.empty())
        snprintf(sub, sizeof(sub), "nothing yet");
    else if (unread > 0)
        snprintf(sub, sizeof(sub), "%d new \xc2\xb7 %d in all", unread, static_cast<int>(list.size()));
    else
        snprintf(sub, sizeof(sub), "%d in all", static_cast<int>(list.size()));
    const int clicked = PageTitleRow("Notifications", sub, width, { { "Mark all read", unread > 0 }, { "Clear all", !list.empty() } });
    if (clicked == 0)
        store->MarkAllRead();
    else if (clicked == 1)
        store->Clear();

    const float gap = 36 * S(), rightW = std::min(470 * S(), width * 0.4f), leftW = width - rightW - gap;
    const float colTop = ImGui::GetCursorPosY(), colLeft = ImGui::GetCursorPosX();
    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    alerts::Settings settings = store->Get();

    // ---- left: the list
    ImGui::BeginGroup();
    // Tabs: All, Windows, Apps, then one per add-on that posts notifications (notify.*).
    static int tab = std::getenv("FVR_SHOT_ALERTS_TAB") ? std::atoi(std::getenv("FVR_SHOT_ALERTS_TAB")) : 0; // 0 all, 1 Windows, 2 Apps, 3.. the add-ons in addonTabs (screenshots: FVR_SHOT_ALERTS_TAB)
    int counts[3] = { static_cast<int>(list.size()), 0, 0 };
    for (const alerts::Alert& a : list)
        if (a.source == alerts::Source::Windows)
            ++counts[1];
        else if (a.source == alerts::Source::Apps)
            ++counts[2];
    std::vector<addons::Addon*> addonTabs;
    if (ui.addons)
        for (const auto& a : ui.addons->List())
            if (a->enabled && a->notifying && !a->notifyGeneral && store->AddonOn(a->fileName)) // (its bell on the Add-ons page; general ones: only in All)
                addonTabs.push_back(a.get());
    std::vector<std::pair<std::string, int>> tabList = { { "All", counts[0] }, { "Windows", counts[1] }, { "Apps", counts[2] } };
    for (const addons::Addon* a : addonTabs) {
        int n = 0;
        for (const alerts::Alert& al : list)
            n += al.source == alerts::Source::Addon && al.addonFile == a->fileName ? 1 : 0;
        tabList.push_back({ a->name.empty() ? a->fileName : a->name, n });
    }
    if (tab >= static_cast<int>(tabList.size()))
        tab = 0;
    if (std::getenv("FVR_SHOT_ALERTS_MORE_TABS")) // (screenshots: more add-on tabs than fit on one row)
        for (const char* n : { "Survive the Night", "SlashCo", "Battery" })
            tabList.push_back({ n, 12 });
    tab = SourceTabs(tab, tabList, leftW);
    const addons::Addon* tabAddon = tab >= 3 ? addonTabs[tab - 3] : nullptr;
    ImGui::Dummy(ImVec2(0, 8 * S()));
    BeginCard("alerts", leftW);
    {
        const float inner = ImGui::GetContentRegionAvail().x, left = ImGui::GetCursorPosX(), right = left + inner;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        constexpr float kIcon = 50;
        int shown = 0, hidden = 0;
        bool earlierLabel = false, newLabel = false;
        uint64_t remove = 0;
        for (const alerts::Alert& a : list) {
            if ((tab == 1 && a.source != alerts::Source::Windows) || (tab == 2 && a.source != alerts::Source::Apps) ||
                (tabAddon && (a.source != alerts::Source::Addon || a.addonFile != tabAddon->fileName)))
                continue;
            if (shown >= 80) {
                ++hidden;
                continue;
            }
            if (!a.read && !newLabel) {
                newLabel = true;
                CardLabel("NEW");
            } else if (a.read && !earlierLabel) {
                earlierLabel = true;
                if (shown > 0)
                    ImGui::Dummy(ImVec2(0, 6 * S()));
                CardLabel("EARLIER", col::Dim);
            } else if (shown > 0) {
                const ImVec2 p = ImGui::GetCursorScreenPos();
                dl->AddLine(ImVec2(p.x, p.y - 7 * S()), ImVec2(p.x + inner, p.y - 7 * S()), U32(col::Line), 1.0f);
                ImGui::Dummy(ImVec2(0, 6 * S()));
            }
            ++shown;
            ImGui::PushID(static_cast<int>(a.id));
            const ImVec4 tone = a.tone == alerts::Tone::Problem ? col::Warn : kSourceTone[static_cast<int>(a.source)];
            const float top = ImGui::GetCursorPosY(), ts = kIcon * S();
            const bool muted = store->Muted(a.app);

            // Icon tile: the app's first letter in ink on the source's color.
            const ImVec2 tp = ImGui::GetCursorScreenPos();
            const ImTextureID avatar = a.icon.empty() ? 0 : ThumbTexture("icon:" + a.icon); // the sender's (Discord)
            if (avatar)
                dl->AddImageRounded(avatar, tp, ImVec2(tp.x + ts, tp.y + ts), ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, a.read ? 191 : 255), 14 * S());
            else
                dl->AddRectFilled(tp, ImVec2(tp.x + ts, tp.y + ts), U32(tone, a.read ? 0.75f : 1.0f), 14 * S());
            if (!avatar) {
                std::string letter = a.app.empty() ? "?" : a.app.substr(0, 1);
                if (letter[0] >= 'a' && letter[0] <= 'z')
                    letter[0] = static_cast<char>(letter[0] - 32);
                const float ls = ts * 0.55f;
                const ImVec2 lsz = g_fonts.bold->CalcTextSizeA(ls, FLT_MAX, 0, letter.c_str());
                dl->AddText(g_fonts.bold, ls, ImVec2(tp.x + (ts - lsz.x) * 0.5f, tp.y + (ts - lsz.y) * 0.5f), U32(col::Ink), letter.c_str());
            }

            // Right end: when (and how many times), or, while pointed at, Mute and Remove.
            const float sideW = 150 * S();
            ImGui::SetCursorPos(ImVec2(left + (kIcon + 18) * S(), top));
            ImGui::BeginGroup();
            ImGui::PushTextWrapPos(right - sideW - 12 * S());
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 2 * S()));
            {
                const std::string title = a.title.empty() ? a.app : a.title;
                Text(g_fonts.semibold, g_fonts.base * 1.02f, a.read ? col::Text : col::Text, title.c_str());
                if (!a.read) { // the unread dot after the title
                    const ImVec2 r = ImGui::GetItemRectMax();
                    const float d = 4.5f * S();
                    const float tw = g_fonts.semibold->CalcTextSizeA(g_fonts.base * 1.02f, FLT_MAX, right - sideW - 12 * S() - ImGui::GetItemRectMin().x, title.c_str()).x;
                    dl->AddCircleFilled(ImVec2(ImGui::GetItemRectMin().x + tw + 12 * S(), r.y - LineHeightOf(g_fonts.semibold, g_fonts.base * 1.02f) * 0.5f), d,
                        U32(col::Accent), 12);
                }
            }
            if (!a.body.empty() || settings.hideText) {
                const std::string body = settings.hideText ? "Message hidden" : a.body.size() > 400 ? a.body.substr(0, 400) + "\xe2\x80\xa6" : a.body;
                Text(g_fonts.regular, g_fonts.base * 0.88f, settings.hideText ? col::Track : col::Dim, body.c_str());
            }
            if (!a.detail.empty() && !settings.hideText) // an add-on's raw line, small
                Text(g_fonts.regular, g_fonts.base * 0.7f, ImVec4(0.43f, 0.41f, 0.53f, 1), a.detail.c_str());
            {
                std::string meta = a.app + (a.source == alerts::Source::Windows ? "  \xc2\xb7  Windows" : a.source == alerts::Source::Apps ? "  \xc2\xb7  app" : "  \xc2\xb7  add-on");
                if (muted)
                    meta += "  \xc2\xb7  muted";
                Text(g_fonts.regular, g_fonts.base * 0.72f, ImVec4(0.49f, 0.47f, 0.6f, 1), meta.c_str());
            }
            ImGui::PopStyleVar();
            ImGui::PopTextWrapPos();
            ImGui::EndGroup();
            const float bottom = std::max(ImGui::GetItemRectMax().y - ImGui::GetWindowPos().y + ImGui::GetScrollY(), top + ts);
            const ImVec2 rowMin(ImGui::GetWindowPos().x + left - ImGui::GetScrollX(), ImGui::GetWindowPos().y + top - ImGui::GetScrollY());
            const ImVec2 rowMax(rowMin.x + inner, rowMin.y + (bottom - top));
            const bool hover = ImGui::IsMouseHoveringRect(rowMin, rowMax) || ImGui::IsMouseHoveringRect(ImVec2(rowMax.x - sideW, rowMin.y), rowMax);
            if (hover) {
                ImGui::SetCursorPos(ImVec2(right - sideW, top));
                ImGui::BeginGroup();
                ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.8f);
                const std::string muteLabel = muted ? "Unmute" : "Mute 1 h";
                if (GhostButton(muteLabel.c_str(), ImVec2(12, 5)))
                    muted ? store->Unmute(a.app) : store->Mute(a.app, 60);
                if (GhostButton("Remove", ImVec2(12, 5)))
                    remove = a.id;
                ImGui::PopFont();
                ImGui::EndGroup();
            } else {
                const std::string when = alerts::Ago(a.time, now);
                const float size = g_fonts.base * 0.78f;
                const float w = g_fonts.regular->CalcTextSizeA(size, FLT_MAX, 0, when.c_str()).x;
                const ImVec2 wp(ImGui::GetWindowPos().x + right - w - ImGui::GetScrollX(), rowMin.y + 3 * S());
                dl->AddText(g_fonts.regular, size, wp, U32(ImVec4(0.43f, 0.41f, 0.53f, 1)), when.c_str());
                if (a.count > 1) {
                    char c[16];
                    snprintf(c, sizeof(c), "\xc3\x97%d", a.count);
                    const float cw = g_fonts.bold->CalcTextSizeA(size, FLT_MAX, 0, c).x;
                    dl->AddText(g_fonts.bold, size, ImVec2(ImGui::GetWindowPos().x + right - cw - ImGui::GetScrollX(), wp.y + size * 1.4f), U32(col::Warn), c);
                }
            }
            ImGui::SetCursorPos(ImVec2(left, bottom + 14 * S()));
            ImGui::Dummy(ImVec2(0, 0));
            ImGui::PopID();
        }
        if (shown == 0) {
            const char* empty = tabAddon ? "Nothing from this add-on yet." : tab == 1 ? "Nothing from Windows yet." : tab == 2 ? "Nothing from apps yet." : "Nothing yet. What pops up on the desktop, and what apps like VRCX send to VR overlays, shows up here.";
            ImGui::PushTextWrapPos(right);
            Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim, empty);
            ImGui::PopTextWrapPos();
        }
        if (hidden > 0) {
            char more[48];
            snprintf(more, sizeof(more), "and %d earlier", hidden);
            Text(g_fonts.regular, g_fonts.base * 0.8f, col::Dim, more);
        }
        if (remove)
            store->Remove(remove);
    }
    EndCard();
    ImGui::EndGroup();
    const float leftBottom = ImGui::GetCursorPosY();

    // ---- right: what to collect, where it comes from, mutes
    ImGui::SetCursorPos(ImVec2(colLeft + leftW + gap, colTop));
    ImGui::BeginGroup();
    if (tabAddon) { // an add-on's tab: what it says about now (notify.summary), and its kinds' switches
        BeginCard("alert_addon", rightW);
        std::string label = tabAddon->name.empty() ? tabAddon->fileName : tabAddon->name;
        for (char& ch : label)
            ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        CardLabel(label.c_str());
        if (tabAddon->busy) {
            Text(g_fonts.semibold, g_fonts.base * 0.85f, col::Warn, settings.quietBusy ? "Busy right now: pop-ups wait" : "Says you're busy right now");
            ImGui::Dummy(ImVec2(0, 4 * S()));
        }
        if (!tabAddon->notifySummary.empty()) {
            const float w = ImGui::GetContentRegionAvail().x;
            const HudGroups groups = { { const_cast<addons::Addon*>(tabAddon), &tabAddon->notifySummary } };
            const float h = DrawHudContent(groups, nullptr, ImVec2(0, 0), w, 1.0f);
            const ImVec2 at = ImGui::GetCursorScreenPos();
            DrawHudContent(groups, ImGui::GetWindowDrawList(), at, w, 1.0f);
            ImGui::Dummy(ImVec2(w, h + 10 * S()));
        }
        if (!tabAddon->notifyKinds.empty()) {
            CardLabel("POP UP IN FRONT OF ME");
            bool first = true;
            for (const addons::NotifyKind& k : tabAddon->notifyKinds) {
                bool on = store->KindPopup(tabAddon->fileName, k.id, k.popup);
                if (OptionRow(("kind_" + k.id).c_str(), k.label.c_str(), on ? "Pops up in front of you" : "Only in the list", &on, first))
                    store->SetKindPopup(tabAddon->fileName, k.id, on);
                first = false;
            }
        }
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
        Text(g_fonts.regular, g_fonts.base * 0.74f, ImVec4(0.49f, 0.47f, 0.6f, 1), "From an add-on: it decides what to post, and these switches decide what pops up.");
        ImGui::PopTextWrapPos();
        EndCard();
        ImGui::Dummy(ImVec2(0, 14 * S()));
    }
    BeginCard("alert_opts", rightW);
    CardLabel("COLLECT");
    bool changed = false;
    changed |= OptionRow("windows", "Windows notifications", "Discord, messages, anything that pops up on the desktop", &settings.windows, true);
    changed |= OptionRow("apps", "Apps", "VRCX and other apps that send notifications to VR overlays", &settings.apps, false);
    changed |= OptionRow("popup", "Pop up in front of me", "New ones show low in your view in VR. Off: only collected here", &settings.popup, false);
    // Eye-only options: only with eye tracking (a Quest Pro with it on). Without it, pop-ups come up in the middle.
    if (ui.eyesAvailable)
        changed |= OptionRow("eyes", "Use my eyes (Quest Pro)", "Pop-ups wait at the top left: look for a second to open, look at a button and pull the trigger, grip puts it away", &settings.eyes, false);
    if (ui.eyesAvailable && settings.eyes)
        changed |= OptionRow("eyesfollow", "Follow my head", "The pop-up stays at the top left of your view as you turn. Off: it stays where it appeared", &settings.eyesFollow, false);
    changed |= OptionRow("busy", "Wait while I'm busy", "Pop-ups hold back while an add-on says you're in the middle of something", &settings.quietBusy, false);
    changed |= OptionRow("hide", "Hide message text", "For streaming: who it's from, not what they said", &settings.hideText, false);
    if (ui.eyesAvailable && discord::kEnabled) // (Discord voice: the developer's own build only)
        changed |= OptionRow("voiceview", "Discord: who's talking in view", "People show at the top right of your view while they talk, gray when they stop, gone 2 s later; look at it for the controls. Off: the watch's headset button instead", &settings.voiceInView, false);
    if (changed)
        store->Set(settings);

    ImGui::Dummy(ImVec2(0, 4 * S()));
    CardLabel("WHERE THEY COME FROM");
    const alerts::SourceState win = store->State(alerts::Source::Windows), apps = store->State(alerts::Source::Apps);
    SourceLine("Windows", win, "what shows on the desktop");
    SourceLine("Apps", apps, apps.kind == alerts::SourceState::Busy ? "it gets them instead" : "XSOverlay's notification port");
    if (win.kind == alerts::SourceState::Denied) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
        Text(g_fonts.regular, g_fonts.base * 0.8f, col::Dim, "Windows only shares notifications with apps you allow. Turn on notification access, then switch Windows notifications off and on here.");
        ImGui::PopTextWrapPos();
        if (GhostButton("Open Windows settings", ImVec2(14, 6)))
            ShellExecuteW(nullptr, L"open", L"ms-settings:privacy-notifications", nullptr, nullptr, SW_SHOWNORMAL);
    }
    {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
        Text(g_fonts.regular, g_fonts.base * 0.74f, ImVec4(0.49f, 0.47f, 0.6f, 1),
            "Only what Windows actually shows: nothing comes through Do not disturb, or from an app you're looking at on the desktop. The text stays in memory and is never saved.");
        ImGui::PopTextWrapPos();
    }
    if (!settings.mutedUntil.empty()) {
        ImGui::Dummy(ImVec2(0, 6 * S()));
        CardLabel("MUTED");
        std::string unmute;
        for (const auto& [app, until] : settings.mutedUntil) {
            ImGui::PushID(app.c_str());
            const std::time_t t = static_cast<std::time_t>(until);
            std::tm tm{};
            localtime_s(&tm, &t);
            char line[160];
            snprintf(line, sizeof(line), "%s until %02d:%02d", app.c_str(), tm.tm_hour, tm.tm_min);
            const float y = ImGui::GetCursorPosY();
            Text(g_fonts.semibold, g_fonts.base * 0.85f, col::Text, line);
            ImGui::SameLine();
            ImGui::SetCursorPos(ImVec2(ImGui::GetWindowContentRegionMax().x - 110 * S(), y - 4 * S()));
            if (GhostButton("Unmute", ImVec2(12, 4)))
                unmute = app;
            ImGui::PopID();
        }
        if (!unmute.empty())
            store->Unmute(unmute);
    }
    EndCard();
    ImGui::EndGroup();
    ImGui::SetCursorPos(ImVec2(colLeft, std::max(leftBottom, ImGui::GetCursorPosY())));
    ImGui::Dummy(ImVec2(0, 0));
}

} // namespace panel
