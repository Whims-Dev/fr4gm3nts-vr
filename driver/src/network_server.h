#pragma once

#include "video_encoder.h"

#include <fvr_protocol.h>

#include <winsock2.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fvr {

// The PC end of docs/protocol.md: answers discovery probes, hosts the TCP control
// session for one headset, sends encoded video over UDP and receives tracking.
class NetworkServer
{
public:
    struct Callbacks
    {
        std::function<void(const proto::Hello&)> onHello;           // control thread
        std::function<void()> onKeyframeRequest;                    // control / stream thread
        std::function<void(const proto::TrackingPacket&)> onTracking; // stream thread
        std::function<void()> onDisconnect;                         // control thread
        std::function<void(const proto::AudioPacketHeader&, const int16_t*)> onMic; // stream thread
        std::function<void(const proto::FacePacket&)> onFace;                     // stream thread
        std::function<void(const proto::HeadsetStatus&)> onStatus;                // control thread
        std::function<void(const proto::StreamFeedback&)> onFeedback;             // control thread
    };

    bool Start(const proto::StreamConfig& config, Callbacks callbacks);
    void Stop();

    // Called on the encoder thread for every encoded frame: copied and handed to the sender thread.
    void SendFrame(const EncodedFrame& frame);

    // How much of the frame interval each frame's packets are spread over (percent, 0 = all at
    // once). Debug request "pacing [N]" (fvrctl); not saved.
    void SetPacing(int percent) { m_pacingPct = std::clamp(percent, 0, 50); }
    int Pacing() const { return m_pacingPct; }
    std::string SendInfo() const; // "pacing 25%, offload on

    // Replaces the stream description sent to headsets (safe to call from onHello,
    // which runs just before the reply goes out).
    void SetStreamConfig(const proto::StreamConfig& config);

    // A ready-made audio packet (AudioPacketHeader + samples) to the headset (any thread).
    void SendAudio(const uint8_t* packet, size_t size);

    // Headset-side settings: remembered, sent after StreamConfig on every connect and
    // immediately if a headset is connected (any thread).
    void SetHeadsetSettings(const proto::HeadsetSettings& settings);

    // The Quest app this PC carries (path + its Android versionCode; 0 = none). A headset with an
    // older app gets it over the control connection and installs it itself. Before Start.
    void SetAppUpdate(const std::wstring& apkPath, uint32_t versionCode);

    // Vibrate a controller on the headset (any thread).
    void SendHaptic(int hand, float durationSeconds, float frequency, float amplitude);

    bool HasClient() const { return m_hasClient.load(); }
    std::string StatusLine();
    std::string StatsLines(); // key=value lines for the settings panel
    std::string QuestAppLines() const; // questAppNeedsUsb / questAppNewer only (debug request "questapp")

private:
    void DiscoveryThread();
    void ControlThread();
    void StreamThread();
    void SendThread();
    // One frame's datagrams, laid out back to back in `wire` from `first`, `count` of them.
    void SendDatagrams(const sockaddr_in& peer, const uint8_t* wire, uint32_t first, uint32_t count, uint32_t lastSize);

    void AcceptClient();
    void DropClient(const char* reason);
    bool ReadFromClient();
    void HandleControlMessage(proto::ControlType type, const uint8_t* payload, uint32_t size);
    bool SendControl(proto::ControlType type, const void* payload, uint32_t size);
    // Sends the app update if the headset's app (and the update it holds) is older. Control thread.
    void MaybeSendAppUpdate(uint32_t appVersionCode, uint32_t pendingUpdateCode, bool required);

    std::mutex m_configMutex;
    proto::StreamConfig m_config{};
    proto::HeadsetSettings m_headsetSettings{};
    Callbacks m_cb;
    std::atomic<bool> m_running{ false };
    bool m_wsaStarted = false;

    SOCKET m_discoverySocket = INVALID_SOCKET;
    SOCKET m_listenSocket = INVALID_SOCKET;
    SOCKET m_streamSocket = INVALID_SOCKET;
    std::thread m_discoveryThread;
    std::thread m_controlThread;
    std::thread m_streamThread;

