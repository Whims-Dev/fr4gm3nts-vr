#include "media.h"

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>

namespace media {

using namespace winrt::Windows::Media::Control;
namespace imaging = winrt::Windows::Graphics::Imaging;

double SteadyNow()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

namespace {

// The cover from Windows (any size and shape) -> kArtSize square, the middle kept. Null when
// the app gives none (or it won't decode).
std::shared_ptr<const Art> LoadArt(const winrt::Windows::Storage::Streams::IRandomAccessStreamReference& ref)
{
    if (!ref)
        return nullptr;
    const auto stream = ref.OpenReadAsync().get();
    const auto decoder = imaging::BitmapDecoder::CreateAsync(stream).get();
    const uint32_t w = decoder.PixelWidth(), h = decoder.PixelHeight();
    if (w == 0 || h == 0)
        return nullptr;
    const double scale = static_cast<double>(kArtSize) / std::min(w, h);
    const uint32_t sw = std::max<uint32_t>(kArtSize, static_cast<uint32_t>(std::lround(w * scale)));
    const uint32_t sh = std::max<uint32_t>(kArtSize, static_cast<uint32_t>(std::lround(h * scale)));
    imaging::BitmapTransform t;
    t.ScaledWidth(sw);
    t.ScaledHeight(sh);
    t.InterpolationMode(imaging::BitmapInterpolationMode::Fant);
    t.Bounds({ (sw - kArtSize) / 2, (sh - kArtSize) / 2, static_cast<uint32_t>(kArtSize), static_cast<uint32_t>(kArtSize) });
    const auto data = decoder.GetPixelDataAsync(imaging::BitmapPixelFormat::Rgba8, imaging::BitmapAlphaMode::Straight, t,
                                    imaging::ExifOrientationMode::RespectExifOrientation, imaging::ColorManagementMode::DoNotColorManage)
                          .get();
    const winrt::com_array<uint8_t> bytes = data.DetachPixelData();
    if (bytes.size() < static_cast<size_t>(kArtSize) * kArtSize * 4)
        return nullptr;
    auto art = std::make_shared<Art>();
    art->pixels.resize(static_cast<size_t>(kArtSize) * kArtSize);
    std::memcpy(art->pixels.data(), bytes.data(), art->pixels.size() * 4);
    return art;
}


std::string Utf8(const winrt::hstring& s)
{
    return winrt::to_string(s);
}

// "Spotify.exe" -> "Spotify", "Microsoft.ZuneMusic_8wekyb3d8bbwe!Microsoft.ZuneMusic" -> "Media Player".
std::string AppName(const std::string& id)
{
    std::string s = id;
    if (const size_t bang = s.find('!'); bang != std::string::npos)
        s = s.substr(0, bang);
    if (const size_t us = s.find('_'); us != std::string::npos && s.find('.') < us)
        s = s.substr(0, us); // a packaged app's family name
    if (s.size() > 4 && _stricmp(s.c_str() + s.size() - 4, ".exe") == 0)
        s.resize(s.size() - 4);
    std::string lower = s;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    static const std::pair<const char*, const char*> known[] = {
        { "spotify", "Spotify" }, { "chrome", "Chrome" }, { "msedge", "Edge" }, { "firefox", "Firefox" },
        { "zunemusic", "Media Player" }, { "brave", "Brave" }, { "opera", "Opera" }, { "vlc", "VLC" },
        { "applemusic", "Apple Music" }, { "tidal", "TIDAL" }, { "deezer", "Deezer" }, { "discord", "Discord" },
    };
    for (const auto& [key, name] : known)
        if (lower.find(key) != std::string::npos)
            return name;
    if (const size_t dot = s.rfind('.'); dot != std::string::npos && dot + 1 < s.size())
        s = s.substr(dot + 1); // "Company.App" -> "App"
    // An app that registers by a hash (e.g. "308046B0AF4A39CB") has no name worth showing.
    if (s.size() >= 8 && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isxdigit(c) != 0; }))
        return "";
    return s;
}

} // namespace

void Player::Start()
{
    if (m_thread.joinable())
        return;
    m_stop = false;
    m_thread = std::thread([this] { Run(); });
}

void Player::Stop()
{
    m_stop = true;
    if (m_thread.joinable())
        m_thread.join();
}

NowPlaying Player::Get() const
{
    std::lock_guard l(m_mutex);
    return m_now;
}

