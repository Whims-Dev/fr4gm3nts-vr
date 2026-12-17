#include "appvolume.h"

#include <windows.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <tlhelp32.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <sstream>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

double Steady()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string Lower(std::string s)
{
    for (char& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string Utf8(const wchar_t* w)
{
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n - 1 : 0), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

struct Session
{
    std::string id, exe;
    ComPtr<ISimpleAudioVolume> volume;
    float now = 1;
};

// The mixer sliders of these programs, on every output.
std::vector<Session> Sessions(const std::vector<std::string>& exes)
{
    std::vector<Session> out;
    std::map<DWORD, std::string> pids;
    if (HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0); snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W e{ sizeof(e) };
        for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e)) {
            const std::string name = Lower(Utf8(e.szExeFile));
            if (std::find(exes.begin(), exes.end(), name) != exes.end())
                pids[e.th32ProcessID] = name;
        }
        CloseHandle(snap);
    }
    if (pids.empty())
        return out;
    ComPtr<IMMDeviceEnumerator> en;
    ComPtr<IMMDeviceCollection> devices;
    UINT count = 0;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) ||
        FAILED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devices)) || FAILED(devices->GetCount(&count)))
        return out;
    for (UINT d = 0; d < count; ++d) {
        ComPtr<IMMDevice> dev;
        ComPtr<IAudioSessionManager2> manager;
        ComPtr<IAudioSessionEnumerator> list;
        int n = 0;
        if (FAILED(devices->Item(d, &dev)) ||
            FAILED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(manager.GetAddressOf()))) ||
            FAILED(manager->GetSessionEnumerator(&list)) || FAILED(list->GetCount(&n)))
            continue;
        for (int i = 0; i < n; ++i) {
            ComPtr<IAudioSessionControl> c;
            ComPtr<IAudioSessionControl2> c2;
            AudioSessionState state = AudioSessionStateExpired;
            DWORD pid = 0;
            if (FAILED(list->GetSession(i, &c)) || FAILED(c.As(&c2)) || FAILED(c2->GetProcessId(&pid)) || !pids.count(pid) ||
                FAILED(c->GetState(&state)) || state == AudioSessionStateExpired)
                continue;
            Session s;
            s.exe = pids[pid];
            LPWSTR id = nullptr;
            if (FAILED(c2->GetSessionIdentifier(&id)) || !id)
                continue;
            s.id = Utf8(id);
            CoTaskMemFree(id);
            if (SUCCEEDED(c.As(&s.volume)) && SUCCEEDED(s.volume->GetMasterVolume(&s.now)))
                out.push_back(std::move(s));
        }
    }
    return out;
}

} // namespace

AppVolume::AppVolume(std::filesystem::path saveFile, std::function<void(const std::string&)> log)
    : m_file(std::move(saveFile)), m_log(std::move(log))
{
    Load();
    m_thread = std::thread([this] { Run(); });
}

AppVolume::~AppVolume()
{
    {
        std::lock_guard l(m_mutex);
        m_stop = true;
    }
    m_cv.notify_all();
    m_thread.join();
}

void AppVolume::Duck(const std::string& exe, float volume, double seconds, float fadeSec)
{
    {
        std::lock_guard l(m_mutex);
        m_want[Lower(exe)] = { std::clamp(volume, 0.0f, 1.0f), std::clamp(fadeSec, 0.0f, 5.0f), Steady() + seconds };
        m_news = true;
    }
    m_cv.notify_all();
}

void AppVolume::Restore(const std::string& exe, float fadeSec)
{
    {
        std::lock_guard l(m_mutex);
        const auto it = m_want.find(Lower(exe));
        if (it == m_want.end())
            return;
        it->second.until = 0;
        it->second.fade = std::clamp(fadeSec, 0.0f, 5.0f);
        m_news = true;
    }
    m_cv.notify_all();
}

// One line per changed slider: exe, what it was, the session's identifier (tabs between).
void AppVolume::Load()
{
    std::ifstream in(m_file, std::ios::binary);
    for (std::string line; std::getline(in, line);) {
        const size_t a = line.find('\t'), b = a == std::string::npos ? a : line.find('\t', a + 1);
        if (b == std::string::npos)
            continue;
        Saved s;
        s.exe = line.substr(0, a);
        s.original = std::clamp(static_cast<float>(std::atof(line.substr(a + 1, b - a - 1).c_str())), 0.0f, 1.0f);
        s.known = false;
        m_saved[line.substr(b + 1)] = s;
    }
}

