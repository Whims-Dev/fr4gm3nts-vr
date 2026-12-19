#pragma once

// osc.copy for add-ons: reads the values one app shares over OSCQuery on this PC and sends them once, as OSC, to
// another app that advertises itself the same way. Only to this PC or the home network. One copy at a time, on its
// own thread; the owner polls for the result.

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

class OscCopy
{
public:
    struct Result
    {
        std::string owner; // who asked (the add-on's file name)
        int sent = 0;
        std::string error; // "" = it worked
    };

    ~OscCopy();
    // False when the address isn't allowed (then `error` says why) or one is still running (`error` stays empty).
    bool Start(const std::string& owner, uint16_t fromPort, const std::string& path, const std::string& to, std::string& error);
    bool Take(Result& out);

private:
    std::thread m_thread;
    std::atomic<bool> m_busy{ false }, m_done{ false };
    Result m_result; // the thread's until m_done
};
