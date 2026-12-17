#include "stems.h"
#include "audio_io.h"

#include <chrono>
#include <cwctype>

namespace fs = std::filesystem;

namespace stems {

std::vector<Stem> Find(const fs::path& folder, const std::vector<std::pair<std::string, std::string>>& words)
{
    std::vector<fs::path> files;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end && files.size() < 500; it.increment(ec)) {
        std::wstring e = it->path().extension().wstring();
        std::transform(e.begin(), e.end(), e.begin(), ::towlower);
        if (e == L".wav" || e == L".mp3" || e == L".flac" || e == L".m4a" || e == L".aac" || e == L".wma")
            files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    std::vector<Stem> out;
    for (const auto& [id, word] : words) {
        const std::wstring w(word.begin(), word.end()); // (plain ASCII words)
        const fs::path* best = nullptr;
        size_t bestAfter = 0, bestLen = 0;
        for (const fs::path& f : files) {
            std::wstring name = f.stem().wstring();
            std::transform(name.begin(), name.end(), name.begin(), ::towlower);
            const size_t at = name.rfind(w);
            if (w.empty() || at == std::wstring::npos)
                continue;
            const size_t after = name.size() - at; // (a tie goes to the shorter name: "vocals", not "no_vocals")
            if (!best || after < bestAfter || (after == bestAfter && name.size() < bestLen)) {
                best = &f;
                bestAfter = after;
                bestLen = name.size();
            }
        }
        if (best)
            out.push_back({ id, *best });
    }
    return out;
}

struct Mixer::Track
{
    std::string id;
    sb::Reader reader;
    float gain = 0, target = 0, step = 0;
};

Mixer::Mixer() = default;
Mixer::~Mixer() = default;

bool Mixer::Open(const std::vector<Stem>& stems)
{
    m_tracks.clear();
    m_rate = 0;
    for (const Stem& s : stems) {
        auto t = std::make_unique<Track>();
        t->id = s.id;
        if (!t->reader.Open(s.path, m_rate)) // (all at the first one's rate)
            continue;
        m_rate = t->reader.Rate();
        m_tracks.push_back(std::move(t));
    }
    return !m_tracks.empty();
}

void Mixer::SetMix(const std::map<std::string, float>& gains, float fadeSec)
{
    const float frames = std::max(1.0f, std::max(0.02f, fadeSec) * static_cast<float>(m_rate)); // (never a hard cut: it clicks)
    for (auto& t : m_tracks) {
        const auto it = gains.find(t->id);
        t->target = it == gains.end() ? 0.0f : std::clamp(it->second, 0.0f, 1.0f);
        t->step = (t->target - t->gain) / frames;
    }
}

bool Mixer::Silent() const
{
    return std::all_of(m_tracks.begin(), m_tracks.end(), [](const auto& t) { return t->gain == 0 && t->target == 0; });
}

void Mixer::Seek(double seconds)
{
    for (auto& t : m_tracks)
        t->reader.Seek(seconds);
}

bool Mixer::Mix(float* out, int frames)
{
    std::fill(out, out + static_cast<size_t>(frames) * 2, 0.0f);
    m_part.resize(static_cast<size_t>(frames) * 2);
    int done = 0;
    bool rewound = false;
    while (done < frames) {
        int most = 0;
        for (auto& t : m_tracks) { // silent ones are read too: they keep their place in the song
            const int got = t->reader.Read(m_part.data(), frames - done);
            float* o = out + static_cast<size_t>(done) * 2;
            for (int i = 0; i < got; ++i) {
                if (t->gain != t->target) {
                    t->gain += t->step;
                    if (t->step >= 0 ? t->gain >= t->target : t->gain <= t->target)
                        t->gain = t->target;
                }
                o[i * 2] += m_part[static_cast<size_t>(i) * 2] * t->gain;
                o[i * 2 + 1] += m_part[static_cast<size_t>(i) * 2 + 1] * t->gain;
            }
            if (got < frames - done) // this one has ended: nothing to fade
                t->gain = t->target;
            most = std::max(most, got);
        }
        done += most;
        if (done < frames && !m_loop) { // over: the rest stays silent
            for (auto& t : m_tracks)
                t->gain = t->target = t->step = 0;
            return true;
        }
        if (done < frames) { // the longest one ended: all from the beginning, together
            if (rewound && most == 0)
                return false;
            Seek(0);
            rewound = true;
        }
    }
    return true;
}

double Length(const fs::path& file)
{
    double s = 0;
    std::thread([&] { // (its own thread: the caller's COM is its own business)
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        MFStartup(MF_VERSION, MFSTARTUP_LITE);
        {
            sb::Reader r;
            if (r.Open(file, 0))
                s = std::max(r.Seconds(), 0.001);
        }
        MFShutdown();
        CoUninitialize();
    }).join();
    return s;
}

Player::Player(std::function<void(const std::string&)> problem, bool loop) : m_problem(std::move(problem)), m_loop(loop)
{
    m_thread = std::thread([this] { Run(); });
}

Player::~Player()
{
    {
        std::lock_guard l(m_mutex);
        m_stop = true;
    }
    m_cv.notify_all();
    m_thread.join();
}

void Player::Load(std::vector<Stem> stems)
{
    {
        std::lock_guard l(m_mutex);
        m_stems = std::move(stems);
        m_loadNew = true;
    }
    m_cv.notify_all();
}

void Player::SetMix(std::map<std::string, float> gains, float fadeSec)
{
    {
        std::lock_guard l(m_mutex);
        if (gains == m_gains)
            return;
        m_gains = std::move(gains);
        m_fade = fadeSec;
        m_mixNew = true;
    }
    m_cv.notify_all();
}

void Player::Restart()
{
    {
        std::lock_guard l(m_mutex);
        m_restart = true;
        m_from = 0;
    }
    m_cv.notify_all();
}

void Player::Play(std::map<std::string, float> gains, double from, float fadeSec)
{
    {
        std::lock_guard l(m_mutex);
        m_gains = std::move(gains);
        m_fade = fadeSec;
        m_from = from;
        m_mixNew = m_restart = true;
    }
    m_cv.notify_all();
}

void Player::Run()
{
    using Clock = std::chrono::steady_clock;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_LITE);
    {
        Mixer mixer;
        mixer.SetLoop(m_loop);
        sb::Output out;
        sb::Limiter limiter;
        std::vector<float> buf;
        bool playable = false;
        std::wstring device; // the one it's playing on: it moves along when Windows' default does
        Clock::time_point looked{};
        auto defaultId = [](IMMDevice* d) {
            std::wstring id;
            LPWSTR p = nullptr;
            if (d && SUCCEEDED(d->GetId(&p)))
                id = p;
            CoTaskMemFree(p);
            return id;
        };
        auto waitFor = [&](int ms) { // (sooner when there's something new)
            std::unique_lock l(m_mutex);
            const auto news = [&] { return m_stop || m_loadNew || m_mixNew || m_restart; };
            if (ms < 0)
                m_cv.wait(l, news);
            else
                m_cv.wait_for(l, std::chrono::milliseconds(ms), news);
        };
        for (;;) {
            bool load, mix, restart;
            std::vector<Stem> stems;
            std::map<std::string, float> gains;
            float fade;
            double from;
            {
                std::lock_guard l(m_mutex);
                if (m_stop)
                    break;
                load = std::exchange(m_loadNew, false);
                mix = std::exchange(m_mixNew, false) || load;
                restart = std::exchange(m_restart, false);
                if (load)
                    stems = m_stems;
                gains = m_gains;
                fade = m_fade;
                from = m_from;
            }
            if (load) {
                out.Close(); // (the new song may have another rate)
                playable = mixer.Open(stems);
                if (!playable && !stems.empty() && m_problem)
                    m_problem("none of the stems could be opened");
            }
            if (restart && playable)
                mixer.Seek(from);
            if (mix && playable)
                mixer.SetMix(gains, fade);
            if (!playable || mixer.Silent()) {
                if (out.Ok()) { // let what's queued (the end of the fade) play out, then let go of the device
                    waitFor(300);
                    out.Close();
                }
                waitFor(-1);
                continue;
            }
            const auto now = Clock::now();
            if (!out.Ok() || now - looked > std::chrono::seconds(2)) {
                looked = now;
                const auto dev = sb::FindRender(nullptr);
                const std::wstring id = defaultId(dev.Get());
                if (!out.Ok() || id != device) {
                    device = id;
                    if (!out.Open(dev.Get(), mixer.Rate())) {
                        waitFor(1000); // no output right now: try again
                        continue;
                    }
                }
            }
            const int n = out.Room(static_cast<UINT32>(mixer.Rate() / 10));
            if (n < 0) { // the device went away
                out.Close();
                waitFor(100);
                continue;
            }
            if (n > 0) {
                buf.resize(static_cast<size_t>(n) * 2);
                if (!mixer.Mix(buf.data(), n)) {
                    playable = false;
                    if (m_problem)
                        m_problem("the stems couldn't be read");
                    continue;
                }
                limiter.Run(buf.data(), n, mixer.Rate());
                if (!out.Write(buf.data(), static_cast<UINT32>(n)))
                    out.Close();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
    }
    MFShutdown();
    CoUninitialize();
}

} // namespace stems
