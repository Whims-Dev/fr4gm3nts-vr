// FragmentsVR Voice Lab: try the voice changer on the desktop, with any mic, no VR or SteamVR needed. Every tool the
// Gadgets page has (layers, robot tune, crush, even out, tone, drive, phone, echo, reverb, level), live listening, and a
// recording you can play back changed or as recorded, switching while it plays.
//
// Your voices are FragmentsVR's: it shares the panel's voices file (protocol/voice_file.h, Documents\FragmentsVR\Add-ons\
// voices.ini), both reload when the other saves, and the effects and built-in voices come from the same lists
// (voice_fx.h Effects(), Builtins()). Picking a voice here doesn't change the one VR uses. Its own settings and
// exports are in Documents\FragmentsVR\Voice Lab.
//
//   fvr_voicelab.exe                 the window
//   fvr_voicelab.exe --shot out.png  render the window with a sample recording to a PNG (checking the design)

#include "audio.h"
#include "voice_file.h"

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#include <windows.h>
#include <commdlg.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {

// The panel's colors (fvr_settings/panel.h col::).
const ImVec4 kBg(0.047f, 0.039f, 0.071f, 1), kLine(0.149f, 0.133f, 0.216f, 1), kText(0.965f, 0.953f, 1, 1), kDim(0.667f, 0.651f, 0.769f, 1);
const ImVec4 kAccent(1, 0.239f, 0.498f, 1), kAccent2(0.561f, 0.608f, 1, 1), kPale(0.847f, 0.859f, 0.941f, 1), kInk(0.071f, 0.024f, 0.043f, 1);
const ImVec4 kTrack(0.173f, 0.153f, 0.251f, 1), kGood(0.651f, 0.902f, 0, 1), kWarn(1, 0.416f, 0.302f, 1), kTile(0.071f, 0.067f, 0.122f, 1);
const ImVec4 kRec(1, 0.298f, 0.357f, 1);

ImU32 U32(const ImVec4& c, float a = 1) { return ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, c.w * a)); }

struct Voice
{
    enum Kind { Builtin, Yours } kind = Builtin;
    std::string name;
    voicefx::Params p;
};

struct App
{
    Audio audio;
    std::vector<AudioDevice> mics, outs;
    std::wstring micId, outId;
    std::vector<Voice> voices;
    int selected = 0;
    voicefx::Params cur;
    std::string sent;
    bool autoPlay = true;
    std::vector<float> wave;  // the recording, for drawing (a copy, refreshed when it changes)
    size_t waveLen = (size_t)-1;
    std::string status;
    double statusUntil = 0;
    char saveName[64] = {};
    bool newBlank = false;   // New voice: start from a plain voice instead of the one picked
    int64_t fileStamp = 0;   // the shared voices file as last read or written
    double fileCheckedAt = 0;
    bool shot = false;
    float k = 1; // DPI scale
    ImFont* regular = nullptr;
    ImFont* bold = nullptr;
    ImFont* big = nullptr;
} g;

float S() { return g.k; }

fs::path Documents()
{
    wchar_t* p = nullptr;
    fs::path d;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &p)))
        d = p;
    CoTaskMemFree(p);
    return d / L"FragmentsVR";
}
fs::path LabFolder() { return Documents() / L"Voice Lab"; }

std::string Narrow(const std::wstring& w)
{
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1)
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}
std::wstring Widen(const std::string& s)
{
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1)
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

void Status(const std::string& s)
{
    g.status = s;
    g.statusUntil = ImGui::GetTime() + 5;
}

// ---- voices: the built-in ones and yours, shared with the panel (voices.ini)

bool Edited();

// Built-ins plus the file's voices, keeping the selected voice by name (and your unsaved changes to it).
void LoadVoices(const std::string& select = {})
{
    const std::string keep = select.empty() && !g.voices.empty() ? g.voices[g.selected].name : select;
    const bool edited = !g.voices.empty() && Edited();
    voicefile::File f;
    voicefile::Read(voicefile::DefaultPath(), &f);
    g.fileStamp = voicefile::Stamp(voicefile::DefaultPath());
    g.voices.clear();
    for (const auto& [name, params] : voicefx::Builtins())
        g.voices.push_back({ Voice::Builtin, name, params });
    for (const auto& [name, text] : f.voices)
        g.voices.push_back({ Voice::Yours, name, voicefx::Params::FromText(text) });
    for (Voice& v : g.voices)
        v.p.on = true;
    g.selected = 0;
    for (int i = 0; i < static_cast<int>(g.voices.size()); ++i)
        if (g.voices[i].name == keep)
            g.selected = i;
    if (!edited) { // (not editing: show the voice as saved, e.g. changed in VR)
        g.cur = g.voices[g.selected].p;
        g.cur.on = true;
    }
}

// Change the file: read it fresh (the panel may have saved since), apply, write it back, reload.
template <class Fn>
bool ModifyVoices(Fn&& fn, const std::string& select)
{
    const fs::path path = voicefile::DefaultPath();
    voicefile::File f;
    if (!voicefile::Read(path, &f))
        f.other = { "# FragmentsVR voice changer (Gadgets page; Voice Lab shares it). The built-in voices aren't saved here." };
    fn(f.voices);
    const bool ok = voicefile::Write(path, f);
    LoadVoices(select);
    g.cur = g.voices[g.selected].p;
    g.cur.on = true;
    return ok;
}

bool IsBuiltinName(const std::string& n)
{
    for (const auto& [name, params] : voicefx::Builtins())
        if (n == name)
            return true;
    return false;
}

// Voices Voice Lab saved in its own file before it shared the panel's: moved into the shared one, once.
void MigrateOwnVoices()
{
    const fs::path old = LabFolder() / L"voices.ini";
    voicefile::File f;
    if (!voicefile::Read(old, &f))
        return;
    if (!f.voices.empty())
        ModifyVoices([&](auto& voices) {
            for (auto [name, text] : f.voices) {
                std::string n = name;
                for (int k = 2;; ++k) {
                    bool taken = IsBuiltinName(n);
                    for (const auto& v : voices)
                        taken |= v.first == n;
                    if (!taken)
                        break;
                    n = name + " " + std::to_string(k);
                }
                voices.emplace_back(n, text);
            }
        }, {});
    std::error_code ec;
    fs::rename(old, LabFolder() / L"voices.migrated.ini", ec);
}