void Player::Send(Command c, double seconds)
{
    std::lock_guard l(m_mutex);
    m_commands.emplace_back(c, seconds);
}

void Player::Run()
{
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
    } catch (...) {
    }
    GlobalSystemMediaTransportControlsSessionManager manager{ nullptr };
    auto lastPoll = std::chrono::steady_clock::now() - std::chrono::seconds(10);
    // The cover belongs to one song: fetched again when the song changes, and retried for a
    // few polls while the app hasn't attached one yet (Spotify sends it a moment later).
    std::string artKey;
    std::shared_ptr<const Art> art;
    int artTries = 0;
    double timelineStart = 0, timelineEnd = 0, timelinePos = 0; // as Windows last reported them (for the log)
    bool timelineLost = false;
    while (!m_stop) {
        std::vector<std::pair<Command, double>> commands;
        {
            std::lock_guard l(m_mutex);
            commands.swap(m_commands);
        }
        const auto now = std::chrono::steady_clock::now();
        if (commands.empty() && now - lastPoll < std::chrono::milliseconds(700)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }
        lastPoll = now;
        NowPlaying np;
        try {
            if (!manager)
                manager = GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
            const auto session = manager.GetCurrentSession();
            if (!session && !commands.empty() && log)
                log("media: button pressed, but Windows reports nothing playing");
            if (session) {
                for (const auto& [c, seconds] : commands) {
                    const char* name = c == Command::Previous ? "previous" : c == Command::Next ? "next" : c == Command::Seek ? "seek" : "play/pause";
                    bool ok = false;
                    try {
                        if (c == Command::Previous)
                            ok = session.TrySkipPreviousAsync().get();
                        else if (c == Command::Next)
                            ok = session.TrySkipNextAsync().get();
                        else if (c == Command::Seek) // position in 100 ns units, from the timeline's start
                            ok = session.TryChangePlaybackPositionAsync(
                                session.GetTimelineProperties().StartTime().count() + static_cast<int64_t>(seconds * 1e7)).get();
                        else
                            ok = session.TryTogglePlayPauseAsync().get();
                    } catch (const winrt::hresult_error& e) {
                        if (log)
                            log(std::string("media: ") + name + " failed: " + winrt::to_string(e.message()));
                        continue;
                    }
                    if (log)
                        log(std::string("media: ") + name + " to " + Utf8(session.SourceAppUserModelId()) +
                            (ok ? ": done" : ": the app refused"));
                }
                const auto props = session.TryGetMediaPropertiesAsync().get();
                const auto playback = session.GetPlaybackInfo();
                const auto controls = playback.Controls();
                np.available = true;
                np.title = Utf8(props.Title());
                np.artist = Utf8(props.Artist());
                if (np.artist.empty())
                    np.artist = Utf8(props.AlbumArtist());
                np.app = AppName(Utf8(session.SourceAppUserModelId()));
                np.playing = playback.PlaybackStatus() == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing;
                np.canPrevious = controls.IsPreviousEnabled();
                np.canNext = controls.IsNextEnabled();
                np.canPlayPause = controls.IsPlayPauseToggleEnabled() || controls.IsPlayEnabled() || controls.IsPauseEnabled();
                np.album = Utf8(props.AlbumTitle());

                // Timeline: Windows gives the position as of LastUpdatedTime; while playing, it has
                // moved on since. Kept as (position, steady time) so the panel can count on its own.
                const auto timeline = session.GetTimelineProperties();
                const double start = timeline.StartTime().count() / 1e7;
                np.duration = std::max(0.0, timeline.EndTime().count() / 1e7 - start);
                double pos = timeline.Position().count() / 1e7 - start;
                timelineStart = start;
                timelineEnd = timeline.EndTime().count() / 1e7;
                timelinePos = timeline.Position().count() / 1e7;
                if (np.playing) {
                    const double since = std::chrono::duration<double>(winrt::clock::now() - timeline.LastUpdatedTime()).count();
                    if (since > 0 && since < 24 * 3600)
                        pos += since;
                }
                if (np.duration > 0)
                    pos = std::min(pos, np.duration);
                np.position = std::max(0.0, pos);
                np.positionAt = SteadyNow();
                np.canSeek = np.duration > 0 && controls.IsPlaybackPositionEnabled();

                const std::string key = np.app + "\n" + np.title + "\n" + np.artist + "\n" + np.album;
                if (key != artKey) {
                    artKey = key;
                    art = nullptr;
                    artTries = 0;
                }
                if (!art && artTries < 8) {
                    ++artTries;
                    try {
                        art = LoadArt(props.Thumbnail());
                    } catch (...) {
                        art = nullptr;
                    }
                    if (art && log)
                        log("media: got the cover for \"" + np.title + "\"");
                }
                np.art = art;
            }
        } catch (const winrt::hresult_error& e) {
            if (log)
                log("media: Windows' media sessions failed: " + winrt::to_string(e.message()));
            manager = nullptr; // try again next time (e.g. the media service restarted)
        } catch (...) {
            if (log)
                log("media: Windows' media sessions failed");
            manager = nullptr;
        }
        if (log && (np.available != m_now.available || np.title != m_now.title || np.playing != m_now.playing ||
                       np.canPrevious != m_now.canPrevious || np.canNext != m_now.canNext || np.canPlayPause != m_now.canPlayPause))
            log(np.available ? "media: " + np.app + " - \"" + np.title + "\" " + (np.playing ? "playing" : "paused") +
                                   ", buttons: previous " + (np.canPrevious ? "yes" : "no") + ", play/pause " +
                                   (np.canPlayPause ? "yes" : "no") + ", next " + (np.canNext ? "yes" : "no")
                             : std::string("media: nothing playing"));
        std::lock_guard l(m_mutex);
        const bool sameSong = np.available && m_now.available && np.app == m_now.app && np.title == m_now.title &&
                              np.artist == m_now.artist && np.album == m_now.album;
        // Some players (browsers) report no length for a while after a seek, until paused. Same
        // song: keep counting from what we had (and what the seek set) rather than hide the bar.
        if (sameSong && np.duration <= 0 && m_now.duration > 0) {
            if (log && !timelineLost)
                log("media: \"" + np.title + "\" timeline gone (reported start " + std::to_string(timelineStart) + " end " +
                    std::to_string(timelineEnd) + " position " + std::to_string(timelinePos) + "): keeping the last one");
            timelineLost = true;
            np.duration = m_now.duration;
            np.position = m_now.position;
            np.positionAt = m_now.positionAt;
            np.canSeek = m_now.canSeek;
        } else if (np.duration > 0) {
            timelineLost = false;
        }
        // A position that only moved on as expected isn't news (the panel counts it itself):
        // keep the old one so nothing redraws for it.
        if (np.available && m_now.available && np.playing == m_now.playing && np.duration == m_now.duration &&
            std::fabs(np.PositionNow(np.positionAt) - m_now.PositionNow(np.positionAt)) < 0.75) {
            np.position = m_now.position;
            np.positionAt = m_now.positionAt;
        }
        if (!(np == m_now)) {
            m_now = np;
            ++m_version;
        }
    }
}

