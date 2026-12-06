// Looks for a newer FragmentsVR release on GitHub, downloads its installer, checks the SHA-256 published
// beside it and starts it. Nothing is installed without the user's click; the installer's own wizard does it.
#pragma once
#include <atomic>
#include <mutex>
#include <string>

class Updater {
public:
    enum class State { Idle, Checking, UpToDate, Available, Downloading, Ready, Failed };

    struct Snapshot {
        State state = State::Idle;
        std::string latest;   // "0.2.0-beta"
        std::string notes;    // the release's description
        std::string pageUrl;  // the release page
        std::string error;
        float progress = 0;   // 0..1 while downloading
        // The last one-click update, read once at start (update_result.txt, written by the installer).
        bool resultShown = false, resultOk = false;
        std::string resultText; // the version installed, or why it failed
    };

    Updater();
    ~Updater();
    void Init();                    // loads the setting; starts the first automatic check a little later
    void Tick();                    // call every frame: starts the daily automatic check
    void CheckNow();                // background; state goes Checking, then UpToDate / Available / Failed
    void Download();                // Available -> Downloading -> Ready (or Failed); verifies the checksum
    bool LaunchInstaller();         // Ready: starts the downloaded installer's wizard
    // Ready: the one-click update. The installer (its own process, it outlives SteamVR) closes
    // the game (if any) and SteamVR normally, installs, and starts SteamVR again.
    bool LaunchUpdate(unsigned long gamePid);
    void DismissResult();
    void DebugResult(bool ok, const std::string& text); // screenshots
    Snapshot Get() const;
    bool AutoCheck() const { return m_auto; }
    void SetAutoCheck(bool on);
    static const char* Version();
    void DebugSet(State s, const std::string& latest, const std::string& notes, float progress, const std::string& error); // screenshots

    // Exposed for the self-test (--test-updater): "0.2.0-beta" > "0.1.0-beta", "0.1.0" > "0.1.0-beta".
    static bool IsNewer(const std::string& candidate, const std::string& current);

private:
    void CheckThread();
    void DownloadThread();
    void Set(State s, const std::string& error = {});

    mutable std::mutex m_mutex;
    Snapshot m_snap;
    std::string m_exeUrl, m_shaUrl, m_exeName, m_installerPath;
    std::atomic<bool> m_busy{ false };
    std::atomic<bool> m_auto{ true };
    double m_nextAuto = -1;
    unsigned long long m_start = 0;
};