void Select(int i)
{
    g.selected = std::clamp(i, 0, static_cast<int>(g.voices.size()) - 1);
    g.cur = g.voices[g.selected].p;
    g.cur.on = true;
}

bool Edited() { return g.cur.ToText() != g.voices[g.selected].p.ToText(); }

// The panel (or anything) saved the voices file: reload, about once a second, never mid-drag.
void WatchVoices()
{
    const double now = ImGui::GetTime();
    if (now - g.fileCheckedAt < 1.0 || ImGui::IsAnyItemActive())
        return;
    g.fileCheckedAt = now;
    const int64_t stamp = voicefile::Stamp(voicefile::DefaultPath());
    if (stamp != g.fileStamp)
        LoadVoices();
}

// ---- settings (devices, volume)

void SaveSettings()
{
    std::error_code ec;
    fs::create_directories(LabFolder(), ec);
    std::ofstream f(LabFolder() / L"settings.ini");
    f << "mic=" << Narrow(g.micId) << "\nout=" << Narrow(g.outId) << "\nvolume=" << g.audio.volume.load() << "\nautoplay=" << (g.autoPlay ? 1 : 0) << "\n";
}

void LoadSettings()
{
    std::ifstream f(LabFolder() / L"settings.ini");
    std::string line;
    while (std::getline(f, line)) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "mic") g.micId = Widen(v);
        else if (k == "out") g.outId = Widen(v);
        else if (k == "volume") g.audio.volume = std::clamp(std::strtof(v.c_str(), nullptr), 0.0f, 1.0f);
        else if (k == "autoplay") g.autoPlay = v == "1";
    }
}

void Restart()
{
    if (!g.audio.Start(g.micId, g.outId))
        Status(g.audio.Error());
}

// ---- WAV in and out

std::vector<float> To48k(const std::vector<float>& in, int rate)
{
    if (rate == Audio::kRate || rate <= 0)
        return in;
    std::vector<float> out;
    const double step = static_cast<double>(rate) / Audio::kRate;
    for (double at = 0; at + 1 < in.size(); at += step) {
        const size_t i = static_cast<size_t>(at);
        const float t = static_cast<float>(at - i);
        out.push_back(in[i] + (in[i + 1] - in[i]) * t);
    }
    return out;
}

void LoadWav(const fs::path& file)
{
    std::vector<float> s;
    int rate = 0;
    if (!voicefx::ReadWav(file.string().c_str(), &s, &rate) || s.empty()) {
        Status("Couldn't read that file: only 16-bit WAV files.");
        return;
    }
    g.audio.SetRecording(To48k(s, rate));
    Status("Loaded " + Narrow(file.filename().wstring()) + ".");
    if (g.autoPlay)
        g.audio.Play(0);
}

void OpenWavDialog(HWND hwnd)
{
    wchar_t path[MAX_PATH] = {};
    OPENFILENAMEW of{ sizeof of };
    of.hwndOwner = hwnd;
    of.lpstrFilter = L"WAV files (16-bit)\0*.wav\0";
    of.lpstrFile = path;
    of.nMaxFile = MAX_PATH;
    of.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&of))
        LoadWav(path);
}

void Export()
{
    if (g.audio.Length() == 0)
        return;
    std::error_code ec;
    fs::create_directories(LabFolder(), ec);
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::string name = g.voices[g.selected].name + (Edited() ? " (edited)" : "");
    for (char& c : name)
        if (std::strchr("\\/:*?\"<>|", c))
            c = '-';
    wchar_t stamp[64];
    swprintf_s(stamp, L" %04d-%02d-%02d %02d.%02d.%02d.wav", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    const fs::path file = LabFolder() / (Widen(name) + stamp);
    const std::vector<float> out = g.audio.Render(g.cur);
    if (voicefx::WriteWav(file.string().c_str(), out, Audio::kRate))
        Status("Saved " + Narrow(file.filename().wstring()) + " in Documents\\FragmentsVR\\Voice Lab.");
    else
        Status("Couldn't save the WAV.");
}

// ---- drawing helpers

std::string Fmt(const char* f, double v)
{
    char b[64];
    snprintf(b, sizeof b, f, v);
    return b;
}

void Text(ImFont* font, float size, const ImVec4& c, const char* s)
{
    ImGui::PushFont(font, size);
    ImGui::PushStyleColor(ImGuiCol_Text, c);
    ImGui::TextUnformatted(s);
    ImGui::PopStyleColor();
    ImGui::PopFont();
}
void Wrapped(const ImVec4& c, const char* s)
{
    ImGui::PushStyleColor(ImGuiCol_Text, c);
    ImGui::TextWrapped("%s", s);
    ImGui::PopStyleColor();
}
float Base() { return 17.0f * S(); }

void Section(const char* title, const char* detail = nullptr)
{
    ImGui::Dummy(ImVec2(0, 6 * S()));
    Text(g.bold, Base() * 0.8f, kAccent, title);
    if (detail) {
        ImGui::SameLine(0, 12 * S());
        Text(g.regular, Base() * 0.85f, kDim, detail);
    }
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x, p.y + 2 * S()), ImVec2(p.x + ImGui::GetContentRegionAvail().x, p.y + 2 * S()), U32(kLine), S());
    ImGui::Dummy(ImVec2(0, 10 * S()));
}

// A pill button; `on` fills it.
bool Pill(const char* label, bool on, const ImVec4& fill = kPale, float width = 0)
{
    ImGui::PushStyleColor(ImGuiCol_Button, on ? fill : kTrack);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, on ? fill : ImVec4(0.24f, 0.21f, 0.33f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, fill);
    ImGui::PushStyleColor(ImGuiCol_Text, on ? kInk : kText);
    const bool r = ImGui::Button(label, ImVec2(width, 0));
    ImGui::PopStyleColor(4);
    return r;
}

