#pragma once

// Small pictures from the web (a search result's thumbnail), fetched and decoded on a thread of
// their own and kept for a while. Also pictures on this PC: "file:<path>" is a thumbnail of a
// file (kFileWidth x kFileHeight, cropped), "big:<path>" the whole picture fitted inside
// kBigWidth x kBigHeight (forgotten soon after it's no longer shown). Paths are UTF-8.
// "icon:<path>" a file's picture cropped square to kIconSize (a notification's avatar).
// "web:<https url>" is a whole web picture (a notification's image link) fitted inside kWebWidth x kWebHeight:
// up to 10 MB, kept in memory only, forgotten a minute after it's no longer shown.
// Get() never waits: null until it's there (Version() goes up
// when one arrives, so whoever shows them can redraw).

#include "media.h"

#include <cstdint>
#include <memory>
#include <string>

namespace thumbs {

constexpr int kWidth = 192, kHeight = 108; // 16:9
constexpr int kFileWidth = 320, kFileHeight = 180;
constexpr int kBigWidth = 1600, kBigHeight = 1000;
constexpr int kWebWidth = 800, kWebHeight = 400;
constexpr int kAnimWidth = 800, kAnimHeight = 480; // an animated GIF's frames (web:), at most 64 MB of them (longer ones skip frames)
constexpr int kIconSize = 128;

std::shared_ptr<const media::Picture> Get(const std::string& url);
bool Failed(const std::string& url); // it was tried and didn't download or decode
uint64_t Version();
void Shutdown(); // lets the thread finish (at exit)

} // namespace thumbs
