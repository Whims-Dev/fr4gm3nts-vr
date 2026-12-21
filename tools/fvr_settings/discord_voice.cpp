// See discord_voice.h.

#include "discord_voice.h"

#include "netutil.h"

#include <windows.h>
#include <dpapi.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

#pragma comment(lib, "crypt32.lib")

namespace panel {
void Log(const char* fmt, ...); // common.cpp (never given names)
}

namespace discord {

#if FVR_DISCORD
namespace {

using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValueType;

constexpr const char* kEntropy = "FragmentsVR discord";

std::filesystem::path StorePath()
{
    wchar_t local[MAX_PATH]{};
    GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    return std::filesystem::path(local) / L"FragmentsVR" / L"discord.dat";
}

// The stored settings ("key=value" lines), decrypted. Empty when there's no file or it won't decrypt.
std::map<std::string, std::string> LoadStore()
{
    std::map<std::string, std::string> out;
    std::ifstream in(StorePath(), std::ios::binary);
    const std::string blob((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (blob.empty())
        return out;
    DATA_BLOB src{ static_cast<DWORD>(blob.size()), reinterpret_cast<BYTE*>(const_cast<char*>(blob.data())) }, dst{};
    DATA_BLOB ent{ static_cast<DWORD>(std::strlen(kEntropy)), reinterpret_cast<BYTE*>(const_cast<char*>(kEntropy)) };
    if (!CryptUnprotectData(&src, nullptr, &ent, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &dst))
        return out;
    std::istringstream text(std::string(reinterpret_cast<char*>(dst.pbData), dst.cbData));
    SecureZeroMemory(dst.pbData, dst.cbData);
    LocalFree(dst.pbData);
    for (std::string line; std::getline(text, line);) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        const size_t eq = line.find('=');
        if (eq != std::string::npos)
            out[line.substr(0, eq)] = line.substr(eq + 1);
    }
    return out;
}

bool SaveStore(const std::map<std::string, std::string>& values)
{
    std::string text;
    for (const auto& [k, v] : values)
        text += k + "=" + v + "\n";
    DATA_BLOB src{ static_cast<DWORD>(text.size()), reinterpret_cast<BYTE*>(text.data()) }, dst{};
    DATA_BLOB ent{ static_cast<DWORD>(std::strlen(kEntropy)), reinterpret_cast<BYTE*>(const_cast<char*>(kEntropy)) };
    const bool ok = CryptProtectData(&src, L"FragmentsVR Discord", &ent, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &dst) != FALSE;
    SecureZeroMemory(text.data(), text.size());
    if (!ok)
        return false;
    std::error_code ec;
    std::filesystem::create_directories(StorePath().parent_path(), ec);
    const std::filesystem::path tmp = StorePath().wstring() + L".new";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(dst.pbData), dst.cbData);
    }
    LocalFree(dst.pbData);
    std::filesystem::rename(tmp, StorePath(), ec);
    return !ec;
}

std::string Utf8(const winrt::hstring& s)
{
    return winrt::to_string(s);
}

std::string Str(const JsonObject& o, const wchar_t* key)
{
    if (!o || !o.HasKey(key))
        return {};
    const auto v = o.GetNamedValue(key);
    if (v.ValueType() == JsonValueType::String)
        return Utf8(v.GetString());
    if (v.ValueType() == JsonValueType::Number)
        return std::to_string(static_cast<long long>(v.GetNumber()));
    return {};
}

bool Bool(const JsonObject& o, const wchar_t* key)
{
    return o && o.HasKey(key) && o.GetNamedValue(key).ValueType() == JsonValueType::Boolean && o.GetNamedBoolean(key);
}

JsonObject Obj(const JsonObject& o, const wchar_t* key)
{
    if (o && o.HasKey(key) && o.GetNamedValue(key).ValueType() == JsonValueType::Object)
        return o.GetNamedObject(key);
    return nullptr;
}

std::string Quote(const std::string& s)
{
    std::string out = "\"";
    for (const char c : s) {
        if (c == '"' || c == '\\')
            out += '\\', out += c;
        else if (static_cast<unsigned char>(c) < 0x20)
            out += ' ';
        else
            out += c;
    }
    return out + "\"";
}

// One member from a voice state object ({ nick, mute, voice_state { mute, deaf, self_mute, self_deaf }, user { ... } }).
Member FromVoiceState(const JsonObject& vs)
{
    Member m;
    const JsonObject user = Obj(vs, L"user"), state = Obj(vs, L"voice_state");
    m.id = Str(user, L"id");
    m.name = Str(vs, L"nick");
    if (m.name.empty())
        m.name = Str(user, L"global_name");
    if (m.name.empty())
        m.name = Str(user, L"username");
    const std::string avatar = Str(user, L"avatar");
    if (!avatar.empty())
        m.avatarUrl = "https://cdn.discordapp.com/avatars/" + m.id + "/" + avatar + ".png?size=64";
    else if (!m.id.empty())
        m.avatarUrl = "https://cdn.discordapp.com/embed/avatars/" + std::to_string((std::stoull(m.id) >> 22) % 6) + ".png";
    m.muted = Bool(state, L"mute") || Bool(state, L"self_mute") || Bool(state, L"suppress") || Bool(vs, L"mute");
    m.deafened = Bool(state, L"deaf") || Bool(state, L"self_deaf");
    m.volume = static_cast<float>(vs && vs.HasKey(L"volume") ? vs.GetNamedNumber(L"volume", 100) : 100);
    m.serverMuted = Bool(state, L"mute") || Bool(state, L"suppress");
    m.serverDeafened = Bool(state, L"deaf");
    return m;
}

// The pipe: frames are [opcode u32][length u32][JSON].
class Pipe
{
public:
    ~Pipe() { Close(); }
    bool Open()
    {
        for (int i = 0; i < 10; ++i) {
            const std::wstring name = L"\\\\.\\pipe\\discord-ipc-" + std::to_wstring(i);
            m_h = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            if (m_h != INVALID_HANDLE_VALUE)
                return true;
        }
        return false;
    }
    void Close()
    {
        if (m_h != INVALID_HANDLE_VALUE)
            CloseHandle(m_h);
        m_h = INVALID_HANDLE_VALUE;
    }
    bool Send(uint32_t op, const std::string& json)
    {
        std::string frame(8 + json.size(), '\0');
        const uint32_t len = static_cast<uint32_t>(json.size());
        std::memcpy(frame.data(), &op, 4);
        std::memcpy(frame.data() + 4, &len, 4);
        std::memcpy(frame.data() + 8, json.data(), json.size());
        DWORD wrote = 0;
        return WriteFile(m_h, frame.data(), static_cast<DWORD>(frame.size()), &wrote, nullptr) && wrote == frame.size();
    }
    // A frame if one is there within `waitMs`: 1 got one, 0 none yet, -1 the pipe is gone.
    int Receive(uint32_t& op, std::string& json, int waitMs)
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(waitMs);
        for (;;) {
            DWORD avail = 0;
            if (!PeekNamedPipe(m_h, nullptr, 0, nullptr, &avail, nullptr))
                return -1;
            if (avail >= 8)
                break;
            if (std::chrono::steady_clock::now() >= until)
                return 0;
            Sleep(20);
        }
        uint32_t head[2]{};
        if (!ReadAll(head, 8))
            return -1;
        op = head[0];
        if (head[1] > 8u * 1024 * 1024)
            return -1;
        json.resize(head[1]);
        return head[1] == 0 || ReadAll(json.data(), head[1]) ? 1 : -1;
    }

private:
    bool ReadAll(void* to, uint32_t n)
    {
        char* p = static_cast<char*>(to);
        while (n > 0) {
            DWORD got = 0;
            if (!ReadFile(m_h, p, n, &got, nullptr) || got == 0)
                return false;
            p += got;
            n -= got;
        }
        return true;
    }
    HANDLE m_h = INVALID_HANDLE_VALUE;
};

