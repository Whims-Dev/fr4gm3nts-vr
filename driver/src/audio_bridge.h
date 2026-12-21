#pragma once

#include <fvr_protocol.h>
#include <voice_fx.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct IAudioClient;
struct IAudioRenderClient;

namespace fvr {

struct SampleFormat; // audio_bridge.cpp

// Sound between SteamVR and the headset, using the virtual audio devices Steam installs (the
// FragmentsVR installer adds them from Steam's own files when they're missing):
//   game audio:  SteamVR plays to "Steam Streaming Speakers" -> loopback capture -> headset
//                (without them: loopback of the PC's default output, so the PC plays it too)
//   microphone:  headset -> played into "Speakers (Steam Streaming Microphone)", which
//                apps hear as "Microphone (Steam Streaming Microphone)"
// The headset device reports both device IDs to SteamVR, which then routes audio there
// while it runs. Devices added while running are picked up (onDevices tells the headset).
class AudioBridge
{
public:
    using PacketSender = std::function<void(const uint8_t* packet, size_t size)>;
    using DevicesChanged = std::function<void(const std::string& playbackId, const std::string& recordingId)>;

    bool Start(PacketSender sendAudio, DevicesChanged onDevices = {});
    void Stop();

    // Windows endpoint IDs for SteamVR's headset audio properties (UTF-8; empty if absent).
    const std::string& PlaybackDeviceId() const { return m_playbackId; }
    const std::string& RecordingDeviceId() const { return m_recordingId; }

    // A microphone packet from the headset (network thread).
    void OnMicPacket(const proto::AudioPacketHeader& header, const int16_t* samples);

    std::string StatusLine();
    std::string StatsLines(); // key=value lines for the settings panel

    // Linear multipliers (1 = unchanged), applied live.
    void SetMicGain(float gain) { m_micGain = gain; }
    void SetMicMuted(bool muted) { m_micMuted = muted; } // silence the voice; the level meter still moves

    // proto::MicMode, only to say it in the mic level lines (the headset gets it with its settings).
    void SetMicMode(int mode) { m_micMode = mode; }

    // Loudness since the last call, for the panel's meters: "micRms=..\nmicPeak=..\n..." in
    // dBFS (-100 = silence). Mic is measured after gain (what others hear), game after volume.
    std::string LevelLines();
    void SetGameVolume(float volume) { m_gameVolume = volume; }

    // The voice changer (protocol/voice_fx.h), applied to the mic before Steam's virtual mic. Any thread.
    void SetVoice(const voicefx::Params& p);
    // "Record 5 s": the next 5 seconds of mic (after gain, before the voice) are run through the voice
    // and written to a WAV for the panel to play (stats: voiceTest, voiceTestCount, voiceTestFile).
    void StartVoiceTest();
    // "Hear yourself": what others hear (after the voice and mute) played live into the output we capture for
    // the headset, so Windows mixes it with the game. `volume` 0..1; 0 / off closes its stream.
    void SetMonitor(bool on, float volume) { m_monitorVolume = on ? volume : 0.0f; }

private:
    void CaptureThread();
    void MicThread();
    // Plays the headset mic into an opened stream; returns when the stream dies or on Stop.
    void RunMicStream(IAudioClient* client, IAudioRenderClient* render, void* event, uint32_t bufferFrames,
        const SampleFormat& fmt, const std::wstring& recording);
    void FinishVoiceTest(int rate);
    void MonitorThread();
    // Looks for Steam's devices; starts the mic when its device appears. Capture thread.
    void FindSteamDevices(bool tellHeadset);

    PacketSender m_send;
    DevicesChanged m_onDevices;
    std::atomic<bool> m_micStarted{ false }; // the mic thread runs (Steam's virtual mic exists)
    std::atomic<int> m_gameSource{ 0 }; // 0 none, 1 Steam Streaming Speakers, 2 the PC's default output
    std::atomic<bool> m_steamAudioOff{ false }; // some of Steam's endpoints are turned off in Sound settings
    std::atomic<bool> m_micFormatsOk{ true };   // the virtual mic's two sides have the same format
    std::atomic<bool> m_running{ false };
    std::thread m_captureThread;
    std::thread m_micThread;

