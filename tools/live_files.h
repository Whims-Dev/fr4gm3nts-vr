// Which installed files an update may replace while SteamVR runs: the panel and what only the panel uses.
// Everything else (the driver, its settings file and manifest, openvr_api.dll, the Quest app the driver reads at
// its start) needs SteamVR closed. A path from the installer's list is "live" when it starts with one of these.
// Read by the installer (fvr_setup) and by scripts\make_installer.ps1, which takes the quoted strings on the
// lines between the braces: one per line. A file nobody thought of is NOT here, so it restarts SteamVR (safe).
#pragma once
#include <string>

inline constexpr const char* kLiveFiles[] = {
    "fragments/bin/win64/fvr_",
    "fragments/bin/win64/addons/",
    "tools/adb/",
    "THIRD_PARTY_NOTICES.md",
};

inline bool IsLiveFile(const std::string& path)
{
    for (const char* p : kLiveFiles)
        if (path.rfind(p, 0) == 0)
            return true;
    return false;
}