// A slider with its label above and its value on the right, `w` wide. Rounds to `snap`.
bool Slider(const char* id, const char* label, const std::string& value, float* v, float mn, float mx, float snap, float w, bool enabled = true)
{
    ImGui::BeginGroup();
    ImGui::BeginDisabled(!enabled);
    const ImVec2 at = ImGui::GetCursorPos();
    Text(g.regular, Base() * 0.9f, kText, label);
    ImGui::PushFont(g.bold, Base() * 0.9f);
    const float tw = ImGui::CalcTextSize(value.c_str()).x;
    ImGui::SetCursorPos(ImVec2(at.x + w - tw, at.y));
    ImGui::PushStyleColor(ImGuiCol_Text, kAccent);
    ImGui::TextUnformatted(value.c_str());
    ImGui::PopStyleColor();
    ImGui::PopFont();
    ImGui::SetCursorPosX(at.x);
    ImGui::SetNextItemWidth(w);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 3 * S())); // a slim track
    const bool changed = ImGui::SliderFloat(id, v, mn, mx, "", ImGuiSliderFlags_NoInput);
    ImGui::PopStyleVar();
    if (changed && snap > 0)
        *v = std::round(*v / snap) * snap;
    ImGui::EndDisabled();
    ImGui::EndGroup();
    return changed;
}

void Meter(const char* label, float level)
{
    const float w = ImGui::GetContentRegionAvail().x, h = 8 * S();
    Text(g.regular, Base() * 0.8f, kDim, label);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), U32(kTrack), h);
    const float db = 20 * std::log10(std::max(level, 1e-5f));
    const float f = std::clamp((db + 60) / 60, 0.0f, 1.0f);
    if (f > 0)
        dl->AddRectFilled(p, ImVec2(p.x + std::max(w * f, h), p.y + h), U32(db > -3 ? kWarn : kGood), h);
    ImGui::Dummy(ImVec2(w, h + 6 * S()));
}

bool DeviceCombo(const char* id, const std::vector<AudioDevice>& list, std::wstring* chosen)
{
    std::string preview = "Windows default";
    for (const AudioDevice& d : list)
        if (d.id == *chosen)
            preview = d.name;
    bool changed = false;
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo(id, preview.c_str())) {
        if (ImGui::Selectable("Windows default", chosen->empty()))
            chosen->clear(), changed = true;
        for (const AudioDevice& d : list)
            if (ImGui::Selectable(d.name.c_str(), d.id == *chosen))
                *chosen = d.id, changed = true;
        ImGui::EndCombo();
    }
    return changed;
}

std::string Time(size_t samples)
{
    const double s = static_cast<double>(samples) / Audio::kRate;
    char b[32];
    snprintf(b, sizeof b, "%d:%04.1f", static_cast<int>(s) / 60, std::fmod(s, 60.0));
    return b;
}

// ---- the sidebar: devices, voices