    std::wstring m_gameRenderId;  // Steam Streaming Speakers (we capture its loopback)
    std::wstring m_micRenderId;   // Speakers (Steam Streaming Microphone) (we play into it)
    std::string m_playbackId;     // = game render id, UTF-8
    std::string m_recordingId;    // Microphone (Steam Streaming Microphone), UTF-8

    // Microphone jitter buffer: mono int16 at the headset's rate.
    std::mutex m_micMutex;
    std::vector<int16_t> m_micRing;
    size_t m_micRead = 0;
    size_t m_micFill = 0;
    uint32_t m_micRate = proto::kAudioRate;
    bool m_micPrimed = false;

    // Peak and mean-square since the panel last asked. Filled one buffer/packet at a time.
    struct LevelMeter
    {
        std::mutex mutex;
        float peak = 0.0f;
        double sumSquares = 0.0;
        uint64_t samples = 0;
        void Add(float blockPeak, double blockSumSquares, uint64_t blockSamples)
        {
            std::lock_guard l(mutex);
            peak = std::max(peak, blockPeak);
            sumSquares += blockSumSquares;
            samples += blockSamples;
        }
    };
    LevelMeter m_micLevel;
    LevelMeter m_gameLevel;

    // How loud the headset sends the voice (before our gain): packets (10 ms) by loudness, 1 dB each, -100..0 dBFS.
    // Logged every few minutes and when the mode changes, to tell a quiet headset from a moved Windows level.
    void LogMicLoudness(int mode);
    std::array<uint32_t, 101> m_micLoudness{}; // m_micMutex
    uint64_t m_micClipped = 0;                 // samples at full scale (m_micMutex)
    std::atomic<int> m_micMode{ 0 };
    float m_windowsMicDb = -1000.0f; // last logged (mic thread)

    std::atomic<float> m_micGain{ 1.0f };
    std::atomic<bool> m_micMuted{ false };
    std::atomic<float> m_gameVolume{ 1.0f };

    // Voice changer: set from any thread, picked up by the mic thread at its next buffer.
    std::mutex m_voiceMutex;
    voicefx::Params m_voiceWanted;
    std::atomic<uint64_t> m_voiceVersion{ 0 };
    voicefx::Processor m_voice; // mic thread only
    std::atomic<bool> m_voiceOn{ false };
    // Its test recording (mic thread fills it; 0 idle, 1 recording, 2 writing).
    std::atomic<int> m_testState{ 0 };
    std::atomic<int> m_testCount{ 0 };
    std::atomic<float> m_testProgress{ 0 };
    std::atomic<int64_t> m_testStartedMs{ 0 }; // (GetTickCount64)
    std::vector<float> m_testRaw;
    std::string m_testFile;
    // Hear yourself: the mic thread fills m_monitorRing (mono, at its own output rate), MonitorThread plays it.
    std::atomic<float> m_monitorVolume{ 0.0f };
    std::mutex m_monitorMutex;
    std::vector<float> m_monitorRing;
    size_t m_monitorRead = 0, m_monitorFill = 0;
    uint32_t m_monitorRate = 48000;
    std::wstring m_captureSource; // the endpoint the game audio is captured from (m_monitorMutex)
    std::thread m_monitorThread;

    // Stats.
    std::atomic<uint64_t> m_packetsSent{ 0 };
    std::atomic<uint64_t> m_micPackets{ 0 };
    std::atomic<uint64_t> m_micUnderruns{ 0 };
    std::mutex m_formatMutex; // guards the two format names below
    std::string m_captureFormat;
    std::string m_micFormat;
    uint32_t m_sequence = 0;
    uint64_t m_statsGame = 0;
    uint64_t m_statsMic = 0;
};

} // namespace fvr
