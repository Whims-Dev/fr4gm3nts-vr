#pragma once

#include <fvr_protocol.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fvr {

struct ReceivedFrame
{
    std::vector<uint8_t> data; // one HEVC access unit
    uint32_t frameIndex = 0;
    bool keyframe = false;
    uint64_t trackingTimeUs = 0;
    uint16_t foveaCenter[4] = {}; // proto::VideoPacketHeader::foveaCenter
};

// Headset end of docs/protocol.md. One background thread finds the PC, runs the
// control session, and reassembles video; it reconnects by itself if the PC goes away.
class NetClient
{
public:
    enum class State { Searching, Connected };
    using FrameHandler = std::function<void(ReceivedFrame&&)>;

    using HapticHandler = std::function<void(const proto::HapticPayload&)>;
    using AudioHandler = std::function<void(const proto::AudioPacketHeader&, const int16_t*)>;

    // Game sound from the PC (network thread). Set before Start.
    void SetAudioHandler(AudioHandler handler) { m_onAudio = std::move(handler); }

    // Eye + face tracking for this frame (any thread).
    void SendFace(const proto::FacePacket& packet);

    // A ready-made microphone packet to the PC (any thread).
    void SendMic(const uint8_t* packet, size_t size);

    // App updates from the PC (proto::AppUpdate) land in <dir>/update.apk (+ update.apk.version)
    // and onReady(required) runs on the network thread; required = this PC can't stream to us
    // until it is installed. Set before Start.
    using UpdateHandler = std::function<void(bool required)>;
    void SetAppUpdate(const std::string& dir, UpdateHandler onReady)
    {
        m_updateDir = dir;
        m_onUpdate = std::move(onReady);
    }
    bool ReceivingUpdate() const { return m_receivingUpdate.load(); }

    void Start(const proto::Hello& hello, FrameHandler onFrame, HapticHandler onHaptic);
    void Stop();

    // Our app isn't showing (session not running): tell the PC to stop sending video and drop
    // whatever still arrives. Back in front: the next frame waits for a keyframe (any thread).
    void SetBackground(bool background) { m_background = background; }

    State GetState() const { return m_state.load(); }
    bool GetStreamConfig(proto::StreamConfig* out);
    proto::HeadsetSettings Settings(); // from the PC's settings panel (neutral until it sends some)
    void SendStatus(const proto::HeadsetStatus& status); // battery etc.; dropped when not connected
    void SendPerf(const proto::HeadsetPerf& perf);       // headset load, ~1/s; dropped when not connected

    // Any thread.
    void SendTracking(const proto::TrackingPacket& packet);
    void RequestKeyframe();

private:
    void ThreadMain();
    bool Discover(uint32_t* pcIp, uint16_t* controlPort, uint16_t* streamPort, bool* sameVersion);
    // updateOnly: the PC speaks another protocol version; only take an app update from it.
    void RunSession(uint32_t pcIp, uint16_t controlPort, uint16_t streamPort, bool updateOnly);
    void HandleAppUpdate(const uint8_t* data, uint32_t size);
    uint32_t PendingUpdateCode() const; // versionCode of <dir>/update.apk, 0 = none
    // Any thread: queued, the session thread sends it (so a stalled Wi-Fi link never blocks the
    // render thread, which also sends tracking).
    bool SendControl(proto::ControlType type, const void* payload, uint32_t size);
    // Session thread only: onto the (non-blocking) TCP socket, the rest kept for when it can take more.
    // False = the connection is broken or has been stuck too long (the session ends and reconnects).
    bool SendControlNow(const uint8_t* bytes, size_t size);
    bool FlushControl(); // session thread: send what SendControl queued, and what the socket couldn't take yet
    bool SendPending();  // session thread: as much of m_txPending as the socket takes now
    void ForwardLog();   // session thread: the app's log lines the PC hasn't had yet (app_log.h)
    void HandleVideoPacket(const uint8_t* data, int size);
    void HandleAudioPacket(const uint8_t* data, int size);
    void CloseSockets();

    proto::Hello m_hello{};
    FrameHandler m_onFrame;
    HapticHandler m_onHaptic;
    AudioHandler m_onAudio;
    std::string m_updateDir;
    UpdateHandler m_onUpdate;
    std::atomic<bool> m_receivingUpdate{ false };
    std::atomic<bool> m_background{ false };
    bool m_droppingVideo = false; // network thread: m_background was seen, resync frame numbers after
    FILE* m_updateFile = nullptr; // update.apk.part while one arrives (session thread)
    uint32_t m_updateNext = 0;    // the offset the next piece must start at
    std::thread m_thread;
    std::atomic<bool> m_running{ false };
    std::atomic<State> m_state{ State::Searching };
    std::mutex m_settingsMutex;
    proto::HeadsetSettings m_settings{ 0.25f, 1.0f, 0.0f, 1.0f, 1.0f, 0, 0, 0 };

    std::mutex m_outMutex;      // guards m_out and m_wake
    std::vector<uint8_t> m_out; // control messages waiting for the session thread
    std::vector<uint8_t> m_outSending; // (session thread) swapped with m_out, keeps its capacity
    std::vector<uint8_t> m_txPending;  // (session thread) control bytes the TCP socket hasn't taken yet
    uint64_t m_txStuckSinceUs = 0;     // (session thread) when it last took nothing while some waited
    uint64_t m_logSent = 0;            // (session thread) seq of the last log line handed to a PC
    int m_wake = -1;            // eventfd: wakes the session thread's poll when m_out fills (closed in Stop)

    std::mutex m_mutex; // guards the fields below that other threads read
    int m_tcp = -1;
    int m_udp = -1;
    uint32_t m_pcIp = 0;
    uint16_t m_pcStreamPort = 0;
    proto::StreamConfig m_config{};
    bool m_haveConfig = false;

    // Reassembly (session thread only).
    struct Partial
    {
        uint16_t count = 0;
        uint16_t received = 0;
        uint8_t flags = 0;
        uint32_t frameSize = 0;
        uint64_t trackingTimeUs = 0;
        uint16_t foveaCenter[4] = {}; // proto::VideoPacketHeader::foveaCenter
        std::vector<std::vector<uint8_t>> chunks;
    };
    std::map<uint32_t, Partial> m_partials;
    int64_t m_newestDone = -1;
    bool m_waitingForKeyframe = true;
    std::atomic<uint64_t> m_lastKeyframeRequestUs{ 0 }; // (decoder and session threads)
    uint64_t m_lastPingUs = 0;

    // Stats, logged every 5 s.
    uint64_t m_statsStartUs = 0;
    uint32_t m_framesOk = 0;
    uint32_t m_framesLost = 0;
    uint32_t m_feedbackOk = 0;   // since the last StreamFeedback
    uint32_t m_feedbackLost = 0;
    uint64_t m_lastFeedbackUs = 0;
    uint64_t m_bytes = 0;
    float m_lastRttMs = 0.0f;
};

} // namespace fvr