void DrawSidebar(HWND hwnd)
{
    Text(g.bold, Base() * 1.5f, kText, "Voice Lab");
    Wrapped(kDim, "Try FragmentsVR's voice changer on any mic. Your voices are shared with FragmentsVR: save one here and it's in VR too.");
    (void)hwnd;

    Section("MICROPHONE");
    if (DeviceCombo("##mic", g.mics, &g.micId))
        Restart(), SaveSettings();
    Meter("Level", g.audio.inPeak);

    Section("PLAY ON");
    if (DeviceCombo("##out", g.outs, &g.outId))
        Restart(), SaveSettings();
    float vol = g.audio.volume;
    if (Slider("##vol", "Volume", Fmt("%.0f%%", vol * 100), &vol, 0, 1, 0.01f, ImGui::GetContentRegionAvail().x)) {
        g.audio.volume = vol;
    }
    if (ImGui::IsItemDeactivatedAfterEdit())
        SaveSettings();
    Meter("Out", g.audio.outPeak);

    Section("VOICES", nullptr);
    auto freeName = [](const std::string& base) {
        for (int k = 1;; ++k) {
            const std::string n = base + " " + std::to_string(k);
            bool taken = IsBuiltinName(n);
            for (const Voice& v : g.voices)
                taken |= v.name == n;
            if (!taken)
                return n;
        }
    };
    ImGui::PushFont(g.bold, Base());
    if (Pill("+  New voice", true, kAccent, ImGui::GetContentRegionAvail().x)) {
        snprintf(g.saveName, sizeof g.saveName, "%s", freeName("My voice").c_str());
        g.newBlank = false;
        ImGui::OpenPopup("new");
    }
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 4 * S()));
    const char* heads[2] = { "Built in", "Yours (the same as in FragmentsVR)" };
    for (int kind = 0; kind < 2; ++kind) {
        bool any = false;
        for (const Voice& v : g.voices)
            any |= v.kind == kind;
        Text(g.regular, Base() * 0.8f, kDim, heads[kind]);
        if (!any) {
            Text(g.regular, Base() * 0.85f, kDim, "   None yet: + New voice makes one.");
            ImGui::Dummy(ImVec2(0, 4 * S()));
            continue;
        }
        for (int i = 0; i < static_cast<int>(g.voices.size()); ++i) {
            if (g.voices[i].kind != kind)
                continue;
            ImGui::PushID(i);
            const bool sel = i == g.selected;
            std::string label = g.voices[i].name + (sel && Edited() && g.voices[i].kind == Voice::Builtin ? "  (changed, not saved)" : "");
            ImGui::PushStyleColor(ImGuiCol_Header, kPale);
            ImGui::PushStyleColor(ImGuiCol_HeaderHovered, sel ? kPale : kTrack);
            ImGui::PushStyleColor(ImGuiCol_HeaderActive, kPale);
            ImGui::PushStyleColor(ImGuiCol_Text, sel ? kInk : kText);
            const bool click = ImGui::Selectable(("   " + label + "###v").c_str(), sel, 0, ImVec2(0, 32 * S()));
            ImGui::PopStyleColor(4);
            if (click)
                Select(i);
            ImGui::PopID();
        }
        ImGui::Dummy(ImVec2(0, 4 * S()));
    }
    ImGui::Dummy(ImVec2(0, 6 * S()));
    const Voice& sel = g.voices[g.selected];
    const bool yours = sel.kind == Voice::Yours;
    auto put = [](const std::string& name, const std::string& text, const std::string& oldName = {}) {
        return ModifyVoices([&](auto& voices) {
            bool found = false;
            for (auto& v : voices)
                if (v.first == (oldName.empty() ? name : oldName))
                    v.first = name, v.second = text, found = true;
            if (!found)
                voices.emplace_back(name, text);
        }, name);
    };
    if (yours) {
        Text(g.regular, Base() * 0.85f, kDim, "Changes save by themselves (FragmentsVR too).");
        if (Pill("Rename", false)) {
            snprintf(g.saveName, sizeof g.saveName, "%s", sel.name.c_str());
            ImGui::OpenPopup("rename");
        }
        ImGui::SameLine();
        if (Pill("Delete", false))
            ImGui::OpenPopup("delete");
        ImGui::SameLine();
    } else {
        Text(g.regular, Base() * 0.85f, kDim, Edited() ? "Built in: your changes here aren't kept unless you save them." : "Built in: try changes, then save them as your own.");
        ImGui::BeginDisabled(!Edited());
        if (Pill("Undo changes", false))
            Select(g.selected);
        ImGui::SameLine();
        if (Pill("Save as new voice", Edited(), kAccent)) {
            snprintf(g.saveName, sizeof g.saveName, "%s", freeName(sel.name).c_str());
            ImGui::OpenPopup("save");
        }
        ImGui::EndDisabled();
    }
    if (Pill("Copy as text", false)) {
        ImGui::SetClipboardText(g.cur.ToText().c_str());
        Status("Copied the voice as text.");
    }

    // A name field with the checks every popup here needs. Returns the clean name when the button (or Enter) is pressed.
    auto nameField = [&](const char* button, const std::string& allowSame) -> std::string {
        ImGui::SetNextItemWidth(300 * S());
        if (ImGui::IsWindowAppearing())
            ImGui::SetKeyboardFocusHere();
        const bool enter = ImGui::InputText("##name", g.saveName, sizeof g.saveName, ImGuiInputTextFlags_EnterReturnsTrue);
        const std::string name = voicefile::CleanName(g.saveName);
        bool taken = IsBuiltinName(name);
        for (const Voice& v : g.voices)
            taken |= v.name == name && v.name != allowSame;
        if (taken)
            Text(g.regular, Base() * 0.85f, kWarn, "A voice already has that name.");
        ImGui::BeginDisabled(name.empty() || taken);
        const bool go = Pill(button, true, kAccent) || (enter && !name.empty() && !taken);
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (Pill("Cancel", false))
            ImGui::CloseCurrentPopup();
        return go ? name : std::string();
    };
    if (ImGui::BeginPopup("new")) {
        Text(g.bold, Base(), kText, "New voice");
        Text(g.regular, Base() * 0.85f, kDim, "It's yours in FragmentsVR too, and saves itself as you change it.");
        ImGui::Dummy(ImVec2(0, 4 * S()));
        Text(g.regular, Base() * 0.9f, kText, "Start from");
        if (Pill(("A copy of " + sel.name).c_str(), !g.newBlank, kPale))
            g.newBlank = false;
        ImGui::SameLine(0, 4 * S());
        if (Pill("A plain voice (no effects)", g.newBlank, kPale))
            g.newBlank = true;
        ImGui::Dummy(ImVec2(0, 4 * S()));
        Text(g.regular, Base() * 0.9f, kText, "Name");
        const std::string name = nameField("Make it", "");
        if (!name.empty()) {
            voicefx::Params p = g.newBlank ? voicefx::Params{} : g.cur;
            p.on = true;
            if (put(name, p.ToText()))
                Status("Made \"" + name + "\". Change it however you like: it saves by itself.");
            else
                Status("Couldn't save the voices file.");
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("save")) {
        Text(g.bold, Base(), kText, "Save as a new voice");
        Text(g.regular, Base() * 0.85f, kDim, "Your changes become a voice of your own (in FragmentsVR too).");
        const std::string name = nameField("Save", "");
        if (!name.empty()) {
            if (put(name, g.cur.ToText()))
                Status("Saved \"" + name + "\". It's in FragmentsVR's voices too.");
            else
                Status("Couldn't save the voices file.");
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("rename")) {
        Text(g.bold, Base(), kText, ("Rename \"" + sel.name + "\"").c_str());
        const std::string old = sel.name;
        const std::string name = nameField("Rename", old);
        if (!name.empty()) {
            put(name, g.cur.ToText(), old);
            Status("Renamed to \"" + name + "\".");
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("delete")) {
        Text(g.regular, Base() * 0.95f, kText, ("Delete \"" + sel.name + "\"?").c_str());
        Text(g.regular, Base() * 0.85f, kDim, "It's gone from FragmentsVR too.");
        if (Pill("Delete", true, kRec)) {
            const std::string name = sel.name;
            ModifyVoices([&](auto& voices) {
                voices.erase(std::remove_if(voices.begin(), voices.end(), [&](const auto& v) { return v.first == name; }), voices.end());
            }, "EXE");
            Status("Deleted \"" + name + "\".");
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (Pill("Keep it", false))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

// ---- listening: live and the recording

void DrawWave(float width, float height)
{
    const size_t len = g.audio.Length();
    if (len != g.waveLen && (!g.audio.Recording() || ImGui::GetFrameCount() % 6 == 0)) {
        g.wave = g.audio.CopyRecording();
        g.waveLen = len;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("wave", ImVec2(width, height));
    const bool hover = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
    dl->AddRectFilled(p, ImVec2(p.x + width, p.y + height), U32(kTile), 12 * S());
    const float mid = p.y + height * 0.5f;
    if (g.wave.empty()) {
        const char* s = g.audio.Recording() ? "Recording..." : "Press Record (or R) and talk, or drop a WAV file here.";
        ImGui::PushFont(g.regular, Base());
        const ImVec2 ts = ImGui::CalcTextSize(s);
        dl->AddText(ImVec2(p.x + (width - ts.x) * 0.5f, mid - ts.y * 0.5f), U32(kDim), s);
        ImGui::PopFont();
        return;
    }
    // While recording the view grows to 10 s, then scrolls; otherwise the whole recording fits.
    const size_t shown = g.audio.Recording() ? std::max(g.wave.size(), static_cast<size_t>(Audio::kRate) * 10) : g.wave.size();
    const int bars = static_cast<int>(width / (3 * S()));
    const size_t pos = g.audio.Position();
    const float played = g.audio.Recording() ? 0 : static_cast<float>(pos) / g.wave.size();
    for (int b = 0; b < bars; ++b) {
        const size_t from = shown * b / bars, to = std::min(g.wave.size(), shown * (b + 1) / bars);
        float peak = 0;
        for (size_t i = from; i < to; i += 4)
            peak = std::max(peak, std::fabs(g.wave[i]));
        if (from >= g.wave.size())
            break;
        const float db = 20 * std::log10(std::max(peak, 1e-4f));
        const float h = std::max(1.5f * S(), std::clamp((db + 54) / 54, 0.0f, 1.0f) * (height * 0.42f));
        const float x = p.x + 8 * S() + (width - 16 * S()) * b / bars;
        const bool past = static_cast<float>(b) / bars < played;
        const ImVec4 c = g.audio.Recording() ? kRec : past ? kAccent : kAccent2;
        dl->AddRectFilled(ImVec2(x, mid - h), ImVec2(x + 2 * S(), mid + h), U32(c, past || g.audio.Recording() ? 1.0f : 0.55f), S());
    }
    if (!g.audio.Recording()) {
        const float x = p.x + 8 * S() + (width - 16 * S()) * played;
        dl->AddLine(ImVec2(x, p.y + 6 * S()), ImVec2(x, p.y + height - 6 * S()), U32(kText), 2 * S());
        if ((hover && ImGui::IsMouseClicked(0)) || active) {
            const float f = std::clamp((ImGui::GetIO().MousePos.x - p.x - 8 * S()) / (width - 16 * S()), 0.0f, 1.0f);
            const size_t at = static_cast<size_t>(f * g.wave.size());
            if (g.audio.Playing())
                g.audio.Seek(at);
            else if (ImGui::IsMouseClicked(0))
                g.audio.Play(at);
        }
        if (hover)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
}

void ToggleRecord()
{
    if (g.audio.Recording()) {
        g.audio.StopRecording();
        if (g.autoPlay && g.audio.Length() > 0)
            g.audio.Play(0);
    } else {
        g.audio.live = false;
        g.audio.StartRecording();
    }
}

void TogglePlay()
{
    if (g.audio.Recording())
        return;
    if (g.audio.Playing())
        g.audio.Pause();
    else
        g.audio.Play(g.audio.Position());
}

void DrawListen(float width)
{
    Section("LISTEN", "Space: play or pause.  R: record.  Tab: changed or as recorded.");
    // Record + transport on one row.
    const bool rec = g.audio.Recording();
    // (### keeps the ID fixed: the label changes every frame while recording, and a changing ID loses the click)
    const std::string recLabel = (rec ? "  Stop  " + Time(g.audio.Length()) + "  " : std::string("  Record  ")) + "###rec";
    ImGui::PushFont(g.bold, Base());
    if (Pill(recLabel.c_str(), true, rec ? kRec : kAccent, 160 * S()))
        ToggleRecord();
    ImGui::SameLine(0, 10 * S());
    ImGui::BeginDisabled(rec || g.audio.Length() == 0);
    if (Pill(g.audio.Playing() ? "  Pause  ###play" : "  Play  ###play", g.audio.Playing(), kGood, 120 * S()))
        TogglePlay();
    ImGui::SameLine(0, 10 * S());
    if (Pill(" |< ", false)) {
        if (g.audio.Playing())
            g.audio.Play(0);
        else
            g.audio.Seek(0);
    }
    ImGui::PopFont();
    ImGui::SameLine(0, 24 * S());
    if (Pill("Changed", !g.audio.original, kPale))
        g.audio.original = false;
    ImGui::SameLine(0, 4 * S());
    if (Pill("As recorded", g.audio.original, kPale))
        g.audio.original = true;
    ImGui::SameLine(0, 24 * S());
    bool loop = g.audio.loop;
    if (ImGui::Checkbox("Loop", &loop))
        g.audio.loop = loop;
    ImGui::EndDisabled();
    ImGui::Dummy(ImVec2(0, 4 * S()));

    DrawWave(width, 120 * S());
    if (g.audio.Length() > 0 && !rec) {
        Text(g.regular, Base() * 0.85f, kDim, (Time(g.audio.Position()) + " / " + Time(g.audio.Length())).c_str());
        ImGui::SameLine(0, 24 * S());
    }
    if (ImGui::Checkbox("Play back when I stop recording", &g.autoPlay))
        SaveSettings();
    ImGui::SameLine(0, 24 * S());
    if (Pill("Open a WAV...", false))
        OpenWavDialog(GetActiveWindow());
    ImGui::SameLine(0, 8 * S());
    ImGui::BeginDisabled(g.audio.Length() == 0 || rec);
    if (Pill("Save changed as WAV", false))
        Export();
    ImGui::EndDisabled();
    ImGui::SameLine(0, 8 * S());
    if (Pill("Open folder", false)) {
        std::error_code ec;
        fs::create_directories(LabFolder(), ec);
        ShellExecuteW(nullptr, L"open", LabFolder().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    ImGui::Dummy(ImVec2(0, 10 * S()));
    bool live = g.audio.live;
    ImGui::PushFont(g.bold, Base());
    if (Pill(live ? "  Listening live  ###live" : "  Listen live  ###live", live, kGood, 190 * S())) {
        g.audio.live = !live;
        if (!live)
            g.audio.Pause();
    }
    ImGui::PopFont();
    ImGui::SameLine(0, 16 * S());
    ImGui::BeginDisabled(!live);
    if (Pill("Changed##live", !g.audio.liveDry, kPale))
        g.audio.liveDry = false;
    ImGui::SameLine(0, 4 * S());
    if (Pill("My mic##live", g.audio.liveDry, kPale))
        g.audio.liveDry = true;
    ImGui::EndDisabled();
    ImGui::SameLine(0, 16 * S());
    ImGui::PushStyleColor(ImGuiCol_Text, kWarn);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Use headphones: speakers feed back into the mic.");
    ImGui::PopStyleColor();
}

// ---- the voice: layers, effects, level (as on the Gadgets page)

void DrawLayers(float width)
{
    Section("LAYERS", "Copies of your voice, each at its own pitch, volume and delay. They all play at once.");
    voicefx::Params& p = g.cur;
    const float col = (width - 120 * S()) / 3;
    int remove = -1;
    for (size_t i = 0; i < p.layers.size(); ++i) {
        voicefx::Layer& l = p.layers[i];
        ImGui::PushID(static_cast<int>(i));
        const float y = ImGui::GetCursorPosY(), x = ImGui::GetCursorPosX();
        ImGui::SetCursorPosY(y + 18 * S());
        ImGui::Checkbox("##on", &l.on);
        ImGui::SetCursorPos(ImVec2(x + 44 * S(), y));
        const std::string pitch = std::fabs(l.semitones) < 0.05f ? "0 st" : Fmt("%+.1f st", l.semitones);
        Slider("##pitch", "Pitch", pitch, &l.semitones, -12, 12, 0.1f, col - 24 * S(), l.on);
        ImGui::SetCursorPos(ImVec2(x + 44 * S() + col, y));
        Slider("##db", "Volume", Fmt(std::fabs(l.db) < 0.5f ? "0 dB" : "%+.0f dB", l.db), &l.db, -24, 6, 1, col - 24 * S(), l.on);
        ImGui::SetCursorPos(ImVec2(x + 44 * S() + col * 2, y));
        Slider("##delay", "Delay", Fmt("%.0f ms", l.delayMs), &l.delayMs, 0, 50, 1, col - 24 * S(), l.on);
        ImGui::SetCursorPos(ImVec2(x + width - 60 * S(), y + 16 * S()));
        ImGui::BeginDisabled(p.layers.size() <= 1);
        if (Pill(" x ", false))
            remove = static_cast<int>(i);
        ImGui::EndDisabled();
        ImGui::SetCursorPos(ImVec2(x, y + 66 * S()));
        ImGui::PopID();
    }
    if (remove >= 0)
        p.layers.erase(p.layers.begin() + remove);
    ImGui::BeginDisabled(p.layers.size() >= voicefx::kMaxLayers);
    if (Pill("+ Add layer", false))
        p.layers.push_back({ 0, -6, 0, true });
    ImGui::EndDisabled();
    ImGui::SameLine(0, 16 * S());
    ImGui::AlignTextToFramePadding();
    Text(g.regular, Base() * 0.85f, kDim, "Up to 6. A layer at 0 st and 0 ms is your real voice.");
}

template <class Sliders>
void Effect(const char* id, const char* title, const char* detail, bool* on, float width, Sliders&& sliders)
{
    ImGui::PushID(id);
    ImGui::Dummy(ImVec2(0, 4 * S()));
    ImGui::Checkbox("##on", on);
    ImGui::SameLine(0, 10 * S());
    ImGui::BeginGroup();
    Text(g.bold, Base(), *on ? kText : kDim, title);
    Text(g.regular, Base() * 0.85f, kDim, detail);
    ImGui::EndGroup();
    const float gap = 36 * S(), w = (width - 44 * S() - gap * 2) / 3;
    const float x = ImGui::GetCursorPosX() + 44 * S(), y = ImGui::GetCursorPosY() + 4 * S();
    int column = 0;
    float bottom = y;
    auto place = [&](auto&& draw) {
        ImGui::SetCursorPos(ImVec2(x + column * (w + gap), y));
        ImGui::PushID(column);
        draw(w);
        ImGui::PopID();
        bottom = std::max(bottom, ImGui::GetCursorPosY());
        ++column;
    };
    sliders(place, *on);
    ImGui::SetCursorPosY(bottom + 6 * S());
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x, p.y), ImVec2(p.x + width, p.y), U32(kLine), S());
    ImGui::Dummy(ImVec2(0, 4 * S()));
    ImGui::PopID();
}

void DrawEffects(float width)
{
    Section("EFFECTS", "Robot tune works on every layer; the rest on their mix, in this order.");
    voicefx::Params& p = g.cur;
    for (const voicefx::EffectInfo& fx : voicefx::Effects()) // the shared list: the panel's Gadgets page draws the same
        Effect(fx.id, fx.title, fx.detail, &(p.*fx.on), width, [&](auto&& place, bool on) {
            for (int k = 0; k < fx.sliderCount; ++k) {
                const voicefx::SliderInfo& sl = fx.sliders[k];
                float* v = &(p.*sl.value);
                place([&](float w) { Slider("##s", sl.label, voicefx::Show(sl, *v), v, sl.min, sl.max, sl.snap, w, on); });
            }
        });
}

void DrawLevel(float width)
{
    Section("LEVEL");
    voicefx::Params& p = g.cur;
    const float w = (width - 36 * S()) / 2;
    const float y = ImGui::GetCursorPosY(), x = ImGui::GetCursorPosX();
    Slider("##loud", "Loudness (vs your normal voice)", Fmt(std::fabs(p.loudnessDb) < 0.5f ? "0 dB" : "%+.0f dB", p.loudnessDb), &p.loudnessDb, -12, 12, 1, w);
    ImGui::SetCursorPos(ImVec2(x + w + 36 * S(), y));
    Slider("##gate", "Quiet between words", p.gateDb < -79.5f ? std::string("Off") : Fmt("%.0f dB", p.gateDb), &p.gateDb, -80, -20, 1, w);
}

void DrawUi(HWND hwnd)
{
    const ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("##main", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
    const float side = 320 * S();
    ImGui::BeginChild("side", ImVec2(side, 0), ImGuiChildFlags_None); // (scrolls when there are many voices)
    DrawSidebar(hwnd);
    ImGui::EndChild();
    ImGui::SameLine(0, 28 * S());
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x - 14 * S(), p.y), ImVec2(p.x - 14 * S(), p.y + io.DisplaySize.y), U32(kLine), S());
    }
    ImGui::BeginChild("main", ImVec2(0, 0));
    const float width = ImGui::GetContentRegionAvail().x - 12 * S();
    DrawListen(width);
    ImGui::Dummy(ImVec2(0, 8 * S()));
    DrawLayers(width);
    ImGui::Dummy(ImVec2(0, 8 * S()));
    DrawEffects(width);
    DrawLevel(width);
    ImGui::Dummy(ImVec2(0, 20 * S()));
    ImGui::EndChild();
    if (!g.status.empty() && ImGui::GetTime() < g.statusUntil) {
        ImGui::PushFont(g.regular, Base() * 0.95f);
        const ImVec2 ts = ImGui::CalcTextSize(g.status.c_str());
        const ImVec2 at(io.DisplaySize.x - ts.x - 40 * S(), io.DisplaySize.y - ts.y - 36 * S());
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        dl->AddRectFilled(ImVec2(at.x - 16 * S(), at.y - 10 * S()), ImVec2(at.x + ts.x + 16 * S(), at.y + ts.y + 10 * S()), U32(kPale), 10 * S());
        dl->AddText(at, U32(kInk), g.status.c_str());
        ImGui::PopFont();
    }
    ImGui::End();

    // Keys (not while typing a name).
    if (!io.WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_Space, false))
            TogglePlay();
        if (ImGui::IsKeyPressed(ImGuiKey_R, false))
            ToggleRecord();
        if (ImGui::IsKeyPressed(ImGuiKey_Tab, false))
            g.audio.original = !g.audio.original;
    }
    // Your own voices save themselves (like on the Gadgets page), once nothing is being dragged.
    if (g.voices[g.selected].kind == Voice::Yours && Edited() && !ImGui::IsAnyItemActive()) {
        const std::string name = g.voices[g.selected].name, text = g.cur.ToText();
        ModifyVoices([&](auto& voices) {
            for (auto& v : voices)
                if (v.first == name)
                    v.second = text;
        }, name);
        if (Edited()) // (never write every frame if the text doesn't come back identical)
            g.voices[g.selected].p = g.cur;
    }
    WatchVoices();
    // The voice to the audio thread when it changed.
    const std::string text = g.cur.ToText();
    if (text != g.sent) {
        g.sent = text;
        g.audio.SetVoice(g.cur);
    }
}

void SetupStyle()
{
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigNavCaptureKeyboard = false;
    g.regular = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", Base());
    g.bold = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\seguisb.ttf", Base());
    if (!g.bold)
        g.bold = g.regular;
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowPadding = ImVec2(28 * S(), 22 * S());
    s.FramePadding = ImVec2(14 * S(), 8 * S());
    s.ItemSpacing = ImVec2(10 * S(), 8 * S());
    s.FrameRounding = s.GrabRounding = s.PopupRounding = 999;
    s.ChildRounding = s.WindowRounding = 0;
    s.GrabMinSize = 18 * S();
    s.SelectableTextAlign = ImVec2(0.0f, 0.5f);
    s.ScrollbarSize = 10 * S();
    s.ScrollbarRounding = 999;
    s.PopupRounding = 12 * S();
    s.WindowBorderSize = s.ChildBorderSize = 0;
    s.PopupBorderSize = 1;
    ImVec4* c = s.Colors;
    c[ImGuiCol_WindowBg] = c[ImGuiCol_ChildBg] = kBg;
    c[ImGuiCol_PopupBg] = kTile;
    c[ImGuiCol_Border] = kLine;
    c[ImGuiCol_Text] = kText;
    c[ImGuiCol_TextDisabled] = kDim;
    c[ImGuiCol_FrameBg] = kTrack;
    c[ImGuiCol_FrameBgHovered] = c[ImGuiCol_FrameBgActive] = ImVec4(0.24f, 0.21f, 0.33f, 1);
    c[ImGuiCol_SliderGrab] = kAccent;
    c[ImGuiCol_SliderGrabActive] = kPale;
    c[ImGuiCol_CheckMark] = kGood;
    c[ImGuiCol_Button] = kTrack;
    c[ImGuiCol_ButtonHovered] = ImVec4(0.24f, 0.21f, 0.33f, 1);
    c[ImGuiCol_ButtonActive] = kPale;
    c[ImGuiCol_Header] = kTrack;
    c[ImGuiCol_HeaderHovered] = c[ImGuiCol_HeaderActive] = ImVec4(0.24f, 0.21f, 0.33f, 1);
    c[ImGuiCol_ScrollbarBg] = kBg;
    c[ImGuiCol_ScrollbarGrab] = kTrack;
    c[ImGuiCol_TextSelectedBg] = ImVec4(1, 0.239f, 0.498f, 0.35f);
}

LRESULT WINAPI WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp))
        return true;
    switch (msg) {
    case WM_DROPFILES: {
        wchar_t path[MAX_PATH];
        if (DragQueryFileW(reinterpret_cast<HDROP>(wp), 0, path, MAX_PATH))
            LoadWav(path);
        DragFinish(reinterpret_cast<HDROP>(wp));
        return 0;
    }
    case WM_GETMINMAXINFO: {
        auto* m = reinterpret_cast<MINMAXINFO*>(lp);
        m->ptMinTrackSize = { static_cast<LONG>(1000 * g.k), static_cast<LONG>(640 * g.k) };
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool SavePng(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* source, const fs::path& file)
{
    D3D11_TEXTURE2D_DESC td;
    source->GetDesc(&td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device->CreateTexture2D(&td, nullptr, &staging)))
        return false;
    context->CopyResource(staging.Get(), source);
    D3D11_MAPPED_SUBRESOURCE map;
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map)))
        return false;
    bool ok = false;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) && SUCCEEDED(wic->CreateStream(&stream)) &&
        SUCCEEDED(stream->InitializeFromFilename(file.c_str(), GENERIC_WRITE)) && SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
        SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) && SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) &&
        SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(td.Width, td.Height))) {
        std::vector<uint8_t> bgra(static_cast<size_t>(td.Width) * td.Height * 4);
        for (UINT y = 0; y < td.Height; ++y) {
            const uint8_t* src = static_cast<const uint8_t*>(map.pData) + static_cast<size_t>(y) * map.RowPitch;
            uint8_t* dst = bgra.data() + static_cast<size_t>(y) * td.Width * 4;
            for (UINT x = 0; x < td.Width; ++x)
                dst[x * 4] = src[x * 4 + 2], dst[x * 4 + 1] = src[x * 4 + 1], dst[x * 4 + 2] = src[x * 4], dst[x * 4 + 3] = 255;
        }
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
        frame->SetPixelFormat(&fmt);
        ok = SUCCEEDED(frame->WritePixels(td.Height, td.Width * 4, static_cast<UINT>(bgra.size()), bgra.data())) && SUCCEEDED(frame->Commit()) &&
             SUCCEEDED(encoder->Commit());
    }
    context->Unmap(staging.Get(), 0);
    return ok;
}