int64_t NowSeconds()
{
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// Swaps an authorization code (or a refresh token) for tokens, saved in `store`. "" when it worked, else why not.
std::string GetTokens(std::map<std::string, std::string>& store, const std::string& grant, const std::string& value, bool withRedirect)
{
    std::string body = "client_id=" + net::FormEncode(store["client_id"]) + "&client_secret=" + net::FormEncode(store["client_secret"]) +
                       "&grant_type=" + grant + (grant == "refresh_token" ? "&refresh_token=" : "&code=") + net::FormEncode(value);
    if (withRedirect)
        body += "&redirect_uri=" + net::FormEncode("http://127.0.0.1");
    std::string answer, error;
    int status = 0;
    const bool ok = net::HttpPostForm("https://discord.com/api/oauth2/token", body, answer, status, error);
    SecureZeroMemory(body.data(), body.size());
    if (!ok)
        return error;
    JsonObject o{ nullptr };
    if (!JsonObject::TryParse(winrt::to_hstring(answer), o))
        o = nullptr;
    const std::string access = Str(o, L"access_token");
    if (status != 200 || access.empty()) {
        const std::string why = Str(o, L"error") + (Str(o, L"error_description").empty() ? "" : ": " + Str(o, L"error_description"));
        return "Discord answered " + std::to_string(status) + (why.empty() ? "" : " (" + why + ")");
    }
    store["access_token"] = access;
    const std::string refresh = Str(o, L"refresh_token");
    if (!refresh.empty())
        store["refresh_token"] = refresh;
    const double expires = o.HasKey(L"expires_in") ? o.GetNamedNumber(L"expires_in", 0) : 0;
    store["expires_at"] = std::to_string(NowSeconds() + static_cast<int64_t>(expires > 0 ? expires : 3600));
    SaveStore(store);
    return {};
}

} // namespace
#endif

