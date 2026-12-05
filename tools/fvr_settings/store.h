// The add-on store: a list of free add-ons kept in the FragmentsVR repository (addons/store.json on GitHub).
// The panel lists them, and "Get" / "Update" downloads one into the add-ons folder after checking its SHA-256
// against the list. Nothing is downloaded until the user clicks, and only from the repository's own address.
#pragma once
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

struct StoreEntry {
    std::string file;        // "slashco.lua"
    std::string name, description, version, sha256;
};

class Store {
public:
    enum class State { Idle, Loading, Ready, Failed };

    struct Snapshot {
        State state = State::Idle;
        std::vector<StoreEntry> entries;
        std::string error;       // why the list could not be loaded
        std::string busyFile;    // being downloaded now ("" when none)
        std::string message;     // outcome of the last install / update
        bool messageBad = false;
    };

    void Refresh();                                              // background; Idle/Failed/Ready -> Loading -> Ready / Failed
    void Install(const StoreEntry& e, const std::filesystem::path& folder); // background; verifies, keeps the old copy as .bak
    Snapshot Get() const;
    void DebugSet(State s, std::vector<StoreEntry> entries, const std::string& message); // screenshots

    // The list's JSON -> entries (exposed for --test-store). Entries with an unsafe file name are dropped.
    static std::vector<StoreEntry> Parse(const std::string& json);
    static bool SafeFileName(const std::string& file);

private:
    mutable std::mutex m_mutex;
    Snapshot m_snap;
    bool m_busy = false;
};
