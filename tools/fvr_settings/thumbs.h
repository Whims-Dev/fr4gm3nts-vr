#pragma once

// Small pictures from the web (a search result's thumbnail), fetched and decoded on a thread of
// their own and kept for a while. Get() never waits: null until it's there (Version() goes up
// when one arrives, so whoever shows them can redraw).

#include "media.h"

#include <cstdint>
#include <memory>
#include <string>

namespace thumbs {

constexpr int kWidth = 192, kHeight = 108; // 16:9

std::shared_ptr<const media::Picture> Get(const std::string& url);
uint64_t Version();
void Shutdown(); // lets the thread finish (at exit)

} // namespace thumbs
