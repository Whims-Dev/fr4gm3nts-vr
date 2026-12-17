#pragma once

// The voice changer's voices file, shared by the panel (Gadgets page) and Voice Lab: Documents\FragmentsVR\Add-ons\voices.ini
// (FVR_ADDONS_DIR=<folder> for tests). Lines:
//   # comment
//   on=1                  (the panel's: Change my voice)
//   selected=<name>       (the panel's: the voice VR uses)
//   hear_volume=0.7       (the panel's)
//   voice=<name>|<voicefx text>   one per voice of the user's own (built-in voices aren't saved)
// Both programs rewrite it whole, through a temporary file renamed over it (never half-written), and watch its time to
// reload what the other one saved. Windows only (tools, not the driver).

#include <windows.h>
#include <shlobj.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace voicefile {

struct File
{
    std::vector<std::string> other;                          // every other line, in order (comments, on=, selected=, ...)
    std::vector<std::pair<std::string, std::string>> voices; // name, voice text

    std::string Get(const std::string& key) const
    {
        for (const std::string& l : other)
            if (l.size() > key.size() && l.compare(0, key.size(), key) == 0 && l[key.size()] == '=')
                return l.substr(key.size() + 1);
        return {};
    }
    void Set(const std::string& key, const std::string& value)
    {
        for (std::string& l : other)
            if (l.size() > key.size() && l.compare(0, key.size(), key) == 0 && l[key.size()] == '=') {
                l = key + "=" + value;
                return;
            }
        other.push_back(key + "=" + value);
    }
};

inline std::filesystem::path DefaultPath()
{
    wchar_t over[1024]{};
    if (const DWORD n = GetEnvironmentVariableW(L"FVR_ADDONS_DIR", over, 1024); n > 0 && n < 1024)
        return std::filesystem::path(over) / L"voices.ini";
    wchar_t* docs = nullptr;
    std::filesystem::path p;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docs)))
        p = std::filesystem::path(docs) / L"FragmentsVR" / L"Add-ons" / L"voices.ini";
    CoTaskMemFree(docs);
    return p;
}

// A voice name that fits the format (no '|' or line breaks), trimmed.
inline std::string CleanName(std::string n)
{
    for (char& c : n)
        if (c == '|' || c == '\n' || c == '\r')
            c = '-';
    while (!n.empty() && n.back() == ' ')
        n.pop_back();
    while (!n.empty() && n.front() == ' ')
        n.erase(n.begin());
    return n;
}

inline bool Read(const std::filesystem::path& path, File* out)
{
    *out = File{};
    std::ifstream f(path);
    if (!f)
        return false;
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.rfind("voice=", 0) == 0) {
            const std::string v = line.substr(6);
            const size_t bar = v.find('|');
            if (bar != std::string::npos && bar > 0)
                out->voices.emplace_back(v.substr(0, bar), v.substr(bar + 1));
        } else if (!line.empty()) {
            out->other.push_back(line);
        }
    }
    return true;
}

inline bool Write(const std::filesystem::path& path, const File& file)
{
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::filesystem::path temp = path;
    temp += L".tmp";
    {
        std::ofstream f(temp, std::ios::trunc);
        if (!f)
            return false;
        for (const std::string& l : file.other)
            f << l << "\n";
        for (const auto& [name, text] : file.voices)
            f << "voice=" << name << "|" << text << "\n";
        if (!f.flush())
            return false;
    }
    // (retried: the other program may be reading it this instant)
    for (int i = 0; i < 20; ++i) {
        if (MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return true;
        Sleep(10);
    }
    std::filesystem::remove(temp, ec);
    return false;
}

// When it was last written (0: no file): compare to notice the other program's saves.
inline int64_t Stamp(const std::filesystem::path& path)
{
    std::error_code ec;
    const auto t = std::filesystem::last_write_time(path, ec);
    return ec ? 0 : static_cast<int64_t>(t.time_since_epoch().count());
}

} // namespace voicefile
