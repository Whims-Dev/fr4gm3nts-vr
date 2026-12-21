// The panel's frame: tab bar, page switching, and the bottom bars (restart SteamVR, undo toast).

#include "panel.h"
#include "alerts.h"
#include "text.h"

namespace panel {

// The game SteamVR is running right now (pid + exe name), if any.
DWORD RunningGame(std::string* name)
{
    vr::IVRApplications* apps = vr::VRApplications();
    const uint32_t pid = apps ? apps->GetCurrentSceneProcessId() : 0;
    if (!pid)
        return 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W e{ sizeof(e) };
        for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e)) {
            if (e.th32ProcessID == pid) {
                *name = text::Utf8(e.szExeFile);
                if (name->size() > 4 && _stricmp(name->c_str() + name->size() - 4, ".exe") == 0)
                    name->resize(name->size() - 4);
                break;
            }
        }
        CloseHandle(snap);
    }
    // SteamVR's own home / dashboard don't count as a game to warn about.
    if (name->empty() || _stricmp(name->c_str(), "steamtours") == 0 || _stricmp(name->c_str(), "vrdashboard") == 0)
        return 0;
    return pid;
}

// Floating bars along the bottom of the page: "N changes need a restart" and the Undo toast.
// They live in their own top-level window, above the page (child windows of the main window
// can end up drawn under the page's cards).
int g_shotScroll = 0; // --scroll N: the page scrolled down N pixels
bool g_shotNoToast = false; // --screenshot --no-toast: no floating bars, so they don't cover the page's bottom