std::shared_ptr<const Picture> DecodePicture(const std::string& bytes, int w, int h, bool fit)
{
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
    } catch (...) { // (already set up on this thread)
    }
    try {
        winrt::Windows::Storage::Streams::InMemoryRandomAccessStream stream;
        winrt::Windows::Storage::Streams::DataWriter writer(stream);
        writer.WriteBytes(winrt::array_view<const uint8_t>(reinterpret_cast<const uint8_t*>(bytes.data()),
            reinterpret_cast<const uint8_t*>(bytes.data()) + bytes.size()));
        writer.StoreAsync().get();
        writer.DetachStream();
        stream.Seek(0);
        const auto decoder = imaging::BitmapDecoder::CreateAsync(stream).get();
        const uint32_t pw = decoder.PixelWidth(), ph = decoder.PixelHeight();
        if (pw == 0 || ph == 0 || w <= 0 || h <= 0)
            return nullptr;
        if (fit) {
            const double s = std::min({ 1.0, static_cast<double>(w) / pw, static_cast<double>(h) / ph });
            w = std::max(1, static_cast<int>(std::lround(pw * s)));
            h = std::max(1, static_cast<int>(std::lround(ph * s)));
        }
        const double scale = std::max(static_cast<double>(w) / pw, static_cast<double>(h) / ph);
        const uint32_t sw = std::max<uint32_t>(w, static_cast<uint32_t>(std::lround(pw * scale)));
        const uint32_t sh = std::max<uint32_t>(h, static_cast<uint32_t>(std::lround(ph * scale)));
        imaging::BitmapTransform t;
        t.ScaledWidth(sw);
        t.ScaledHeight(sh);
        t.InterpolationMode(imaging::BitmapInterpolationMode::Fant);
        t.Bounds({ (sw - w) / 2, (sh - h) / 2, static_cast<uint32_t>(w), static_cast<uint32_t>(h) });
        const auto data = decoder.GetPixelDataAsync(imaging::BitmapPixelFormat::Rgba8, imaging::BitmapAlphaMode::Straight, t,
                                        imaging::ExifOrientationMode::RespectExifOrientation, imaging::ColorManagementMode::DoNotColorManage)
                              .get();
        const winrt::com_array<uint8_t> px = data.DetachPixelData();
        if (px.size() < static_cast<size_t>(w) * h * 4)
            return nullptr;
        auto pic = std::make_shared<Picture>();
        pic->width = w;
        pic->height = h;
        pic->sourceWidth = static_cast<int>(pw);
        pic->sourceHeight = static_cast<int>(ph);
        pic->pixels.resize(static_cast<size_t>(w) * h);
        std::memcpy(pic->pixels.data(), px.data(), pic->pixels.size() * 4);
        return pic;
    } catch (...) {
        return nullptr;
    }
}