// A made-up recording for --shot: a few "words" of a gliding tone with an envelope.
std::vector<float> DemoRecording()
{
    std::vector<float> s(static_cast<size_t>(Audio::kRate) * 6);
    double ph = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        const double t = static_cast<double>(i) / Audio::kRate;
        const double word = std::fmod(t, 1.2);
        const double env = word < 0.8 ? std::sin(3.14159 * word / 0.8) : 0.0;
        ph += 6.28318 * (180 + 40 * std::sin(t * 2.1)) / Audio::kRate;
        s[i] = static_cast<float>(env * env * 0.5 * (std::sin(ph) + 0.3 * std::sin(ph * 2.0 + 0.4) * std::sin(t * 37)));
    }
    return s;
}

} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    fs::path shotFile;
    for (int i = 1; i < argc; ++i)
        if (std::wstring(argv[i]) == L"--shot" && i + 1 < argc)
            shotFile = argv[++i], g.shot = true;
    LocalFree(argv);

    LoadSettings();
    {
        voicefile::File f; // start on the voice FragmentsVR uses
        voicefile::Read(voicefile::DefaultPath(), &f);
        LoadVoices(f.Get("selected").empty() ? std::string("EXE") : f.Get("selected"));
        Select(g.selected);
    }
    if (!g.shot)
        MigrateOwnVoices();
    if (g.shot) {
        for (int i = 0; i < static_cast<int>(g.voices.size()); ++i)
            if (g.voices[i].name == "Insane Salesman")
                Select(i);
    }
    g.mics = Audio::Devices(true);
    g.outs = Audio::Devices(false);

    const int kW = 1280, kH = 860;
    g.k = g.shot ? 1.0f : GetDpiForSystem() / 96.0f;
    HWND hwnd = nullptr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain> swap;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11Texture2D> offscreen;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0 };
    if (g.shot) {
        D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 1, D3D11_SDK_VERSION, &device, nullptr, &context);
        D3D11_TEXTURE2D_DESC td{};
        td.Width = kW;
        td.Height = kH;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.BindFlags = D3D11_BIND_RENDER_TARGET;
        device->CreateTexture2D(&td, nullptr, &offscreen);
        device->CreateRenderTargetView(offscreen.Get(), nullptr, &rtv);
    } else {
        WNDCLASSEXW wc{ sizeof wc, CS_CLASSDC, WndProc, 0, 0, inst, nullptr, LoadCursor(nullptr, IDC_ARROW), nullptr, nullptr, L"FragmentsVRVoiceLab", nullptr };
        wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
        RegisterClassExW(&wc);
        RECT rc{ 0, 0, static_cast<LONG>(kW * g.k), static_cast<LONG>(kH * g.k) };
        RECT work{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        rc.right = std::min<LONG>(rc.right, (work.right - work.left) * 9 / 10);
        rc.bottom = std::min<LONG>(rc.bottom, (work.bottom - work.top) * 9 / 10);
        AdjustWindowRectExForDpi(&rc, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForSystem());
        const int w = rc.right - rc.left, h = rc.bottom - rc.top;
        hwnd = CreateWindowExW(0, wc.lpszClassName, L"FragmentsVR Voice Lab", WS_OVERLAPPEDWINDOW, work.left + (work.right - work.left - w) / 2,
            work.top + (work.bottom - work.top - h) / 2, w, h, nullptr, nullptr, inst, nullptr);
        BOOL dark = TRUE;
        DwmSetWindowAttribute(hwnd, 20, &dark, sizeof dark);
        DragAcceptFiles(hwnd, TRUE);
        DXGI_SWAP_CHAIN_DESC sd{};
        sd.BufferCount = 2;
        sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.OutputWindow = hwnd;
        sd.SampleDesc.Count = 1;
        sd.Windowed = TRUE;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        if (FAILED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 1, D3D11_SDK_VERSION, &sd, &swap, &device, nullptr, &context))) {
            MessageBoxW(nullptr, L"Could not start Direct3D 11.", L"Voice Lab", MB_ICONERROR);
            return 1;
        }
        ComPtr<ID3D11Texture2D> back;
        swap->GetBuffer(0, IID_PPV_ARGS(&back));
        device->CreateRenderTargetView(back.Get(), nullptr, &rtv);
        ShowWindow(hwnd, SW_SHOWDEFAULT);
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    SetupStyle();
    if (hwnd)
        ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(device.Get(), context.Get());

    if (g.shot) {
        g.audio.SetRecording(DemoRecording());
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(static_cast<float>(kW), static_cast<float>(kH));
        for (int frame = 0; frame < 4; ++frame) {
            io.DeltaTime = 1.0f / 60;
            ImGui_ImplDX11_NewFrame();
            ImGui::NewFrame();
            DrawUi(nullptr);
            ImGui::Render();
            const float clear[4] = { kBg.x, kBg.y, kBg.z, 1 };
            context->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
            context->ClearRenderTargetView(rtv.Get(), clear);
            D3D11_VIEWPORT vp{ 0, 0, static_cast<float>(kW), static_cast<float>(kH), 0, 1 };
            context->RSSetViewports(1, &vp);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        }
        const bool ok = SavePng(device.Get(), context.Get(), offscreen.Get(), shotFile);
        ImGui_ImplDX11_Shutdown();
        ImGui::DestroyContext();
        return ok ? 0 : 1;
    }

    g.audio.SetVoice(g.cur);
    g.sent = g.cur.ToText();
    Restart();

    bool quit = false;
    while (!quit) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT)
                quit = true;
        }
        if (quit)
            break;
        if (IsIconic(hwnd)) { // minimized: the audio keeps going, nothing to draw
            Sleep(50);
            continue;
        }
        RECT cr;
        GetClientRect(hwnd, &cr);
        static LONG lastW = 0, lastH = 0;
        if (cr.right > 0 && cr.bottom > 0 && (cr.right != lastW || cr.bottom != lastH)) {
            lastW = cr.right, lastH = cr.bottom;
            rtv.Reset();
            swap->ResizeBuffers(0, cr.right, cr.bottom, DXGI_FORMAT_UNKNOWN, 0);
            ComPtr<ID3D11Texture2D> back;
            swap->GetBuffer(0, IID_PPV_ARGS(&back));
            device->CreateRenderTargetView(back.Get(), nullptr, &rtv);
        }
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        DrawUi(hwnd);
        ImGui::Render();
        const float clear[4] = { kBg.x, kBg.y, kBg.z, 1 };
        context->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
        context->ClearRenderTargetView(rtv.Get(), clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        swap->Present(1, 0); // vsync: ~60 frames a second, little GPU
    }
    g.audio.Stop();
    SaveSettings();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    CoUninitialize();
    return 0;
}
