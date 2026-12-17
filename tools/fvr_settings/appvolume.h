#pragma once

// Turns another program down for a while (its slider in Windows' volume mixer), for add-ons:
// fvr.duck_app / fvr.restore_app. Windows remembers those sliders even after the program closes, so what
// each one was is written to a file before it's touched, and put back: when the time is up, when asked, when
// the panel closes, or, after a crash, as soon as the panel runs again and the program has sound. Moving the
// slider by hand meanwhile wins: it's left alone from then on.

#include <condition_variable>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>

class AppVolume
{
public:
    AppVolume(std::filesystem::path saveFile, std::function<void(const std::string&)> log);
    ~AppVolume(); // puts everything back

    // `exe` ("VRChat.exe", any case) at `volume` (0..1, of what it was) for `seconds`.
    void Duck(const std::string& exe, float volume, double seconds, float fadeSec);
    void Restore(const std::string& exe, float fadeSec);

private:
    struct Want
    {
        float volume = 1, fade = 0.3f;
        double until = 0; // steady clock seconds; 0 = put back
    };
    struct Saved // a mixer slider that was changed (by its session identifier)
    {
        std::string exe;
        float original = 1, last = 1;
        bool known = true;  // `last` is really what it was set to (not read from the file)
        bool taken = false; // the user moved it: hands off
    };
    void Run();
    void Load();
    void Save() const;

    std::filesystem::path m_file;
    std::function<void(const std::string&)> m_log;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::map<std::string, Want> m_want; // by lower-case exe
    bool m_stop = false, m_news = false;
    std::map<std::string, Saved> m_saved; // (worker thread)
    std::thread m_thread;
};