std::shared_ptr<const Picture> DecodeAnimation(const std::string& bytes, int w, int h, size_t maxBytes)
{
    if (bytes.size() < 6 || bytes.compare(0, 4, "GIF8") != 0)
        return DecodePicture(bytes, w, h, true);
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
    } catch (...) {
    }
    try {
        winrt::Windows::Storage::Streams::InMemoryRandomAccessStream stream;
        winrt::Windows::Storage::Streams::DataWriter writer(stream);
        writer.WriteBytes(winrt::array_view<const uint8_t>(reinterpret_cast<const uint8_t*>(bytes.data()),
            reinterpret_cast<const uint8_t*>(bytes.data()) + bytes.size()));
        writer.StoreAsync().get();
        writer.DetachStream();
        stream.Seek(0);
        const auto decoder = imaging::BitmapDecoder::CreateAsync(stream).get();
        const uint32_t count = decoder.FrameCount();
        if (count < 2)
            return DecodePicture(bytes, w, h, true);
        auto u16 = [](const imaging::BitmapPropertySet& set, const wchar_t* key, int fallback) {
            if (const auto v = set.TryLookup(key)) {
                const auto box = v.Value();
                if (const auto x = box.try_as<winrt::Windows::Foundation::IReference<uint16_t>>())
                    return static_cast<int>(x.Value());
                if (const auto x = box.try_as<winrt::Windows::Foundation::IReference<uint8_t>>())
                    return static_cast<int>(x.Value());
            }
            return fallback;
        };
        // The canvas: the GIF's own screen size.
        int cw = static_cast<int>(decoder.PixelWidth()), ch = static_cast<int>(decoder.PixelHeight());
        try {
            const auto screen = decoder.BitmapContainerProperties().GetPropertiesAsync(std::vector<winrt::hstring>{ L"/logscrdesc/Width", L"/logscrdesc/Height" }).get();
            cw = u16(screen, L"/logscrdesc/Width", cw);
            ch = u16(screen, L"/logscrdesc/Height", ch);
        } catch (...) {
        }
        if (cw <= 0 || ch <= 0 || cw > 4096 || ch > 4096)
            return DecodePicture(bytes, w, h, true);
        const double s = std::min({ 1.0, static_cast<double>(w) / cw, static_cast<double>(h) / ch });
        const int ow = std::max(1, static_cast<int>(std::lround(cw * s))), oh = std::max(1, static_cast<int>(std::lround(ch * s)));
        // Keep every step-th frame so the frames fit in maxBytes.
        const size_t frameBytes = static_cast<size_t>(ow) * oh * 4;
        const uint32_t keep = std::max<uint32_t>(1, static_cast<uint32_t>(maxBytes / frameBytes));
        const uint32_t step = (count + keep - 1) / keep;

        auto pic = std::make_shared<Picture>();
        pic->width = ow;
        pic->height = oh;
        pic->sourceWidth = cw;
        pic->sourceHeight = ch;
        std::vector<uint32_t> canvas(static_cast<size_t>(cw) * ch, 0), saved;
        int pending = 0; // time of skipped frames, added to the next one kept
        for (uint32_t i = 0; i < count; ++i) {
            const auto frame = decoder.GetFrameAsync(i).get();
            int left = 0, top = 0, delay = 10, disposal = 0;
            try {
                const auto p = frame.BitmapProperties().GetPropertiesAsync(
                    std::vector<winrt::hstring>{ L"/imgdesc/Left", L"/imgdesc/Top", L"/grctlext/Delay", L"/grctlext/Disposal" }).get();
                left = u16(p, L"/imgdesc/Left", 0);
                top = u16(p, L"/imgdesc/Top", 0);
                delay = u16(p, L"/grctlext/Delay", 10);
                disposal = u16(p, L"/grctlext/Disposal", 0);
            } catch (...) {
            }
            const int fw = static_cast<int>(frame.PixelWidth()), fh = static_cast<int>(frame.PixelHeight());
            const auto data = frame.GetPixelDataAsync(imaging::BitmapPixelFormat::Rgba8, imaging::BitmapAlphaMode::Straight, imaging::BitmapTransform(),
                                       imaging::ExifOrientationMode::IgnoreExifOrientation, imaging::ColorManagementMode::DoNotColorManage)
                                  .get();
            const winrt::com_array<uint8_t> px = data.DetachPixelData();
            if (px.size() < static_cast<size_t>(fw) * fh * 4)
                break;
            if (disposal == 3)
                saved = canvas;
            for (int y = 0; y < fh; ++y) { // (a GIF's transparency is all or nothing: see-through keeps what's under it)
                const int cy = top + y;
                if (cy < 0 || cy >= ch)
                    continue;
                for (int x = 0; x < fw; ++x) {
                    const int cx = left + x;
                    if (cx < 0 || cx >= cw)
                        continue;
                    uint32_t v;
                    std::memcpy(&v, &px[(static_cast<size_t>(y) * fw + x) * 4], 4);
                    if (v >> 24)
                        canvas[static_cast<size_t>(cy) * cw + cx] = v | 0xFF000000u;
                }
            }
            const int ms = delay <= 1 ? 100 : delay * 10; // (browsers: 0 or 1 hundredths = 100 ms)
            if (i % step == 0) {
                // Scaled down to ow x oh (each output pixel the average of the canvas pixels under it).
                std::vector<uint32_t> out(static_cast<size_t>(ow) * oh);
                for (int y = 0; y < oh; ++y) {
                    const int y0 = y * ch / oh, y1 = std::max(y0 + 1, (y + 1) * ch / oh);
                    for (int x = 0; x < ow; ++x) {
                        const int x0 = x * cw / ow, x1 = std::max(x0 + 1, (x + 1) * cw / ow);
                        uint32_t r = 0, g = 0, b = 0, a = 0, n = 0;
                        for (int yy = y0; yy < y1; ++yy)
                            for (int xx = x0; xx < x1; ++xx) {
                                const uint32_t v = canvas[static_cast<size_t>(yy) * cw + xx];
                                const uint32_t al = v >> 24;
                                r += (v & 0xFF) * al, g += ((v >> 8) & 0xFF) * al, b += ((v >> 16) & 0xFF) * al, a += al, ++n;
                            }
                        out[static_cast<size_t>(y) * ow + x] = a == 0 ? 0u : (r / a) | ((g / a) << 8) | ((b / a) << 16) | ((a / n) << 24);
                    }
                }
                pic->frames.push_back(std::move(out));
                pic->delaysMs.push_back(ms + pending);
                pending = 0;
            } else if (!pic->delaysMs.empty()) {
                pic->delaysMs.back() += ms;
            } else {
                pending += ms;
            }
            if (disposal == 2) { // back to the background (see-through) where this frame was
                for (int y = std::max(0, top); y < std::min(ch, top + fh); ++y)
                    std::fill(canvas.begin() + static_cast<size_t>(y) * cw + std::max(0, left), canvas.begin() + static_cast<size_t>(y) * cw + std::min(cw, left + fw), 0u);
            } else if (disposal == 3 && !saved.empty()) {
                canvas.swap(saved);
            }
        }
        if (pic->frames.empty())
            return nullptr;
        pic->pixels = pic->frames.front();
        for (const int d : pic->delaysMs)
            pic->totalMs += d;
        if (pic->frames.size() < 2) { // (one frame left: a still picture)
            pic->frames.clear();
            pic->delaysMs.clear();
            pic->totalMs = 0;
        }
        return pic;
    } catch (...) {
        return nullptr;
    }
}
} // namespace media