void AppVolume::Save() const
{
    std::error_code ec;
    if (m_saved.empty()) {
        std::filesystem::remove(m_file, ec);
        return;
    }
    std::ofstream out(m_file, std::ios::binary | std::ios::trunc);
    for (const auto& [id, s] : m_saved)
        out << s.exe << '\t' << s.original << '\t' << id << '\n';
}

void AppVolume::Run()
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    for (;;) {
        std::map<std::string, Want> want;
        bool stop;
        {
            std::lock_guard l(m_mutex);
            stop = m_stop;
            m_news = false;
            const double now = Steady();
            for (auto& [exe, w] : m_want) {
                if (w.until > 0 && now >= w.until)
                    w = { 1.0f, 0.4f, 0 };
                want[exe] = w;
            }
            for (auto it = m_want.begin(); it != m_want.end();) // (being put back: this round does it)
                it = it->second.until == 0 ? m_want.erase(it) : std::next(it);
        }
        std::vector<std::string> exes;
        for (const auto& [exe, w] : want)
            exes.push_back(exe);
        for (const auto& [id, s] : m_saved)
            exes.push_back(s.exe);

        struct Move
        {
            Session* session;
            float from, to;
        };
        std::vector<Move> moves;
        std::vector<std::string> back; // put back by this round's moves
        bool changed = false;
        float fade = 0;
        std::vector<Session> sessions = exes.empty() ? std::vector<Session>() : Sessions(exes);
        for (Session& s : sessions) {
            const auto w = want.find(s.exe);
            const bool down = !stop && w != want.end() && w->second.until > 0;
            auto saved = m_saved.find(s.id);
            if (saved != m_saved.end() && saved->second.known && std::fabs(s.now - saved->second.last) > 0.02f)
                saved->second.taken = true; // moved by hand
            if (down) {
                if (saved == m_saved.end()) {
                    saved = m_saved.emplace(s.id, Saved{ s.exe, s.now, s.now, true, false }).first;
                    changed = true;
                }
                Saved& v = saved->second;
                const float to = v.original * w->second.volume;
                if (!v.taken && std::fabs(s.now - to) > 0.005f) {
                    moves.push_back({ &s, s.now, to });
                    fade = std::max(fade, w->second.fade);
                }
                v.last = v.taken ? s.now : to;
                v.known = true;
            } else if (saved != m_saved.end()) {
                if (!saved->second.taken) {
                    moves.push_back({ &s, s.now, saved->second.original });
                    fade = std::max(fade, stop ? 0.0f : w != want.end() ? w->second.fade : 0.4f);
                }
                back.push_back(s.id);
            }
        }
        if (changed)
            Save(); // before anything is touched
        if (!moves.empty()) {
            const double start = Steady();
            for (;;) {
                const float t = fade <= 0 ? 1.0f : std::min(1.0f, static_cast<float>((Steady() - start) / fade));
                for (Move& m : moves)
                    m.session->volume->SetMasterVolume(m.from + (m.to - m.from) * t, nullptr);
                if (t >= 1)
                    break;
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
            }
            if (m_log)
                for (const Move& m : moves) {
                    char line[160];
                    std::snprintf(line, sizeof(line), "app volume: %s %.0f%% -> %.0f%%", m.session->exe.c_str(), m.from * 100, m.to * 100);
                    m_log(line);
                }
        }
        for (const std::string& id : back)
            m_saved.erase(id);
        if (!back.empty())
            Save();
        if (stop)
            break; // (a program that's closed now: the file keeps its slider for next time)

        double wait = m_saved.empty() ? -1 : 5; // closed while turned down: look for it now and then
        for (const auto& [exe, w] : want)
            if (w.until > 0)
                wait = std::clamp(w.until - Steady(), 0.001, wait > 0 ? std::min(wait, 1.0) : 1.0);
        std::unique_lock l(m_mutex);
        const auto news = [&] { return m_stop || m_news; };
        if (wait < 0)
            m_cv.wait(l, news);
        else
            m_cv.wait_for(l, std::chrono::duration<double>(wait), news);
    }
    CoUninitialize();
}
