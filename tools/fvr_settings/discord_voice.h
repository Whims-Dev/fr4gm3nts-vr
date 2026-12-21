#pragma once

// Discord voice: who's in your voice channel, who's speaking, who's muted, and your own mute / deafen,
// from the Discord app on this PC through its local connection (RPC over the named pipe
// \\.\pipe\discord-ipc-N), the way Discord's own StreamKit overlay does it.
//
// It needs a Discord application of the user's own (discord.com/developers: its client id and secret),
// kept with the sign-in tokens in %LOCALAPPDATA%\FragmentsVR\discord.dat, encrypted for this Windows user
// (DPAPI). The first time, Discord asks the user to Authorize it (scopes rpc, rpc.voice.read,
// rpc.voice.write, identify); after that it signs in by itself (refreshing the token when it runs out).
// Names never go in the log (counts only).
//
// Only in the developer's own build (CMake FVR_DISCORD, scripts\build.ps1 -Discord): Discord lets only approved apps,
// or up to 50 testers, use the local connection. Without it Start() does nothing, so the voice state stays Off and
// nothing Discord shows anywhere (kEnabled hides its setting too).

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef FVR_DISCORD
#define FVR_DISCORD 0
#endif

namespace discord {

constexpr bool kEnabled = FVR_DISCORD != 0;

struct Member
{
    std::string id;
    std::string name;      // server nickname, else display name, else username
    std::string avatarUrl; // https, 64 px
    bool speaking = false;
    bool muted = false;    // by themself or by the server
    bool deafened = false;
    bool serverMuted = false, serverDeafened = false; // (the part of those the server did)
    bool me = false;
    float volume = 100;    // how loud you have them, 0..200
    bool Quiet() const { return muted || deafened; }
};

struct Voice
{
    enum Kind { Off, NoApp, NotRunning, Connecting, Authorizing, Denied, NotInCall, InCall, Failed } kind = Off;
    std::string text;    // for the panel: "Not in a voice channel", "Click Authorize in Discord", ...
    std::string channel; // the voice channel's name (InCall)
    std::vector<Member> members;
    bool selfMute = false, selfDeaf = false; // as Discord keeps them: deafened with the mic on is selfMute false
    bool serverMute = false, serverDeaf = false; // done to you by the server
    // What you are to everyone else, as Discord's own icons show it (deafened: the mic's off too).
    bool Deafened() const { return selfDeaf || serverDeaf; }
    bool Muted() const { return selfMute || serverMute || Deafened(); }
};

class Client
{
public:
    ~Client() { Stop(); }
    void Start();
    void Stop();
    Voice Get() const;
    uint64_t Version() const { return m_version; } // goes up on every change
    // The two buttons, as in Discord: Mute while you're deafened undeafens and turns the mic on.
    // What they do shows at once; what Discord says afterwards wins.
    void PressMute();
    void PressDeaf();
    void SetVolume(const std::string& id, float volume); // a friend's, for you only (0..200)
    void Leave();
    void AuthorizeAgain(); // after Denied: ask in Discord once more

private:
    void Run();
    void Set(Voice::Kind kind, const std::string& text);

    mutable std::mutex m_mutex;
    Voice m_voice;
    std::atomic<uint64_t> m_version{ 1 };
    std::atomic<bool> m_run{ false };
    std::atomic<bool> m_authorizeAgain{ false };
    std::deque<std::pair<std::string, std::string>> m_commands; // waiting to go out: the command, its args
    std::thread m_thread;
};

} // namespace discord
