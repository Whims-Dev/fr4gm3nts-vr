#pragma once

#include "video_encoder.h"

#include <fvr_protocol.h>

#include <winsock2.h>

#include <atomic>
#include <cstdint>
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

    // Called on the encoder thread for every encoded frame.
    void SendFrame(const EncodedFrame& frame);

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

    // Control client (owned by the control thread; sends are serialized).
    SOCKET m_client = INVALID_SOCKET;
    std::mutex m_controlSendMutex;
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
    proto::HeadsetStatus m_status{ -1.0f, 0, {}, { -1.0f, -1.0f }, 0.0f, 0.0f, 0.0f }; // under m_peerMutex

    std::atomic<uint32_t> m_frameIndex{ 0 };
    std::vector<uint8_t> m_packet;

    // Stats since the last StatusLine() call.
    std::atomic<uint64_t> m_framesSent{ 0 };
    std::atomic<uint64_t> m_bytesSent{ 0 };
    std::atomic<uint64_t> m_packetsSent{ 0 };
    std::atomic<uint64_t> m_sendErrors{ 0 };
    std::atomic<uint64_t> m_trackingReceived{ 0 };
    double m_statsStart = 0.0;
};

} // namespace fvr
