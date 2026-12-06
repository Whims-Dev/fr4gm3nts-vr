#pragma once
// Desktop notices for problems the VR panel can't show (see notify.cpp).

#include <filesystem>
#include <windows.h>

namespace notify {

enum class Kind { None = 0, OldQuestApp = 1, NewerQuestApp = 2 };

void Start();
void Update(Kind kind); // what the driver reports now; cheap, call often (any thread)
void Stop();

// The logo PNG as an icon, the system's large or small icon size; null if it can't be read.
HICON IconFromPng(const std::filesystem::path& file, bool smallSize = false);

} // namespace notify
