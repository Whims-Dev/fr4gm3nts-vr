// The panel's frame: tab bar, page switching, and the bottom bars (restart SteamVR, undo toast).

#include "panel.h"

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
                char buf[MAX_PATH * 2];
                WideCharToMultiByte(CP_UTF8, 0, e.szExeFile, -1, buf, sizeof(buf), nullptr, nullptr);
                *name = buf;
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
        ImGui::BeginChild(id, ImVec2(w, barH), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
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
        const bool clicked = ImGui::Button(button);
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
        char t[96];
        bool displayOnly = pending == 1;
        for (const SettingRow& r : link.settings)
            displayOnly = displayOnly && (!r.pending || r.key == "headsetDisplay");
        if (displayOnly)
            snprintf(t, sizeof(t), "Restart SteamVR to fill this headset's whole view");
        else
            snprintf(t, sizeof(t), pending == 1 ? "1 change needs a SteamVR restart" : "%d changes need a SteamVR restart", pending);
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
    link.SetLevelsWanted(std::strcmp(kPages[ui.page], "Audio") == 0); // meters poll fast; only when looked at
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

    // ---- top bar: logo, tabs, connection state
    const float barH = 72 * k;
    bg->AddLine(ImVec2(0, barH), ImVec2(D.x, barH), U32(col::Line), 1.0f);
    if (ui.logo) {
        ImGui::SetCursorPos(ImVec2(24 * k, (barH - 46 * k) * 0.5f));
        ImGui::Image(ImTextureRef(ui.logo), ImVec2(46 * k, 46 * k));
    }
    const bool faceEyes = HasFaceEyes(link);
    {
        float x = 24 * k + 46 * k + 22 * k;
        const float tabH = 46 * k, tabY = (barH - tabH) * 0.5f, padX = 15 * k, gap = 4 * k;
        for (int i = 0; i < IM_ARRAYSIZE(kPages); ++i) {
            if (!faceEyes && std::strcmp(kPages[i], "Face & eyes") == 0) {
                if (ui.page == i)
                    ui.page = 0; // was open when the headset changed
                continue;
            }
            const bool selected = ui.page == i;
            ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.92f);
            const ImVec2 ts = ImGui::CalcTextSize(kPages[i]);
            ImGui::PopFont();
            const ImVec2 size(ts.x + padX * 2, tabH);
            ImGui::SetCursorPos(ImVec2(x, tabY));
            const ImVec2 p = ImGui::GetCursorScreenPos();
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("nav", size))
                ui.page = i;
            const bool hovered = ImGui::IsItemHovered();
            ImGui::PopID();
            if (selected) {
                bg->AddRectFilled(ImVec2(p.x + 2.5f * k, p.y + 2.5f * k), ImVec2(p.x + size.x + 2.5f * k, p.y + size.y + 2.5f * k), U32(col::Accent2), size.y * 0.5f);
                bg->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), U32(col::Accent), size.y * 0.5f);
                bg->AddRect(p, ImVec2(p.x + size.x, p.y + size.y), U32(col::Ink), size.y * 0.5f, 0, 1.5f * k);
            } else if (hovered) {
                bg->AddRect(p, ImVec2(p.x + size.x, p.y + size.y), U32(col::Line), size.y * 0.5f, 0, 1.5f * k);
            }
            bg->AddText(g_fonts.semibold, g_fonts.base * 0.92f, ImVec2(p.x + padX, p.y + (size.y - ts.y) * 0.5f),
                selected ? U32(col::Ink) : U32(hovered ? col::Text : col::Dim), kPages[i]);
            x += size.x + gap;
        }
    }
    const float contentX = 40 * k;
    const float contentW = D.x - contentX * 2;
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
            c = col::Warn;
        } else {
            state = "Waiting for headset";
            c = col::Warn;
        }
        ImGui::PushFont(g_fonts.semibold, g_fonts.base * 0.9f);
        const float pillW = ImGui::CalcTextSize(state).x + 50 * k;
        ImGui::PopFont();
        ImGui::SetCursorPos(ImVec2(D.x - 24 * k - pillW, (barH - 38 * k) * 0.5f));
        Pill(state, c);
    }

    // ---- page content
    const float top = barH + 18 * k;
    ImGui::SetCursorPos(ImVec2(contentX, top));
    ImGui::BeginChild("page", ImVec2(contentW + 14 * k, D.y - top), ImGuiChildFlags_None);
    if (g_shotScroll > 0)
        ImGui::SetScrollY(static_cast<float>(g_shotScroll));
    if (std::strcmp(kPages[ui.page], "Add-ons") == 0) {
        DrawAddonsPage(ui, contentW); // works without the driver
    } else if (std::strcmp(kPages[ui.page], "Watch") == 0) {
        DrawWatchPage(ui, contentW);
    } else if (std::strcmp(kPages[ui.page], "Play space") == 0) {
        DrawPlaySpacePage(ui, contentW);
    } else if (!link.connected) {
        Text(g_fonts.regular, g_fonts.base, col::Dim,
            "Can't reach the FragmentsVR driver. Start SteamVR with FragmentsVR as the headset.");
    } else if (ui.page == 0) {
        DrawOverview(link, ui, contentW);
    } else {
        DrawSettingsPage(link, ui, kPages[ui.page], contentW);
    }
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
