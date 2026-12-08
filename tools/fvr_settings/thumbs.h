#pragma once

// Small pictures from the web (a search result's thumbnail), fetched and decoded on a thread of
// their own and kept for a while. Also pictures on this PC: "file:<path>" is a thumbnail of a
// file (kFileWidth x kFileHeight, cropped), "big:<path>" the whole picture fitted inside
// kBigWidth x kBigHeight (forgotten soon after it's no longer shown). Paths are UTF-8.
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

std::shared_ptr<const media::Picture> Get(const std::string& url);
uint64_t Version();
void Shutdown(); // lets the thread finish (at exit)

} // namespace thumbs
