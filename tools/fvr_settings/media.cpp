#include "media.h"

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.Control.h>

#include <algorithm>
#include <cctype>
#include <chrono>

namespace media {

using namespace winrt::Windows::Media::Control;

namespace {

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

void Player::Send(Command c)
{
    std::lock_guard l(m_mutex);
    m_commands.push_back(c);
}

void Player::SetDemo(const NowPlaying& np)
{
    std::lock_guard l(m_mutex);
    m_now = np;
    ++m_version;
}

void Player::Run()
{
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
    } catch (...) {
    }
    GlobalSystemMediaTransportControlsSessionManager manager{ nullptr };
    auto lastPoll = std::chrono::steady_clock::now() - std::chrono::seconds(10);
    while (!m_stop) {
        std::vector<Command> commands;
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
                for (const Command c : commands) {
                    const char* name = c == Command::Previous ? "previous" : c == Command::Next ? "next" : "play/pause";
                    bool ok = false;
                    try {
                        if (c == Command::Previous)
                            ok = session.TrySkipPreviousAsync().get();
                        else if (c == Command::Next)
                            ok = session.TrySkipNextAsync().get();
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
        if (!(np == m_now)) {
            m_now = np;
            ++m_version;
        }
    }
}

} // namespace media
