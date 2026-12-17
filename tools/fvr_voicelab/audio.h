#pragma once

// Voice Lab's audio: any Windows mic in, the voice changer (protocol/voice_fx.h, the same code the driver runs), any
// output out. Two ways to listen: live (your mic through the voice as you talk) and a recording played back, changed
// or as recorded, switchable while it plays. Everything runs at 48 kHz: WASAPI converts both devices to that.

#include "voice_fx.h"

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct AudioDevice
{
    std::wstring id;
    std::string name;
};

class Audio
{
public:
    static constexpr int kRate = 48000;
    static constexpr size_t kMaxRecord = static_cast<size_t>(kRate) * 120; // 2 minutes

    ~Audio() { Stop(); }

    static std::vector<AudioDevice> Devices(bool capture);
    static std::wstring DefaultDevice(bool capture);

    // Opens the two devices (an empty id: Windows' default) and starts. Returns false (Error() says why) if either fails;
    // the other keeps running.
    bool Start(const std::wstring& mic, const std::wstring& out);
    void Stop();
    const std::string& Error() const { return m_error; }
    bool MicOk() const { return m_micOk; }
    bool OutOk() const { return m_outOk; }

    void SetVoice(const voicefx::Params& p);

    // Live: the mic through the voice, straight to the output (feedback if that's speakers).
    std::atomic<bool> live{ false };
    std::atomic<bool> liveDry{ false }; // live, but as recorded (to compare)
    std::atomic<float> volume{ 0.8f };

    // Recording (dry, mono 48 kHz) and playing it back.
    void StartRecording();
    void StopRecording();
    bool Recording() const { return m_recording; }
    void Play(size_t from);   // from a sample
    void Pause() { m_playing = false; }
    bool Playing() const { return m_playing; }
    size_t Position() const { return m_pos; }
    void Seek(size_t at);
    std::atomic<bool> loop{ true };
    std::atomic<bool> original{ false }; // play it as recorded instead of changed
    size_t Length();
    void SetRecording(std::vector<float> samples); // a WAV dropped onto the window
    std::vector<float> CopyRecording();
    // The whole recording through the voice, offline (Export).
    std::vector<float> Render(const voicefx::Params& p);

    // Levels for the meters (peak, 0..1, falling slowly).
    std::atomic<float> inPeak{ 0 }, outPeak{ 0 };

private:
    void MicThread(std::wstring id);
    void OutThread(std::wstring id);
    float NextSample(); // the output thread, under m_mutex

    std::thread m_micThread, m_outThread;
    std::atomic<bool> m_quit{ false };
    std::atomic<bool> m_micOk{ false }, m_outOk{ false };
    std::string m_error;

    std::mutex m_mutex; // everything below
    voicefx::Processor m_liveFx, m_playFx;
    voicefx::Params m_params;
    std::vector<float> m_liveRing = std::vector<float>(8192);
    size_t m_liveRead = 0, m_liveFill = 0;
    std::vector<float> m_rec;
    std::atomic<bool> m_recording{ false }, m_playing{ false };
    std::atomic<size_t> m_pos{ 0 };
};
