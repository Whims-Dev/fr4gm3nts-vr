// Debug page: crash reports from the driver (SteamVR) and this panel, saved in
// Documents\FragmentsVR\Crash reports. Each report is "<date time> <what>.txt" (the summary)
// and, for a caught crash, a .dmp next to it. Copy puts a report's files on the clipboard (paste
// into Discord or a folder); "Show in file browser" opens the folder on the Files card in VR.

#include "panel.h"

#include <fstream>
#include <map>

namespace panel {

namespace {

struct Report
{
    std::string stamp;  // "2026-12-09 16-04-43"
    std::string kind;   // "SteamVR driver", "Panel", "SteamVR closed unexpectedly"
    std::vector<std::filesystem::path> files; // the .txt first, then the rest
    std::string problem, where; // from the summary ("Problem: ...", "Where: ...")
    std::string what;           // "What: ..." (the closed-unexpectedly report has no Problem)
    std::string lastSign;       // closed unexpectedly: when SteamVR's log stopped ("Wed Dec 09 2026 16:04:42")
    std::string text;           // the summary, for Details (only its first ~60 lines)
};

std::vector<Report> g_reports;
double g_listedAt = -100;
std::string g_open;    // the stamp+kind shown with Details
std::string g_copied;  // "Copied ..." under the list, for a few seconds
double g_copiedAt = -100;

void List()
{
    g_reports.clear();
    std::error_code ec;
    const std::filesystem::path folder = CrashFolder();
    std::map<std::string, Report> byName;
    for (const auto& e : std::filesystem::directory_iterator(folder, ec)) {
        if (!e.is_regular_file(ec))
            continue;
        const std::string stem = Utf8(e.path().stem().wstring());
        if (stem.size() < 21 || stem[4] != '-' || stem[10] != ' ')
            continue; // not one of ours
        Report& r = byName[stem];
        r.stamp = stem.substr(0, 19);
        r.kind = stem.substr(20);
        if (e.path().extension() == L".txt")
            r.files.insert(r.files.begin(), e.path());
        else
            r.files.push_back(e.path());
    }
    for (auto& [name, r] : byName) {
        for (const auto& f : r.files) {
            if (f.extension() != L".txt")
                continue;
            std::ifstream in(f, std::ios::binary);
            std::string line;
            std::vector<std::string> all;
            while (std::getline(in, line) && all.size() < 20000) {
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                all.push_back(line);
            }
            // Details: a driver report whole (it's short); a panel report is its whole log, so
            // only its end, where the crash is.
            const size_t from = all.size() > 80 ? all.size() - 80 : 0;
            if (from > 0)
                r.text = "(the last 80 of " + std::to_string(all.size()) + " lines)\n";
            for (size_t k = 0; k < all.size(); ++k) {
                line = all[k];
                if (line.rfind("Problem: ", 0) == 0)
                    r.problem = line.substr(9);
                else if (line.rfind("Where: ", 0) == 0)
                    r.where = line.substr(7);
                else if (line.rfind("What: ", 0) == 0)
                    r.what = line.substr(6);
                else if (line.rfind("Its log ended with: ", 0) == 0)
                    r.lastSign = line.substr(20); // "Wed Dec 09 2026 16:04:42"
                if (k >= from)
                    r.text += line + "\n";
            }
            // A panel report is its log: its CRASH line says what happened.
            if (r.problem.empty()) {
                const size_t c = r.text.find("CRASH: ");
                if (c != std::string::npos) {
                    // "unhandled exception (code 0xC0000005 at 00007FF6..., D:\...\fvr_settings.exe+0x44158, thread 26484), writing ..."
                    // -> "unhandled exception (code 0xC0000005 at fvr_settings.exe+0x44158)"
                    std::string p = r.text.substr(c + 7, r.text.find('\n', c) - c - 7);
                    const size_t at = p.find(" at "), plus = p.find("+0x"), thread = p.find(", thread ");
                    if (at != std::string::npos && plus != std::string::npos && thread != std::string::npos && plus < thread) {
                        const size_t slash = p.rfind('\\', plus);
                        const size_t modStart = slash != std::string::npos ? slash + 1 : p.find(", ", at) + 2;
                        p = p.substr(0, at + 4) + p.substr(modStart, thread - modStart) + ")";
                    }
                    r.problem = p;
                }
            }
            if (r.problem.empty() && r.kind == "SteamVR closed unexpectedly")
                r.problem = "No crash was caught: it was closed by force, or crashed in a way nothing could catch.";
        }
        g_reports.push_back(std::move(r));
    }
    std::sort(g_reports.begin(), g_reports.end(), [](const Report& a, const Report& b) { return a.stamp > b.stamp; });
}

// "2026-12-09 16-04-43" -> "Dec 9, 16:04:43"
std::string When(const std::string& stamp)
{
    static const char* months[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    const int m = std::atoi(stamp.substr(5, 2).c_str()), d = std::atoi(stamp.substr(8, 2).c_str());
    char b[48];
    snprintf(b, sizeof(b), "%s %d, %s:%s:%s", m >= 1 && m <= 12 ? months[m - 1] : "?", d, stamp.substr(11, 2).c_str(),
        stamp.substr(14, 2).c_str(), stamp.substr(17, 2).c_str());
    return b;
}

// "Wed Dec 09 2026 16:04:42" (SteamVR's log time) -> "Dec 9, 16:04:42"
std::string LogTime(const std::string& s)
{
    if (s.size() < 24)
        return s;
    return s.substr(4, 3) + " " + std::to_string(std::atoi(s.substr(8, 2).c_str())) + ", " + s.substr(16, 8);
}

const char* Title(const std::string& kind)
{
    if (kind == "SteamVR driver")
        return "SteamVR crashed";
    if (kind == "Panel")
        return "The FragmentsVR panel crashed";
    if (kind == "SteamVR closed unexpectedly")
        return "SteamVR closed unexpectedly";
    return kind.c_str();
}

} // namespace

// The Files card on the crash reports: pick one (or several, with the rectangle) and copy it.
files::Request CrashFilesRequest(Ui& ui)
{
    files::Request r;
    const std::filesystem::path folder = CrashFolder();
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    r.title = "Crash reports";
    r.places.push_back({ "Crash reports", folder, files::Icon::File, "" });
    r.start = folder;
    r.action = [](const std::filesystem::path&) -> std::string { return "Copy"; };
    r.pick = [&ui](const std::filesystem::path& p) {
        if (files::CopyToClipboard({ p }))
            ui.files.Say("Copied " + Utf8(p.filename().wstring()) + ": paste it into Discord or a folder");
        else
            ui.files.Say("Couldn't copy it");
    };
    return r;
}

void DrawDebugPage(Ui& ui, float width)
{
    const double now = ImGui::GetTime();
    if (now - g_listedAt > 2.0) { // (a new report shows up within 2 s)
        g_listedAt = now;
        // Read again only when the folder changed: a panel report holds its whole log, and List() reads every one.
        static std::string seen;
        std::string sig;
        std::error_code ec;
        for (const auto& e : std::filesystem::directory_iterator(CrashFolder(), ec)) {
            std::error_code fe;
            sig += Utf8(e.path().filename().wstring());
            sig += '|' + std::to_string(e.is_regular_file(fe) ? e.file_size(fe) : 0) + '|' + std::to_string(e.last_write_time(fe).time_since_epoch().count()) + '\n';
        }
        if (sig != seen || g_reports.empty()) {
            seen = sig;
            List();
        }
    }
    static bool shotDetails = std::getenv("FVR_SHOT_DETAILS") != nullptr; // (screenshots: the newest one opened)
    if (shotDetails && !g_reports.empty()) {
        shotDetails = false;
        g_open = g_reports.front().stamp + g_reports.front().kind;
    }
    char sub[64];
    if (g_reports.empty())
        snprintf(sub, sizeof(sub), "no crash reports");
    else
        snprintf(sub, sizeof(sub), "%d crash report%s", static_cast<int>(g_reports.size()), g_reports.size() == 1 ? "" : "s");
    const int clicked = PageTitleRow("Debug", sub, width, { { "Show in file browser", true } });
    if (clicked == 0)
        ui.crashFilesWanted = true; // RunOverlay opens the Files card in front of you

    // Laid out like the Add-ons page: a line about the page, then one card of compact rows with
    // an icon tile each.
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
    Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim,
        "When SteamVR or this panel crashes, what happened is saved here. Copy a report and send it to whoever is fixing it.");
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, 2 * S()));

    BeginCard("crashes", width);
    const float inner = ImGui::GetContentRegionAvail().x, left = ImGui::GetCursorPosX(), right = left + inner;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    constexpr float kIcon = 54; // (the add-on rows' tile size)
    if (g_reports.empty())
        Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim, "Nothing has crashed.");
    int i = 0;
    for (const Report& r : g_reports) {
        if (i > 0) {
            const ImVec2 p = ImGui::GetCursorScreenPos();
            dl->AddLine(ImVec2(p.x, p.y - 6 * S()), ImVec2(p.x + inner, p.y - 6 * S()), U32(col::Line), 1.0f);
            ImGui::Dummy(ImVec2(0, 6 * S()));
        }
        ImGui::PushID(i++);
        const std::string key = r.stamp + r.kind;
        const bool open = g_open == key;
        const bool panelCrash = r.kind == "Panel";
        const ImVec4& tone = panelCrash ? col::Warn : col::Bad;
        const float top = ImGui::GetCursorPosY();

        // Icon tile: the Debug tab's bug, in ink on the report's color.
        const ImVec2 tp = ImGui::GetCursorScreenPos();
        const float ts = kIcon * S();
        dl->AddRectFilled(tp, ImVec2(tp.x + ts, tp.y + ts), U32(tone), 14 * S());
        DrawPageIcon(dl, "Debug", ImVec2(tp.x + ts * 0.5f, tp.y + ts * 0.5f), ts * 0.55f, U32(col::Ink));

        // Buttons on the right edge: Details, Copy (GhostButton: text + 18 px padding each side).
        const char* detailsLabel = open ? "Hide" : "Details";
        ImGui::PushFont(g_fonts.semibold, g_fonts.base);
        const float gap = 14 * S(), pad = 2 * 18 * S();
        const float detailsW = ImGui::CalcTextSize(detailsLabel).x + pad, copyW = ImGui::CalcTextSize("Copy").x + pad;
        const float buttonH = ImGui::GetTextLineHeight() + 2 * 8 * S();
        ImGui::PopFont();
        const float buttonsW = detailsW + gap + copyW;

        // Text column: name, a status line with a dot (when), what went wrong.
        ImGui::SetCursorPos(ImVec2(left + (kIcon + 20) * S(), top));
        ImGui::BeginGroup();
        ImGui::PushTextWrapPos(right - buttonsW - 24 * S());
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 3 * S()));
        Text(g_fonts.semibold, g_fonts.base * 1.1f, col::Text, Title(r.kind));
        {
            const std::string when = r.lastSign.empty() ? When(r.stamp) : "Last sign of life " + LogTime(r.lastSign) + "  \xc2\xb7  noticed " + When(r.stamp);
            const float size = g_fonts.base * 0.85f, dot = 4 * S();
            const ImVec2 p = ImGui::GetCursorScreenPos();
            dl->AddCircleFilled(ImVec2(p.x + dot, p.y + LineHeightOf(g_fonts.semibold, size) * 0.5f), dot, U32(tone), 12);
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + dot * 2 + 8 * S());
            Text(g_fonts.semibold, size, tone, when.c_str());
        }
        if (!r.problem.empty())
            Text(g_fonts.regular, g_fonts.base * 0.9f, col::Dim, r.where.empty() ? r.problem.c_str() : (r.problem + " at " + r.where).c_str());
        ImGui::PopStyleVar();
        ImGui::PopTextWrapPos();
        ImGui::EndGroup();
        const float bottom = std::max(ImGui::GetItemRectMax().y - ImGui::GetWindowPos().y + ImGui::GetScrollY(), top + ts);

        ImGui::SetCursorPos(ImVec2(right - buttonsW, CenteredY(top, bottom - top, buttonH)));
        if (GhostButton(detailsLabel, ImVec2(18, 8)))
            g_open = open ? std::string() : key;
        ImGui::SameLine(0, gap);
        if (GhostButton("Copy", ImVec2(18, 8))) {
            g_copied = files::CopyToClipboard(r.files) ? "Copied (" + std::to_string(r.files.size()) + (r.files.size() == 1 ? " file" : " files") + "): paste it into Discord or a folder"
                                                       : "Couldn't copy it";
            g_copiedAt = now;
        }
        ImGui::SetCursorPos(ImVec2(left, bottom + 16 * S()));
        ImGui::Dummy(ImVec2(0, 0)); // (ImGui wants an item after moving the cursor)
        if (open) {
            ImGui::PushStyleColor(ImGuiCol_ChildBg, col::Tile);
            ImGui::BeginChild("text", ImVec2(inner, 420 * S()), ImGuiChildFlags_Borders);
            ImGui::PushFont(g_fonts.regular, g_fonts.base * 0.75f);
            ImGui::PushTextWrapPos(0.0f); // (wrap at the box's edge: no sideways scrolling in VR)
            ImGui::TextUnformatted(r.text.c_str());
            ImGui::PopTextWrapPos();
            ImGui::PopFont();
            if (ImGui::IsWindowAppearing())
                ImGui::SetScrollHereY(1.0f); // open at the end, where it crashed
            ImGui::EndChild();
            ImGui::PopStyleColor();
            ImGui::Dummy(ImVec2(0, 10 * S()));
        }
        ImGui::PopID();
    }
    if (!g_copied.empty() && now - g_copiedAt < 6.0) {
        ImGui::Dummy(ImVec2(0, 4 * S()));
        Text(g_fonts.semibold, g_fonts.base * 0.9f, col::Good, g_copied.c_str());
    }
    EndCard();
}

} // namespace panel