    // Video goes out from its own thread (SendThread): the encoder only copies each frame in.
    struct OutFrame
    {
        std::vector<uint8_t> data;
        uint32_t index = 0; // VideoPacketHeader::frameIndex, given in SendFrame
        bool keyframe = false;
        uint64_t trackingTimeUs = 0;
        uint16_t foveaCenter[4] = {};
        double queuedAt = 0; // VsyncClock
    };
    std::thread m_sendThread;
    std::mutex m_sendMutex;
    std::condition_variable m_sendCv;
    std::deque<OutFrame> m_sendQueue;          // under m_sendMutex
    std::vector<std::vector<uint8_t>> m_spare;  // under m_sendMutex: buffers to reuse
    std::atomic<int> m_pacingPct{ 25 };
    std::atomic<bool> m_offload{ true };       // UDP send offload (one call per ~64 KB of datagrams)
    bool m_offloadWorked = false;               // (send thread) once it has, an error is just an error
    std::vector<uint8_t> m_wire;                // (send thread) a frame's datagrams, back to back
    std::atomic<uint64_t> m_framesDropped{ 0 };
    bool m_awaitKeyframe = false;               // (m_sendMutex) frames were dropped: send nothing until a keyframe
    uint32_t m_awaitSkipped = 0;                // (m_sendMutex) frames skipped while waiting (asks again every 10)

    // Control client (owned by the control thread; sends are serialized).
    SOCKET m_client = INVALID_SOCKET;
    std::mutex m_controlSendMutex;
    std::atomic<bool> m_sendFailed{ false }; // a control send failed or timed out: drop the connection
    std::vector<uint8_t> m_rxBuffer;
    std::atomic<bool> m_hasClient{ false };

    // Where video goes; set from the first tracking packet from the client's IP.
    std::mutex m_peerMutex;
    uint32_t m_clientIp = 0; // network byte order, 0 = none
    sockaddr_in m_videoPeer{};
    bool m_haveVideoPeer = false;
    std::string m_clientName;
    // Discovery probes from Quest apps of another protocol version (VsyncClock seconds, 0 = never):
    // one from before app updates (protocol < 11) needs a USB install; a newer one needs a newer PC.
    std::atomic<double> m_lastPreUpdateProbe{ 0.0 };
    std::atomic<double> m_lastNewerProbe{ 0.0 };
    std::wstring m_appApkPath;
    uint32_t m_appVersionCode = 0;
    std::string m_appUpdateState; // for StatsLines: "", "sending", "sent <code>", "failed" (under m_peerMutex)
    proto::HeadsetPerf m_perf{};   // under m_peerMutex
    uint64_t m_hsDroppedTotal = 0; // under m_peerMutex: headset compositor repeats since the driver started
    double m_perfTime = -1;          // when m_perf arrived (VsyncClock), -1 = never
    // Headset log lines (network thread): a budget so a chatty headset can't flood vrserver.txt.
    double m_logBudget = 0;
    double m_logBudgetAt = 0;
    std::atomic<uint32_t> m_logSkipped{ 0 }; // (also reported by DropClient, which other threads call)
    void LogHeadsetLine(const uint8_t* payload, uint32_t size);
    proto::HeadsetStatus m_status{ -1.0f, 0, {}, { -1.0f, -1.0f }, 0.0f, 0.0f, 0.0f }; // under m_peerMutex

    std::atomic<uint32_t> m_frameIndex{ 0 };

    // Counted since the last measurement (TakeRates), which StatsLines (the panel) and StatusLine (fvrctl) share: each
    // used to reset them, so when both asked at once each saw about half.
    std::atomic<uint64_t> m_framesSent{ 0 };
    std::atomic<uint64_t> m_bytesSent{ 0 };
    std::atomic<uint64_t> m_packetsSent{ 0 };
    std::atomic<uint64_t> m_sendErrors{ 0 };
    std::atomic<uint64_t> m_trackingReceived{ 0 };
    struct Rates { double fps = 0, mbps = 0, packetsPerSec = 0, trackingHz = 0; uint64_t errors = 0; };
    Rates TakeRates(); // a new measurement, or the last one if it's under 0.25 s old
    std::mutex m_statsMutex; // (guards the three below)
    double m_statsStart = 0.0;
    Rates m_lastRates;
    bool m_haveRates = false;
};

} // namespace fvr
