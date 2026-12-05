#include "store.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <fstream>
#include <thread>

#include "addons.h"
#include "netutil.h"

namespace fs = std::filesystem;
using namespace net;

namespace {

const char* kBase = "https://raw.githubusercontent.com/Whims-Dev/fr4gm3nts-vr/main/addons";

// Testing: FVR_STORE_URL=http://localhost:8000 reads <that>/store.json and <that>/<file> instead.
std::string BaseUrl()
{
    char buf[1024]{};
    DWORD n = GetEnvironmentVariableA("FVR_STORE_URL", buf, sizeof buf);
    std::string u = n > 0 && n < sizeof buf ? std::string(buf, n) : std::string(kBase);
    while (!u.empty() && u.back() == '/')
        u.pop_back();
    return u;
}

} // namespace

bool Store::SafeFileName(const std::string& f)
{
    if (f.size() < 5 || f.size() > 64 || f.substr(f.size() - 4) != ".lua")
        return false;
    for (char c : f.substr(0, f.size() - 4))
        if (!(isalnum((unsigned char)c) || c == '_' || c == '-'))
            return false;
    return true;
}

std::vector<StoreEntry> Store::Parse(const std::string& json)
{
    std::vector<StoreEntry> out;
    size_t p = json.find('[');
    while (p != std::string::npos) {
        const size_t open = json.find('{', p);
        if (open == std::string::npos)
            break;
        // Walk to this object's closing brace, skipping braces inside strings.
        size_t q = open + 1;
        bool inStr = false;
        for (; q < json.size(); ++q) {
            if (inStr) {
                if (json[q] == '\\')
                    ++q;
                else if (json[q] == '"')
                    inStr = false;
            } else if (json[q] == '"') {
                inStr = true;
            } else if (json[q] == '}') {
                break;
            }
        }
        if (q >= json.size())
            break;
        const std::string obj = json.substr(open, q - open + 1);
        StoreEntry e;
        e.file = JsonString(obj, "file");
        e.name = JsonString(obj, "name");
        e.description = JsonString(obj, "description");
        e.version = JsonString(obj, "version");
        e.sha256 = JsonString(obj, "sha256");
        std::transform(e.sha256.begin(), e.sha256.end(), e.sha256.begin(), [](unsigned char c) { return (char)tolower(c); });
        if (SafeFileName(e.file) && e.sha256.size() == 64 && !e.name.empty())
            out.push_back(std::move(e));
        p = q;
    }
    return out;
}

Store::Snapshot Store::Get() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snap;
}

void Store::DebugSet(State s, std::vector<StoreEntry> entries, const std::string& message)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_snap.state = s;
    m_snap.entries = std::move(entries);
    m_snap.message = message;
}

void Store::Refresh()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snap.state == State::Loading)
            return;
        m_snap.state = State::Loading;
        m_snap.error.clear();
    }
    std::thread([this] {
        std::string body, err;
        const bool ok = HttpGet(BaseUrl() + "/store.json", [&](const char* d, size_t n, uint64_t) {
            body.append(d, n);
            return body.size() < (1u << 20);
        }, err);
        std::vector<StoreEntry> entries = ok ? Parse(body) : std::vector<StoreEntry>();
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!ok) {
            m_snap.state = State::Failed;
            m_snap.error = err;
        } else if (entries.empty()) {
            m_snap.state = State::Failed;
            m_snap.error = "The add-on list was empty or unreadable";
        } else {
            m_snap.state = State::Ready;
            m_snap.entries = std::move(entries);
        }
    }).detach();
}

void Store::Install(const StoreEntry& e, const fs::path& folder)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_snap.busyFile.empty())
            return;
        m_snap.busyFile = e.file;
        m_snap.message.clear();
        m_snap.messageBad = false;
    }
    std::thread([this, e, folder] {
        std::string msg;
        bool bad = true;
        std::error_code ec;
        const fs::path dest = folder / e.file, part = folder / (e.file + ".part"), bak = folder / (e.file + ".bak");
        std::string err;
        if (!SafeFileName(e.file)) {
            msg = "Not a valid add-on file name";
        } else {
            std::ofstream out(part, std::ios::binary | std::ios::trunc);
            bool ok = (bool)out;
            if (ok)
                ok = HttpGet(BaseUrl() + "/" + e.file, [&](const char* d, size_t n, uint64_t) {
                    out.write(d, (std::streamsize)n);
                    return (bool)out;
                }, err);
            out.close();
            std::string hex;
            if (!ok) {
                msg = "Could not download " + e.name + ": " + (err.empty() ? "could not write the file" : err);
            } else if (!Sha256File(part, hex) || hex != e.sha256) {
                msg = e.name + " did not match its checksum, so it was thrown away";
            } else {
                const bool had = fs::exists(dest, ec);
                std::string oldHash;
                if (had && Sha256File(dest, oldHash) && oldHash == e.sha256) {
                    msg = e.name + " is already up to date";
                    bad = false;
                } else {
                    if (had) {
                        fs::remove(bak, ec);
                        fs::rename(dest, bak, ec); // your edits (if any) stay recoverable
                    }
                    fs::rename(part, dest, ec);
                    if (ec) {
                        msg = "Could not put " + e.name + " in the add-ons folder: " + ec.message();
                    } else {
                        addons::RecordInstalledHash(folder, e.file, e.sha256);
                        msg = had ? ("Updated " + e.name + ". Your old copy is kept as " + e.file + ".bak")
                                  : ("Added " + e.name);
                        bad = false;
                    }
                }
            }
        }
        fs::remove(part, ec);
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snap.busyFile.clear();
        m_snap.message = msg;
        m_snap.messageBad = bad;
    }).detach();
}