void Client::Start()
{
#if FVR_DISCORD
    if (m_thread.joinable())
        return;
    panel::Log("discord: starting (FVR_DISCORD_BUILD)"); // (make_installer.ps1 looks for this: no release with it)
    m_run = true;
    m_thread = std::thread([this] { Run(); });
#endif
}

void Client::Stop()
{
    m_run = false;
    if (m_thread.joinable())
        m_thread.join();
}

Voice Client::Get() const
{
    std::lock_guard l(m_mutex);
    return m_voice;
}

void Client::PressMute()
{
    std::lock_guard l(m_mutex);
    const bool on = !(m_voice.selfMute || m_voice.selfDeaf);
    if (m_voice.selfDeaf) // (one at a time: Discord's own undeafen may change the mute as well)
        m_commands.emplace_back("SET_VOICE_SETTINGS", "{\"deaf\":false}");
    m_commands.emplace_back("SET_VOICE_SETTINGS", std::string("{\"mute\":") + (on ? "true" : "false") + "}");
    m_voice.selfMute = on;
    m_voice.selfDeaf = false;
    ++m_version;
}

void Client::PressDeaf()
{
    std::lock_guard l(m_mutex);
    m_voice.selfDeaf = !m_voice.selfDeaf;
    m_commands.emplace_back("SET_VOICE_SETTINGS", std::string("{\"deaf\":") + (m_voice.selfDeaf ? "true" : "false") + "}");
    ++m_version;
}

void Client::SetVolume(const std::string& id, float volume)
{
    if (id.empty() || id.find_first_not_of("0123456789") != std::string::npos)
        return;
    std::lock_guard l(m_mutex);
    for (Member& m : m_voice.members)
        if (m.id == id)
            m.volume = std::clamp(volume, 0.0f, 200.0f);
    const std::string args = "{\"user_id\":\"" + id + "\",\"volume\":" + std::to_string(static_cast<int>(std::clamp(volume, 0.0f, 200.0f) + 0.5f)) + "}";
    if (!m_commands.empty() && m_commands.back().first == "SET_USER_VOICE_SETTINGS" && m_commands.back().second.find("\"" + id + "\"") != std::string::npos)
        m_commands.back().second = args; // (dragging: only the newest)
    else
        m_commands.emplace_back("SET_USER_VOICE_SETTINGS", args);
    ++m_version;
}

void Client::Leave()
{
    std::lock_guard l(m_mutex);
    m_commands.emplace_back("SELECT_VOICE_CHANNEL", "{\"channel_id\":null}");
}

void Client::AuthorizeAgain()
{
    m_authorizeAgain = true;
}

void Client::Set(Voice::Kind kind, const std::string& text)
{
    std::lock_guard l(m_mutex);
    if (m_voice.kind == kind && m_voice.text == text)
        return;
    if (m_voice.kind != kind)
        panel::Log("discord: %s", text.c_str());
    m_voice.kind = kind;
    m_voice.text = text;
    if (kind != Voice::InCall) {
        m_voice.channel.clear();
        m_voice.members.clear();
    }
    ++m_version;
}

