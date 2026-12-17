#pragma once

// Meme captions: a white bar on top of a photo or GIF with the text in it, in big black Impact.
// The result is a new file in Pictures\FragmentsVR (the original stays), copied to the clipboard.
// The same layout is used for the file and for the photo card's preview while typing.
// And cropping, the same way: a new file, copied. A GIF keeps every picture's own colors (nothing is lost).

#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace caption {

// Where the text goes on a picture `width` pixels wide (everything in those pixels).
struct Layout
{
    struct Line { int from = 0, to = 0; }; // bytes of the text
    std::vector<Line> lines;               // at least one
    float px = 0, lineH = 0, barH = 0;     // letter size, line spacing, the white bar's height
    float Top(int line) const { return (barH - lineH * lines.size()) * 0.5f + lineH * line; }
};
// `measure`: how wide a piece of text is at a letter size.
Layout LayOut(const std::string& text, float width, const std::function<float(const std::string&, float)>& measure);

struct Job
{
    std::mutex lock;
    bool done = false;
    std::filesystem::path from, file; // `file` empty: it didn't work
    bool copied = false;
};
std::shared_ptr<Job> Start(const std::filesystem::path& from, const std::string& text); // on a thread of its own
// Waits for it (COM must be up). `to` empty: a new file in Pictures\FragmentsVR.
std::filesystem::path Make(const std::filesystem::path& from, std::string text, const std::filesystem::path& to = {});

// The part to keep, 0..1 from the top left.
struct Part { float x0 = 0, y0 = 0, x1 = 1, y1 = 1; };
std::shared_ptr<Job> StartCrop(const std::filesystem::path& from, const Part& part);
std::filesystem::path Crop(const std::filesystem::path& from, const Part& part, const std::filesystem::path& to = {});

} // namespace caption