static void DrawBottomBars(DriverLink& link, Ui& ui, float contentX, float contentW)
{
    if (g_shotNoToast)
        return;
    ImGuiIO& io = ImGui::GetIO();
    const float barH = g_fonts.base * 3.0f, gap = 10 * S();
    const bool showToast = ImGui::GetTime() - ui.toast.shownAt < 6.0 && !ui.toast.undo.empty();
    int pending = 0;
    for (const SettingRow& r : link.settings)
        pending += r.pending ? 1 : 0;
    const int bars = (showToast ? 1 : 0) + (pending > 0 ? 1 : 0);
    if (bars == 0)
        return;
    const float total = bars * barH + (bars - 1) * gap;
    ImGui::SetNextWindowPos(ImVec2(contentX, io.DisplaySize.y - 18 * S() - total));
    ImGui::SetNextWindowSize(ImVec2(contentW, total));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("##bars", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
            ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::PopStyleVar();
    float bottom = total;
    auto bar = [&](const char* id, const ImVec4& accent, float w) {
        ImGui::SetCursorPos(ImVec2((contentW - w) * 0.5f, bottom - barH));
        bottom -= barH + gap;
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.09f, 0.10f, 0.14f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(accent.x, accent.y, accent.z, 0.55f));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, barH * 0.5f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::BeginChild(id, ImVec2(w, barH), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    };
    auto endBar = [] {
        ImGui::EndChild();
        ImGui::PopStyleVar(3);
        ImGui::PopStyleColor(2);
    };
    // Text on the left, one compact button on the right, both centered on the bar.
    auto row = [&](const char* text, const ImVec4& c, const char* button) {
        const float w = ImGui::GetWindowWidth();
        ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.95f);
        const float th = ImGui::GetTextLineHeight();
        ImGui::PopFont();
        ImGui::SetCursorPos(ImVec2(26 * S(), (barH - th) * 0.5f));
        Text(g_fonts.semibold, g_fonts.base * 0.95f, c, text);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(18 * S(), 6 * S()));
        const float bw = ImGui::CalcTextSize(button).x + 36 * S();
        const float bh = ImGui::GetFontSize() + 12 * S();
        ImGui::SetCursorPos(ImVec2(w - bw - 14 * S(), (barH - bh) * 0.5f));
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(col::Accent.x, col::Accent.y, col::Accent.z, 0.14f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(col::Accent.x, col::Accent.y, col::Accent.z, 0.28f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(col::Accent.x, col::Accent.y, col::Accent.z, 0.40f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, bh * 0.5f);
        const bool clicked = PillButton(button);
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(3);
        return clicked;
    };

    // Undo toast, for 6 seconds after a change.
    if (showToast) {
        bar("##toast", col::Accent, std::min(contentW, 760 * S()));
        if (row(ui.toast.text.c_str(), col::Text, "Undo")) {
            for (const auto& [key, old] : ui.toast.undo) {
                if (SettingRow* r = FindSetting(link, key.c_str())) {
                    r->value = old;
                    link.Set(*r);
                }
            }
            ui.toast.undo.clear();
        }
        endBar();
    }

    // Restart-only settings changed since SteamVR started.
    if (pending > 0) {
        bar("##restart", col::Accent2, std::min(contentW, 760 * S()));
        char t[192];
        bool displayOnly = pending == 1;
        for (const SettingRow& r : link.settings)
            displayOnly = displayOnly && (!r.pending || r.key == "headsetDisplay");
        if (displayOnly)
            snprintf(t, sizeof(t), "Restart SteamVR to fill this headset's whole view");
        else { // what's waiting, by name: "Encoder quality and Finger tracking wait for a SteamVR restart"
            std::vector<std::string> names;
            for (const SettingRow& r : link.settings)
                if (r.pending)
                    names.push_back(r.label.substr(0, r.label.find(" (")));
            std::string list;
            if (names.size() > 2)
                list = names[0] + ", " + names[1] + " and " + std::to_string(names.size() - 2) + " more";
            else if (names.size() == 2)
                list = names[0] + " and " + names[1];
            else if (!names.empty())
                list = names[0];
            snprintf(t, sizeof(t), "%s %s for a SteamVR restart", list.c_str(), names.size() == 1 ? "waits" : "wait");
        }
        const bool confirming = ImGui::GetTime() < ui.confirmUntil;
        if (ui.restarting) {
            row("Restarting SteamVR... your headset reconnects by itself", col::Accent, "...");
        } else if (confirming) {
            const std::string q = "This also closes " + ui.confirmGame + ".";
            if (row(q.c_str(), col::Warn, "Restart anyway")) {
                std::string name;
                ui.restarting = StartRestartHelper(RunningGame(&name));
                if (!ui.restarting)
                    link.Command("restart"); // fallback: SteamVR's own restart prompt (on the desktop)
            }
        } else if (row(t, col::Text, "Restart SteamVR")) {
            std::string game;
            if (RunningGame(&game)) {
                ui.confirmGame = game; // ask first, here in VR, instead of SteamVR asking on the desktop
                ui.confirmUntil = ImGui::GetTime() + 8.0;
            } else {
                ui.restarting = StartRestartHelper(0);
                if (!ui.restarting)
                    link.Command("restart");
            }
        }
        endBar();
    }
    ImGui::End();
}

// Page icons for the top bar, drawn on a 24-unit grid (same shapes as the docs/mockups SVGs).
static const ImVec4 kAmber(0.961f, 0.745f, 0.310f, 1.0f); // #f5be4f, waiting / connecting

void DrawPageIcon(ImDrawList* dl, const char* page, ImVec2 c, float size, ImU32 color)
{
    const float u = size / 24.0f, th = 2.4f * u;
    auto P = [&](float x, float y) { return ImVec2(c.x + (x - 12) * u, c.y + (y - 12) * u); };
    constexpr float kPi = 3.14159265f;
    auto line = [&](std::initializer_list<ImVec2> pts) {
        for (const ImVec2& q : pts)
            dl->PathLineTo(q);
        dl->PathStroke(color, ImDrawFlags_None, th);
    };
    auto arc = [&](float cx, float cy, float r, float a0, float a1) {
        dl->PathArcTo(P(cx, cy), r * u, a0, a1, 24);
        dl->PathStroke(color, ImDrawFlags_None, th);
    };
    auto dot = [&](float x, float y, float r) { dl->AddCircleFilled(P(x, y), r * u, color, 16); };
    const std::string n = page;
    if (n == "Home") { // a house: roof and walls, a door
        line({ P(3, 11.5f), P(12, 3.5f), P(21, 11.5f) });
        line({ P(5.5f, 9.5f), P(5.5f, 20), P(18.5f, 20), P(18.5f, 9.5f) });
        dl->AddRectFilled(P(10, 13.5f), P(14, 20), color, 1.2f * u);
    } else if (n == "Soundboard") { // four pads, one lit
        const float t = 1.8f * u, h = t * 0.5f; // (outlines drawn inside each pad's square)
        dl->AddRect(P(3 + h / u, 3 + h / u), P(11 - h / u, 11 - h / u), color, 1.5f * u, 0, t);
        dl->AddRectFilled(P(13, 3), P(21, 11), color, 1.5f * u);
        dl->AddRect(P(3 + h / u, 13 + h / u), P(11 - h / u, 21 - h / u), color, 1.5f * u, 0, t);
        dl->AddRect(P(13 + h / u, 13 + h / u), P(21 - h / u, 21 - h / u), color, 1.5f * u, 0, t);
    } else if (n == "Overview") { // gauge
        arc(12, 16, 8, kPi, 2 * kPi);
        line({ P(12, 16), P(16.5f, 11) });
        dot(12, 16, 1.9f);
    } else if (n == "Picture") { // image
        dl->AddRect(P(3, 5), P(21, 19), color, 3 * u, 0, th);
        line({ P(4, 16), P(8, 12), P(12, 16), P(15, 13), P(20, 18) });
        dot(16, 9, 1.7f);
    } else if (n == "Display") { // headset
        dl->PathArcTo(P(6, 9.5f), 3.5f * u, kPi, 1.5f * kPi, 8);
        dl->PathArcTo(P(18, 9.5f), 3.5f * u, 1.5f * kPi, 2 * kPi, 8);
        dl->PathArcTo(P(18, 12.5f), 3.5f * u, 0, 0.5f * kPi, 8);
        dl->PathLineTo(P(15, 16));
        dl->PathLineTo(P(13, 13.5f));
        dl->PathLineTo(P(11, 13.5f));
        dl->PathLineTo(P(9, 16));
        dl->PathArcTo(P(6, 12.5f), 3.5f * u, 0.5f * kPi, kPi, 8);
        dl->PathStroke(color, ImDrawFlags_Closed, th);
    } else if (n == "Audio") { // speaker
        const ImVec2 body[] = { P(4, 9.5f), P(7.5f, 9.5f), P(12, 5.5f), P(12, 18.5f), P(7.5f, 14.5f), P(4, 14.5f) };
        dl->AddConvexPolyFilled(body, 6, color);
        dl->AddPolyline(body, 6, color, ImDrawFlags_Closed, th * 0.6f);
        arc(12.15f, 12, 4.5f, -0.73f, 0.73f);
        arc(12.7f, 12, 8, -0.76f, 0.76f);
    } else if (n == "Controllers" && g_iconControllers) { // gamepad (a texture: see render.cpp MakeIcons)
        dl->AddImage(ImTextureRef(g_iconControllers), P(0, 0), P(24, 24), ImVec2(0, 0), ImVec2(1, 1), color);
    } else if (n == "Play space") { // floor ellipse with an up arrow
        dl->AddEllipse(P(12, 16), ImVec2(9 * u, 4 * u), color, 0, 32, th);
        line({ P(12, 4), P(12, 13) });
        line({ P(9, 7), P(12, 4), P(15, 7) });
    } else if (n == "Face & eyes") { // smiley
        dl->AddCircle(P(12, 12), 9 * u, color, 32, th);
        dot(8.8f, 10, 1.5f);
        dot(15.2f, 10, 1.5f);
        arc(12, 12.17f, 4.5f, 2.46f, 0.68f);
    } else if (n == "Watch") { // watch
        dl->AddRect(P(6, 6.5f), P(18, 17.5f), color, 3 * u, 0, th);
        line({ P(9, 6.5f), P(9.5f, 3), P(14.5f, 3), P(15, 6.5f) });
        line({ P(9, 17.5f), P(9.5f, 21), P(14.5f, 21), P(15, 17.5f) });
        line({ P(12, 9.5f), P(12, 12), P(14, 13.2f) });
    } else if (n == "Gadgets") { // sparkles: a big four-pointed star and two small ones
        auto star = [&](float x, float y, float r, float waist) {
            const ImVec2 pts[8] = { P(x, y - r), P(x + waist, y - waist), P(x + r, y), P(x + waist, y + waist),
                                    P(x, y + r), P(x - waist, y + waist), P(x - r, y), P(x - waist, y - waist) };
            dl->AddConcavePolyFilled(pts, 8, color);
        };
        star(11, 9.5f, 7.5f, 1.9f);
        star(18.5f, 17, 3.6f, 1.0f);
        star(6, 18, 2.8f, 0.8f);
    } else if (n == "Debug") { // a beetle, solid: two shell halves (the gap is the seam), head, antennae, legs
        for (int side = -1; side <= 1; side += 2) {
            const float s = static_cast<float>(side), cx = 12 + s * 0.9f;
            dl->PathLineTo(P(cx, 10.2f));
            dl->PathLineTo(P(cx + s * 5, 10.2f));
            dl->PathLineTo(P(cx + s * 5, 14.6f));
            if (side < 0)
                dl->PathArcTo(P(cx, 14.6f), 5 * u, kPi, 0.5f * kPi, 12);
            else
                dl->PathArcTo(P(cx, 14.6f), 5 * u, 0, 0.5f * kPi, 12);
            dl->PathFillConvex(color);
            line({ P(12 + s * 5.4f, 12.4f), P(12 + s * 9, 10.2f) }); // (legs start inside the shell)
            line({ P(12 + s * 5.4f, 15.3f), P(12 + s * 9.6f, 15.3f) });
            line({ P(12 + s * 4.6f, 17.8f), P(12 + s * 8.6f, 20.6f) });
            line({ P(12 + s * 1.4f, 6.6f), P(12 + s * 3.6f, 3.6f) });
        }
        dl->PathArcTo(P(12, 8.9f), 3 * u, kPi, 2 * kPi, 12); // head
        dl->PathFillConvex(color);
    } else if (n == "Notifications") { // a bell: dome and flared skirt (filled), the clapper below
        dl->PathArcTo(P(12, 9), 6 * u, kPi, 2 * kPi, 16);
        dl->PathLineTo(P(18, 12.5f));
        dl->PathLineTo(P(20, 16.5f));
        dl->PathLineTo(P(4, 16.5f));
        dl->PathLineTo(P(6, 12.5f));
        dl->PathFillConvex(color);
        dl->PathArcTo(P(12, 18.3f), 2.6f * u, 0, kPi, 12);
        dl->PathStroke(color, ImDrawFlags_None, th);
    } else if (n == "Add-ons" && g_iconAddons) { // puzzle piece (a texture: see render.cpp MakeIcons)
        dl->AddImage(ImTextureRef(g_iconAddons), P(0, 0), P(24, 24), ImVec2(0, 0), ImVec2(1, 1), color);
    }
}

void DrawPanel(DriverLink& link, Ui& ui)
{
    if (!g_updaterStarted) {
        g_updaterStarted = true;
        g_updater.Init();
    }
    g_updater.Tick();
    ui.Record(link);
    ui.sys = &link.system;
    ApplyTuneResult(link, ui); // whichever page started the test
    VoiceSync(link, ui);       // the voice changer to the driver, whichever page is open
    link.SetLevelsWanted(std::strcmp(kPages[ui.page], "Audio") == 0 || ui.levelsForWatch); // meters poll fast; only when looked at
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("FragmentsVR", nullptr,
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBringToFrontOnFocus);
    const float k = S();
    const ImVec2 D = io.DisplaySize;
    ImDrawList* bg = ImGui::GetWindowDrawList();
    const bool streaming = link.connected && link.StatB("streaming");

    // ---- backdrop: flat near-black (no glows or effects: they cost frame time in VR)
    bg->AddRectFilled(ImVec2(0, 0), D, U32(col::Bg));

    // ---- top bar: logo (with the connection dot), icon tabs with their names
    const float barH = 80 * k;
    bg->AddLine(ImVec2(0, barH), ImVec2(D.x, barH), U32(col::Line), 1.0f);
    const float logoS = 46 * k;
    const ImVec2 logoP(24 * k, (barH - logoS) * 0.5f);
    if (ui.logo) {
        ImGui::SetCursorPos(logoP);
        ImGui::Image(ImTextureRef(ui.logo), ImVec2(logoS, logoS));
    }
    {
        const char* state;
        ImVec4 c;
        if (!link.connected) {
            state = "Driver not running";
            c = col::Bad;
        } else if (streaming) {
            state = "Streaming";
            c = col::Good;
        } else if (link.StatB("connected")) {
            state = "Connecting";
            c = kAmber;
        } else {
            state = "Waiting for headset";
            c = kAmber;
        }
        // Status dot on the logo's lower-right corner; pointing at the logo says it in words.
        ImGui::SetCursorPos(logoP);
        ImGui::InvisibleButton("##logo", ImVec2(logoS, logoS));
        const bool hovered = ImGui::IsItemHovered();
        const ImVec2 lp = ImGui::GetItemRectMin();
        const ImVec2 dc(lp.x + logoS - 2 * k, lp.y + logoS - 2 * k);
        const float r = 8 * k;
        bg->AddCircleFilled(dc, r + 3 * k, U32(col::Bg), 24);
        bg->AddCircleFilled(dc, r, U32(c), 24);
        if (hovered) {
            ImDrawList* fg = ImGui::GetForegroundDrawList();
            const float fs = g_fonts.base * 0.8f;
            const ImVec2 ts = g_fonts.semibold->CalcTextSizeA(fs, FLT_MAX, 0, state);
            const ImVec2 tp(lp.x, lp.y + logoS + 12 * k);
            const ImVec2 pad(14 * k, 7 * k);
            fg->AddRectFilled(tp, ImVec2(tp.x + ts.x + pad.x * 2 + 18 * k, tp.y + ts.y + pad.y * 2), U32(col::Tile), 10 * k);
            fg->AddRect(tp, ImVec2(tp.x + ts.x + pad.x * 2 + 18 * k, tp.y + ts.y + pad.y * 2), U32(c, 0.6f), 10 * k, 0, 1.5f * k);
            fg->AddCircleFilled(ImVec2(tp.x + pad.x + 5 * k, tp.y + pad.y + ts.y * 0.5f), 5 * k, U32(c), 16);
            fg->AddText(g_fonts.semibold, fs, ImVec2(tp.x + pad.x + 18 * k, tp.y + pad.y), U32(col::Text), state);
        }
    }
    const bool faceEyes = HasFaceEyes(link);
    if (!faceEyes && std::strcmp(kPages[ui.page], "Face & eyes") == 0)
        ui.page = 0; // was open when the headset changed
    // The tab (kTabs) the open page belongs to, and its pages that can show.
    auto shown = [&](const char* page) { return page && (faceEyes || std::strcmp(page, "Face & eyes") != 0); };
    int tab = 0;
    for (int t = 0; t < IM_ARRAYSIZE(kTabs); ++t)
        for (const char* pg : kTabs[t].pages)
            if (pg && std::strcmp(pg, kPages[ui.page]) == 0)
                tab = t;
    ui.tabLast[tab] = ui.page;
    const bool unread = ui.alerts && ui.alerts->Unread() > 0;
    {
        float x = logoP.x + logoS + 30 * k;
        const float tabH = 64 * k, tabY = (barH - tabH) * 0.5f, padX = 22 * k, gap = 8 * k;
        const float fs = g_fonts.base * 0.74f, iconS = 30 * k;
        for (int i = 0; i < IM_ARRAYSIZE(kTabs); ++i) {
            const bool selected = tab == i;
            const char* name = kTabs[i].name;
            const ImVec2 ts = g_fonts.semibold->CalcTextSizeA(fs, FLT_MAX, 0, name);
            const ImVec2 size(std::max(ts.x, iconS) + padX * 2, tabH);
            ImGui::SetCursorPos(ImVec2(x, tabY));
            const ImVec2 p = ImGui::GetCursorScreenPos();
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("nav", size)) {
                if (ui.setupStep >= 0) { // a tab during the first-run setup: done with it (as Skip)
                    ui.setupStep = -1;
                    ui.wrist.setupDone = true;
                    if (ui.addons)
                        SaveWrist(ui.addons->Folder(), ui.wrist);
                }
                if (!selected) { // (back to the sub-page last open there)
                    const int last = ui.tabLast[i];
                    ui.page = last >= 0 ? last : PageOf(kTabs[i].pages[0]);
                }
            }
            const bool hovered = ImGui::IsItemHovered();
            ImGui::PopID();
            const float round = 18 * k;
            if (selected) {
                bg->AddRectFilled(ImVec2(p.x + 3 * k, p.y + 3 * k), ImVec2(p.x + size.x + 3 * k, p.y + size.y + 3 * k), U32(col::Accent2), round);
                bg->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), U32(col::Accent), round);
            } else if (hovered) {
                bg->AddRect(p, ImVec2(p.x + size.x, p.y + size.y), U32(col::Line), round, 0, 1.5f * k);
            }
            const ImU32 ink = selected ? U32(col::Ink) : U32(hovered ? col::Text : col::Dim);
            DrawPageIcon(bg, kTabs[i].icon, ImVec2(p.x + size.x * 0.5f, p.y + 6 * k + iconS * 0.5f), iconS, ink);
            if (unread && i == 0) { // something new in Notifications: a lime dot on Home
                const ImVec2 dc(p.x + size.x * 0.5f + iconS * 0.3f, p.y + 6 * k + iconS * 0.12f);
                bg->AddCircleFilled(dc, 6 * k, U32(selected ? col::Accent : col::Bg), 16);
                bg->AddCircleFilled(dc, 4.2f * k, U32(col::Good), 16);
            }
            bg->AddText(g_fonts.semibold, fs, ImVec2(p.x + (size.x - ts.x) * 0.5f, p.y + 6 * k + iconS + 2 * k), ink, name);
            x += size.x + gap;
        }
    }
    const float contentX = 40 * k;
    const float contentW = D.x - contentX * 2;

    // The first-run setup, once (page_setup.cpp): offered the first time the panel draws with its settings loaded.
    if (!ui.setupChecked && ui.addons) {
        ui.setupChecked = true;
        if (!ui.wrist.setupDone)
            ui.setupStep = 0;
    }

    // ---- page content
    const float top = barH + 18 * k;
    ImGui::SetCursorPos(ImVec2(contentX, top));
    ImGui::BeginChild("page", ImVec2(contentW + 14 * k, D.y - top), ImGuiChildFlags_None);
    if (g_shotScroll > 0)
        ImGui::SetScrollY(static_cast<float>(g_shotScroll));
    // Leaving the Notifications page marks what was on it read.
    g_pillRow.y = -1;
    if (ui.setupStep >= 0) { // (instead of the page)
        DrawSetup(link, ui, contentW);
        ImGui::EndChild();
        ImGui::End();
        DrawBottomBars(link, ui, contentX, contentW);
        return;
    }
    { // The tab's pages as pills (when it has more than one), like the Gadgets page's sections.
        int count = 0;
        for (const char* pg : kTabs[tab].pages)
            count += shown(pg);
        if (count > 1) {
            const float y = ImGui::GetCursorPosY() + 4 * k;
            float px = ImGui::GetCursorPosX() + 8 * k;
            for (const char* pg : kTabs[tab].pages) {
                if (!shown(pg))
                    continue;
                ImGui::SetCursorPos(ImVec2(px, y));
                const bool lit = std::strcmp(pg, "Notifications") == 0 && unread;
                if (SectionPill(pg, -1, std::strcmp(pg, kPages[ui.page]) == 0, lit, pg))
                    ui.page = PageOf(pg);
                px = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + ImGui::GetScrollX() + 12 * k;
            }
            g_pillRow = { y, px, 52 * k };
            ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX(), y + 52 * k + 14 * k));
            ImGui::Dummy(ImVec2(0, 0));
        }
    }
    static int lastPage = -1;
    if (lastPage >= 0 && lastPage != ui.page && std::strcmp(kPages[lastPage], "Notifications") == 0 && ui.alerts)
        ui.alerts->MarkAllRead();
    lastPage = ui.page;
    if (std::strcmp(kPages[ui.page], "Notifications") == 0) {
        DrawNotificationsPage(ui, contentW); // works without the driver
    } else if (std::strcmp(kPages[ui.page], "Add-ons") == 0) {
        DrawAddonsPage(ui, contentW); // works without the driver
    } else if (std::strcmp(kPages[ui.page], "Watch") == 0) {
        DrawWatchPage(ui, contentW);
    } else if (std::strcmp(kPages[ui.page], "Gadgets") == 0) {
        DrawGadgetsPage(link, ui, contentW); // the Viewfinder works without the driver
    } else if (std::strcmp(kPages[ui.page], "Soundboard") == 0) {
        DrawSoundboardPage(ui, contentW); // (adding and leveling sounds works without the driver)
    } else if (std::strcmp(kPages[ui.page], "Play space") == 0) {
        DrawPlaySpacePage(ui, contentW);
    } else if (std::strcmp(kPages[ui.page], "Debug") == 0) {
        DrawDebugPage(ui, contentW); // works without the driver (that's when it matters)
    } else if (!link.connected) {
        Text(g_fonts.regular, g_fonts.base, col::Dim,
            "Can't reach the FragmentsVR driver. Start SteamVR with FragmentsVR as the headset.");
    } else if (ui.page == 0) {
        DrawOverview(link, ui, contentW);
    } else {
        DrawSettingsPage(link, ui, kPages[ui.page], contentW);
    }
    g_pillRow.y = -1;
    if (!link.lastError.empty()) {
        ImGui::Dummy(ImVec2(0, 6 * k));
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Bad, link.lastError.c_str());
    }
    // Breathing room at the end; settings pages leave space for the floating Undo / restart bars.
    ImGui::Dummy(ImVec2(0, (ui.page == 0 ? 24 : 150) * k));
    ImGui::EndChild();
    ImGui::End();
    DrawBottomBars(link, ui, contentX, contentW);
    DrawBreakdown(link, ui);
}

} // namespace panel