#if FVR_DISCORD
void Client::Run()
{
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    bool denied = false; // the user said no in Discord: don't ask again until they press Connect
    auto wait = [this](int ms) {
        for (int i = 0; i < ms / 100 && m_run; ++i)
            Sleep(100);
    };
    while (m_run) {
        std::map<std::string, std::string> store = LoadStore();
        if (store["client_id"].empty() || store["client_secret"].empty()) {
            Set(Voice::NoApp, "No Discord app set up");
            wait(30000);
            continue;
        }
        Pipe pipe;
        if (!pipe.Open()) {
            Set(Voice::NotRunning, "Discord isn't running");
            wait(5000);
            continue;
        }
        Set(Voice::Connecting, "Connecting to Discord");
        int nonce = 0;
        auto send = [&](const std::string& cmd, const std::string& args, const std::string& evt = {}) {
            return pipe.Send(1, "{\"cmd\":\"" + cmd + "\",\"args\":" + args + (evt.empty() ? "" : ",\"evt\":\"" + evt + "\"") +
                                    ",\"nonce\":\"" + std::to_string(++nonce) + "\"}");
        };
        // Waits for the answer to `cmd` (handling pings meanwhile). Null when the pipe went or it took too long.
        auto await = [&](const wchar_t* cmd, int ms) -> JsonObject {
            const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
            while (m_run && std::chrono::steady_clock::now() < until) {
                uint32_t op = 0;
                std::string json;
                const int r = pipe.Receive(op, json, 200);
                if (r < 0)
                    return nullptr;
                if (r == 0)
                    continue;
                if (op == 3) {
                    pipe.Send(4, json);
                    continue;
                }
                if (op == 2)
                    return nullptr;
                JsonObject o{ nullptr };
                if (!JsonObject::TryParse(winrt::to_hstring(json), o))
                    continue;
                if (o.HasKey(L"cmd") && o.GetNamedString(L"cmd", L"") == cmd)
                    return o;
            }
            return nullptr;
        };
        pipe.Send(0, "{\"v\":1,\"client_id\":" + Quote(store["client_id"]) + "}");
        const JsonObject ready = await(L"DISPATCH", 10000); // READY: says which account Discord is signed in to
        if (!ready) {
            Set(Voice::Failed, "Discord didn't answer");
            wait(5000);
            continue;
        }
        // Sign-ins are kept per Discord account ("<id>.access_token" ...), so switching accounts in Discord doesn't
        // ask again for one that's been connected, and never asks by itself for one that hasn't (2026-12-12: the
        // Authorize window kept popping up on the user's alt account, again and again). The plain keys are the
        // last one used; "account" says whose they are (none: from before this, the user's own).
        const std::string account = Str(Obj(Obj(ready, L"data"), L"user"), L"id");
        static const char* const kTokenKeys[] = { "access_token", "refresh_token", "expires_at" };
        if (!account.empty() && store.count(account + ".access_token")) {
            for (const char* k : kTokenKeys)
                store[k] = store[account + "." + k];
        } else if (!account.empty() && !store["account"].empty() && store["account"] != account) {
            for (const char* k : kTokenKeys) // someone else's: not tried for this account (kept in their own keys)
                store.erase(k);
        }
        auto keep = [&](const std::string& who) { // the plain keys belong to `who` now
            if (who.empty())
                return;
            store["account"] = who;
            for (const char* k : kTokenKeys)
                if (store.count(k))
                    store[who + "." + k] = store[k];
            SaveStore(store);
        };
        // Signing in: the saved token, else a refresh, else ask (Authorize in Discord).
        std::string myId;
        auto authenticate = [&]() -> bool {
            if (store["access_token"].empty())
                return false;
            send("AUTHENTICATE", "{\"access_token\":" + Quote(store["access_token"]) + "}");
            const JsonObject r = await(L"AUTHENTICATE", 15000);
            if (!r || Str(r, L"evt") == "ERROR")
                return false;
            myId = Str(Obj(Obj(r, L"data"), L"user"), L"id");
            return true;
        };
        bool in = false;
        const bool fresh = !store["access_token"].empty() && std::atoll(store["expires_at"].c_str()) > NowSeconds() + 60;
        if (fresh)
            in = authenticate();
        if (!in && !store["refresh_token"].empty() && (store["account"].empty() || store["account"] == account || account.empty())) {
            const std::string why = GetTokens(store, "refresh_token", store["refresh_token"], false);
            if (why.empty())
                in = authenticate();
            else
                panel::Log("discord: couldn't refresh the sign-in: %s", why.c_str());
        }
        // Asking (Discord's Authorize window) only after Connect is pressed: never by itself, which repeated on
        // every reconnect for an account without a sign-in.
        if (!in && !m_authorizeAgain) {
            Set(Voice::Denied, "Not connected for this Discord account");
            wait(3000);
            continue;
        }
        if (!in) {
            m_authorizeAgain = false;
            Set(Voice::Authorizing, "Click Authorize in Discord");
            send("AUTHORIZE", "{\"client_id\":" + Quote(store["client_id"]) +
                                  ",\"scopes\":[\"rpc\",\"rpc.voice.read\",\"rpc.voice.write\",\"identify\"]}");
            const JsonObject r = await(L"AUTHORIZE", 5 * 60 * 1000);
            const std::string code = Str(Obj(r, L"data"), L"code");
            if (code.empty()) {
                const std::string why = r ? Str(Obj(r, L"data"), L"message") : "no answer";
                panel::Log("discord: not authorized (%s)", why.c_str());
                denied = r != nullptr;
                Set(Voice::Denied, "Not authorized in Discord");
                wait(3000);
                continue;
            }
            std::string why = GetTokens(store, "authorization_code", code, false);
            if (!why.empty()) {
                panel::Log("discord: token exchange: %s; trying with the redirect", why.c_str());
                why = GetTokens(store, "authorization_code", code, true);
            }
            if (!why.empty()) {
                panel::Log("discord: token exchange failed: %s", why.c_str());
                Set(Voice::Failed, "Discord sign-in failed");
                wait(30000);
                continue;
            }
            in = authenticate();
        }
        if (!in) {
            if (denied) {
                Set(Voice::Denied, "Not authorized in Discord");
            } else {
                Set(Voice::Failed, "Discord sign-in failed");
                panel::Log("discord: signing in with the token failed");
            }
            wait(denied ? 3000 : 30000);
            continue;
        }
        denied = false;
        keep(myId.empty() ? account : myId);
        panel::Log("discord: signed in");

        // Following the voice channel.
        std::string channelId;
        auto channelArgs = [&] { return "{\"channel_id\":" + Quote(channelId) + "}"; };
        auto subscribeChannel = [&](bool on) {
            for (const char* evt : { "VOICE_STATE_CREATE", "VOICE_STATE_UPDATE", "VOICE_STATE_DELETE", "SPEAKING_START", "SPEAKING_STOP" })
                send(on ? "SUBSCRIBE" : "UNSUBSCRIBE", channelArgs(), evt);
        };
        send("SUBSCRIBE", "{}", "VOICE_CHANNEL_SELECT");
        send("SUBSCRIBE", "{}", "VOICE_SETTINGS_UPDATE");
        send("GET_VOICE_SETTINGS", "{}");
        send("GET_SELECTED_VOICE_CHANNEL", "{}");
        size_t lastCount = static_cast<size_t>(-1);
        int lastOwn = -1; // your mute / deafen, as last logged
        while (m_run) {
            {
                std::deque<std::pair<std::string, std::string>> out;
                {
                    std::lock_guard l(m_mutex);
                    out.swap(m_commands);
                }
                for (const auto& [command, args] : out)
                    send(command.c_str(), args);
            }
            uint32_t op = 0;
            std::string json;
            const int r = pipe.Receive(op, json, 100);
            if (r < 0 || op == 2)
                break;
            if (r == 0)
                continue;
            if (op == 3) {
                pipe.Send(4, json);
                continue;
            }
            JsonObject o{ nullptr };
            if (!JsonObject::TryParse(winrt::to_hstring(json), o))
                continue;
            const std::string cmd = Str(o, L"cmd"), evt = Str(o, L"evt");
            const JsonObject data = Obj(o, L"data");
            if (evt == "ERROR") {
                panel::Log("discord: %s failed (%s)", cmd.c_str(), Str(data, L"message").c_str());
                if (cmd == "SET_VOICE_SETTINGS")
                    send("GET_VOICE_SETTINGS", "{}"); // (a button showed it as done already)
                continue;
            }
            bool changed = false, askOwn = false;
            std::unique_lock l(m_mutex);
            if (cmd == "GET_SELECTED_VOICE_CHANNEL") {
                const std::string id = Str(data, L"id");
                if (id != channelId) {
                    l.unlock();
                    if (!channelId.empty())
                        subscribeChannel(false);
                    channelId = id;
                    if (!channelId.empty())
                        subscribeChannel(true);
                    l.lock();
                }
                m_voice.members.clear();
                m_voice.serverMute = m_voice.serverDeaf = false;
                askOwn = true;
                if (data && data.HasKey(L"voice_states"))
                    for (const auto& v : data.GetNamedArray(L"voice_states")) {
                        if (v.ValueType() != JsonValueType::Object)
                            continue;
                        Member m = FromVoiceState(v.GetObject());
                        m.me = m.id == myId;
                        if (m.me)
                            m_voice.serverMute = m.serverMuted, m_voice.serverDeaf = m.serverDeafened;
                        m_voice.members.push_back(std::move(m));
                    }
                m_voice.channel = Str(data, L"name");
                m_voice.kind = channelId.empty() ? Voice::NotInCall : Voice::InCall;
                m_voice.text = channelId.empty() ? "Not in a voice channel" : "In a voice channel";
                changed = true;
            } else if (evt == "VOICE_CHANNEL_SELECT") {
                l.unlock();
                send("GET_SELECTED_VOICE_CHANNEL", "{}");
                continue;
            } else if (evt == "VOICE_STATE_CREATE" || evt == "VOICE_STATE_UPDATE") {
                Member m = FromVoiceState(data);
                m.me = m.id == myId;
                if (m.me) { // (and your own settings again: they don't always come by themselves)
                    m_voice.serverMute = m.serverMuted, m_voice.serverDeaf = m.serverDeafened;
                    askOwn = true;
                }
                auto it = std::find_if(m_voice.members.begin(), m_voice.members.end(), [&](const Member& x) { return x.id == m.id; });
                if (it == m_voice.members.end()) {
                    m_voice.members.push_back(std::move(m));
                } else {
                    m.speaking = it->speaking;
                    *it = std::move(m);
                }
                changed = true;
            } else if (evt == "VOICE_STATE_DELETE") {
                const std::string id = Str(Obj(data, L"user"), L"id");
                const auto before = m_voice.members.size();
                m_voice.members.erase(std::remove_if(m_voice.members.begin(), m_voice.members.end(), [&](const Member& x) { return x.id == id; }),
                    m_voice.members.end());
                changed = before != m_voice.members.size();
            } else if (evt == "SPEAKING_START" || evt == "SPEAKING_STOP") {
                const std::string id = Str(data, L"user_id");
                for (Member& m : m_voice.members)
                    if (m.id == id && m.speaking != (evt == "SPEAKING_START")) {
                        m.speaking = evt == "SPEAKING_START";
                        changed = true;
                    }
            } else if (cmd == "GET_VOICE_SETTINGS" || cmd == "SET_VOICE_SETTINGS" || evt == "VOICE_SETTINGS_UPDATE") {
                if (data && m_commands.empty()) { // (a button pressed since: its answer is still to come)
                    const bool mute = data.HasKey(L"mute") ? Bool(data, L"mute") : m_voice.selfMute; // (only what it says)
                    const bool deaf = data.HasKey(L"deaf") ? Bool(data, L"deaf") : m_voice.selfDeaf;
                    changed = mute != m_voice.selfMute || deaf != m_voice.selfDeaf;
                    m_voice.selfMute = mute;
                    m_voice.selfDeaf = deaf;
                }
            }
            const int own = (m_voice.selfMute ? 1 : 0) | (m_voice.selfDeaf ? 2 : 0) | (m_voice.serverMute ? 4 : 0) | (m_voice.serverDeaf ? 8 : 0);
            if (own != lastOwn && m_voice.kind == Voice::InCall) {
                lastOwn = own;
                panel::Log("discord: you're %s%s", m_voice.Deafened() ? "deafened" : m_voice.Muted() ? "muted" : "not muted",
                    own & 12 ? " (by the server)" : own == 3 ? " (and muted)" : "");
            }
            if (changed) {
                ++m_version;
                if (m_voice.members.size() != lastCount && (m_voice.kind == Voice::InCall || m_voice.kind == Voice::NotInCall)) {
                    lastCount = m_voice.members.size();
                    if (m_voice.kind == Voice::InCall)
                        panel::Log("discord: voice channel, %zu in it", lastCount);
                    else
                        panel::Log("discord: not in a voice channel");
                }
            }
            l.unlock();
            if (askOwn)
                send("GET_VOICE_SETTINGS", "{}");
        }
        Set(Voice::NotRunning, "Discord closed");
        wait(3000);
    }
    Set(Voice::Off, "Off");
}

#endif

} // namespace discord
