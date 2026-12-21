#include "network_server.h"

#include "log.h"
#include "vsync_clock.h"

#include <ws2tcpip.h>
#include <mswsock.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>

namespace fvr {

namespace {

constexpr double kHeadsetLogBurst = 150;   // headset log lines at once (startup, a crashed run's tail)
constexpr double kHeadsetLogPerSecond = 2; // and on average after that

SOCKET MakeUdpSocket(uint16_t port, int recvTimeoutMs)
{
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET)
        return s;

    DWORD timeout = static_cast<DWORD>(recvTimeoutMs);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);
    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        Log("network: can't bind UDP port %u (error %d) - is another copy running?", port, WSAGetLastError());
        closesocket(s);
        return INVALID_SOCKET;
    }
    return s;
}

uint64_t NowMicros()
{
    return static_cast<uint64_t>(VsyncClock::Now() * 1e6);
}

std::string IpToString(uint32_t ipNetworkOrder)
{
    in_addr a{};
    a.s_addr = ipNetworkOrder;
    char buf[INET_ADDRSTRLEN]{};
    inet_ntop(AF_INET, &a, buf, sizeof(buf));
    return buf;
}

void CloseSocket(SOCKET& s)
{
    if (s != INVALID_SOCKET) {
        closesocket(s);
        s = INVALID_SOCKET;
    }
}

} // namespace

bool NetworkServer::Start(const proto::StreamConfig& config, Callbacks callbacks)
{
    m_config = config;
    m_cb = std::move(callbacks);

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        Log("network: WSAStartup failed");
        return false;
    }
    m_wsaStarted = true;

    m_discoverySocket = MakeUdpSocket(proto::kDiscoveryPort, 250);
    m_streamSocket = MakeUdpSocket(proto::kStreamPort, 250);
    if (m_discoverySocket == INVALID_SOCKET || m_streamSocket == INVALID_SOCKET) {
        Stop();
        return false;
    }

    // Video bursts ~100 datagrams per frame; give the OS room to queue them.
    int sndbuf = 8 * 1024 * 1024;
    setsockopt(m_streamSocket, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&sndbuf), sizeof(sndbuf));

    m_listenSocket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(proto::kControlPort);
    if (m_listenSocket == INVALID_SOCKET ||
        bind(m_listenSocket, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR ||
        listen(m_listenSocket, 2) == SOCKET_ERROR) {
        Log("network: can't listen on TCP port %u (error %d)", proto::kControlPort, WSAGetLastError());
        Stop();
        return false;
    }

    m_statsStart = VsyncClock::Now();
    m_running = true;
    m_discoveryThread = std::thread(&NetworkServer::DiscoveryThread, this);
    m_controlThread = std::thread(&NetworkServer::ControlThread, this);
    m_streamThread = std::thread(&NetworkServer::StreamThread, this);
    m_sendThread = std::thread(&NetworkServer::SendThread, this);

    Log("network: listening (discovery UDP %u, control TCP %u, stream UDP %u)",
        proto::kDiscoveryPort, proto::kControlPort, proto::kStreamPort);
    return true;
}

void NetworkServer::Stop()
{
    m_running = false;
    {
        std::lock_guard l(m_sendMutex);
        m_sendQueue.clear();
    }
    m_sendCv.notify_all();
    if (m_sendThread.joinable())
        m_sendThread.join();
    // Closing sockets unblocks any thread sitting in recv/select.
    CloseSocket(m_discoverySocket);
    CloseSocket(m_listenSocket);
    if (m_discoveryThread.joinable())
        m_discoveryThread.join();
    if (m_controlThread.joinable())
        m_controlThread.join();
    {
        std::lock_guard l(m_peerMutex);
        CloseSocket(m_streamSocket);
    }
    if (m_streamThread.joinable())
        m_streamThread.join();
    CloseSocket(m_client);
    m_hasClient = false;

    if (m_wsaStarted) {
        WSACleanup();
        m_wsaStarted = false;
    }
}

void NetworkServer::SendAudio(const uint8_t* packet, size_t size)
{
    sockaddr_in peer;
    {
        std::lock_guard l(m_peerMutex);
        if (!m_haveVideoPeer || m_streamSocket == INVALID_SOCKET)
            return;
        peer = m_videoPeer;
    }
    sendto(m_streamSocket, reinterpret_cast<const char*>(packet), static_cast<int>(size), 0,
        reinterpret_cast<const sockaddr*>(&peer), sizeof(peer));
}

void NetworkServer::SendHaptic(int hand, float durationSeconds, float frequency, float amplitude)
{
    if (!m_hasClient)
        return;
    proto::HapticPayload h{};
    h.hand = static_cast<uint8_t>(hand);
    h.durationSeconds = durationSeconds;
    h.frequency = frequency;
    h.amplitude = amplitude;
    SendControl(proto::ControlType::Haptic, &h, sizeof(h));
}

void NetworkServer::SetAppUpdate(const std::wstring& apkPath, uint32_t versionCode)
{
    m_appApkPath = apkPath;
    m_appVersionCode = versionCode;
}

void NetworkServer::MaybeSendAppUpdate(uint32_t appVersionCode, uint32_t pendingUpdateCode, bool required)
{
    if (m_appVersionCode == 0 || appVersionCode == 0)
        return; // nothing to offer, or an app too old to update itself
    if (appVersionCode >= m_appVersionCode || pendingUpdateCode >= m_appVersionCode)
        return; // up to date, or it already holds this update
    std::ifstream f(m_appApkPath, std::ios::binary);
    std::vector<uint8_t> apk((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (apk.empty() || apk.size() > proto::kAppUpdateMaxSize) {
        Log("network: Quest app update %u: can't read the APK", m_appVersionCode);
        std::lock_guard l(m_peerMutex);
        m_appUpdateState = "failed";
        return;
    }
    Log("network: Quest app is %u, sending %u (%zu bytes%s)", appVersionCode, m_appVersionCode, apk.size(),
        required ? ", needed to stream" : "");
    {
        std::lock_guard l(m_peerMutex);
        m_appUpdateState = "sending";
    }
    const double start = VsyncClock::Now();
    std::vector<uint8_t> msg;
    bool ok = true;
    for (size_t off = 0; off < apk.size() && ok && m_running; off += proto::kAppUpdateChunk) { // (SteamVR quitting: stop)
        const size_t n = std::min<size_t>(proto::kAppUpdateChunk, apk.size() - off);
        proto::AppUpdateChunk c{ m_appVersionCode, static_cast<uint32_t>(apk.size()), static_cast<uint32_t>(off),
            required ? static_cast<uint32_t>(proto::AppUpdateRequired) : 0u };
        msg.resize(sizeof(c) + n);
        std::memcpy(msg.data(), &c, sizeof(c));
        std::memcpy(msg.data() + sizeof(c), apk.data() + off, n);
        ok = SendControl(proto::ControlType::AppUpdate, msg.data(), static_cast<uint32_t>(msg.size()));
    }
    Log("network: Quest app update %u %s in %.1f s", m_appVersionCode, ok ? "sent" : "FAILED", VsyncClock::Now() - start);
    std::lock_guard l(m_peerMutex);
    m_appUpdateState = ok ? "sent " + std::to_string(m_appVersionCode) : "failed";
}

void NetworkServer::SetHeadsetSettings(const proto::HeadsetSettings& settings)
{
    {
        std::lock_guard l(m_configMutex);
        m_headsetSettings = settings;
    }
    if (m_hasClient)
        SendControl(proto::ControlType::HeadsetSettings, &settings, sizeof(settings));
}

void NetworkServer::SetStreamConfig(const proto::StreamConfig& config)
{
    std::lock_guard l(m_configMutex);
    m_config = config;
}

// ---------------------------------------------------------------- discovery

void NetworkServer::DiscoveryThread()
{
    char host[64]{};
    if (gethostname(host, sizeof(host) - 1) != 0)
        strcpy_s(host, "PC");

    while (m_running) {
        proto::DiscoveryProbe probe{};
        sockaddr_in from{};
        int fromLen = sizeof(from);
        const int n = recvfrom(m_discoverySocket, reinterpret_cast<char*>(&probe), sizeof(probe), 0,
            reinterpret_cast<sockaddr*>(&from), &fromLen);
        if (n != static_cast<int>(sizeof(probe)) || std::memcmp(probe.magic, proto::kProbeMagic, 4) != 0)
            continue;
        // Apps before 11 ignore a PC of another version (no app updates yet): the panel says to
        // reinstall over USB. A newer app means this PC is the one to update.
        if (probe.version < 11)
            m_lastPreUpdateProbe = VsyncClock::Now();
        else if (probe.version > proto::kVersion)
            m_lastNewerProbe = VsyncClock::Now();

        proto::DiscoveryAnnounce reply{};
        std::memcpy(reply.magic, proto::kAnnounceMagic, 4);
        reply.version = proto::kVersion;
        reply.controlPort = proto::kControlPort;
        reply.streamPort = proto::kStreamPort;
        strncpy_s(reply.hostName, host, _TRUNCATE);
        sendto(m_discoverySocket, reinterpret_cast<const char*>(&reply), sizeof(reply), 0,
            reinterpret_cast<sockaddr*>(&from), fromLen);
    }
}

// ---------------------------------------------------------------- control

void NetworkServer::ControlThread()
{
    while (m_running) {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(m_listenSocket, &readable);
        if (m_client != INVALID_SOCKET)
            FD_SET(m_client, &readable);
        timeval tv{ 0, 200'000 };
        const int ready = select(0, &readable, nullptr, nullptr, &tv);
        if (!m_running)
            break;
        if (m_sendFailed && m_client != INVALID_SOCKET) {
            DropClient("couldn't send to it");
            continue;
        }
        if (ready <= 0)
            continue;

        if (FD_ISSET(m_listenSocket, &readable))
            AcceptClient();
        if (m_client != INVALID_SOCKET && FD_ISSET(m_client, &readable) && !ReadFromClient() && m_client != INVALID_SOCKET)
            DropClient("connection closed"); // (unless a message already dropped it)
    }
    if (m_client != INVALID_SOCKET)
        DropClient("server stopping");
}

void NetworkServer::AcceptClient()
{
    sockaddr_in from{};
    int fromLen = sizeof(from);
    SOCKET s = accept(m_listenSocket, reinterpret_cast<sockaddr*>(&from), &fromLen);
    if (s == INVALID_SOCKET)
        return;

    if (m_client != INVALID_SOCKET)
        DropClient("replaced by a new connection");

    BOOL noDelay = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
    // A headset that stopped reading (frozen, asleep, Wi-Fi going) must not block whoever sends: SteamVR's own
    // thread sends the games' vibrations. A send that times out drops the connection (half a message was sent).
    const DWORD sendTimeoutMs = 2000;
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&sendTimeoutMs), sizeof(sendTimeoutMs));

    {
        std::lock_guard l(m_controlSendMutex); // (other threads send on it)
        m_client = s;
        m_sendFailed = false;
    }
    m_rxBuffer.clear();
    {
        std::lock_guard l(m_peerMutex);
        m_clientIp = from.sin_addr.s_addr;
        m_haveVideoPeer = false;
        m_clientName.clear();
        m_appUpdateState.clear();
        m_status = { -1.0f, 0, {}, { -1.0f, -1.0f }, 0.0f, 0.0f, 0.0f };
    }
    Log("network: headset connected from %s", IpToString(from.sin_addr.s_addr).c_str());
}

void NetworkServer::DropClient(const char* reason)
{
    {
        std::lock_guard l(m_controlSendMutex); // (other threads send on it)
        CloseSocket(m_client);
    }
    m_hasClient = false;
    std::string name;
    uint32_t ip;
    {
        std::lock_guard l(m_peerMutex);
        ip = m_clientIp;
        name = m_clientName;
        m_clientIp = 0;
        m_haveVideoPeer = false;
    }
    {
        std::lock_guard l(m_sendMutex); // (nothing of this session goes to the next headset)
        for (OutFrame& f : m_sendQueue)
            m_spare.push_back(std::move(f.data));
        m_sendQueue.clear();
        m_awaitKeyframe = false;
    }
    if (const uint32_t skipped = m_logSkipped.exchange(0))
        Log("headset: (%u lines skipped: it logged too fast)", skipped);
    Log("network: headset %s (%s) disconnected: %s", name.empty() ? "?" : name.c_str(),
        IpToString(ip).c_str(), reason);
    if (m_cb.onDisconnect)
        m_cb.onDisconnect();
}

bool NetworkServer::ReadFromClient()
{
    uint8_t buf[4096];
    const int n = recv(m_client, reinterpret_cast<char*>(buf), sizeof(buf), 0);
    if (n <= 0)
        return false;
    m_rxBuffer.insert(m_rxBuffer.end(), buf, buf + n);

    size_t offset = 0;
    while (m_client != INVALID_SOCKET && m_rxBuffer.size() - offset >= sizeof(proto::ControlHeader)) { // (a message can drop it)
        proto::ControlHeader h;
        std::memcpy(&h, m_rxBuffer.data() + offset, sizeof(h));
        if (h.size > 64 * 1024)
            return false; // garbage; drop the connection rather than buffer forever
        if (m_rxBuffer.size() - offset < sizeof(h) + h.size)
            break;
        HandleControlMessage(static_cast<proto::ControlType>(h.type), m_rxBuffer.data() + offset + sizeof(h), h.size);
        offset += sizeof(h) + h.size;
    }
    m_rxBuffer.erase(m_rxBuffer.begin(), m_rxBuffer.begin() + static_cast<ptrdiff_t>(offset));
    return m_client != INVALID_SOCKET;
}

void NetworkServer::HandleControlMessage(proto::ControlType type, const uint8_t* payload, uint32_t size)
{
    switch (type) {
    case proto::ControlType::Hello: {
        // Version 10 and older Hellos are 116 bytes (no app version: can't update themselves).
        constexpr uint32_t kOldHelloSize = offsetof(proto::Hello, appVersionCode);
        if (size < kOldHelloSize) {
            DropClient("short Hello");
            return;
        }
        proto::Hello hello{};
        std::memcpy(&hello, payload, std::min<size_t>(size, sizeof(hello)));
        hello.deviceName[sizeof(hello.deviceName) - 1] = '\0';
        if (hello.version != proto::kVersion) {
            Log("network: headset speaks protocol %u, PC speaks %u (its app: %u)", hello.version, proto::kVersion,
                hello.appVersionCode);
            // The one thing a headset of another version gets: a newer app, if it can take one.
            MaybeSendAppUpdate(hello.appVersionCode, hello.pendingUpdateCode, true);
            DropClient("protocol version mismatch");
            return;
        }
        {
            std::lock_guard l(m_peerMutex);
            m_clientName = hello.deviceName;
        }
        Log("network: hello from '%s': %ux%u per eye @ %.0f Hz, IPD %.1f mm, app %u", hello.deviceName,
            hello.eyeWidth, hello.eyeHeight, hello.refreshRate, hello.ipdMeters * 1000.0f, hello.appVersionCode);
        m_logBudget = kHeadsetLogBurst; // room for its startup lines (and a crashed run's last lines)
        m_logBudgetAt = VsyncClock::Now();
        m_logSkipped = 0;
        if (m_cb.onHello)
            m_cb.onHello(hello);
        proto::StreamConfig config;
        proto::HeadsetSettings headset;
        {
            std::lock_guard l(m_configMutex);
            config = m_config;
            headset = m_headsetSettings;
        }
        SendControl(proto::ControlType::StreamConfig, &config, sizeof(config));
        SendControl(proto::ControlType::HeadsetSettings, &headset, sizeof(headset));
        m_hasClient = true;
        // A newer app goes along now; the headset installs it once the app is left.
        MaybeSendAppUpdate(hello.appVersionCode, hello.pendingUpdateCode, false);
        break;
    }
    case proto::ControlType::HeadsetStatus: {
        if (size < sizeof(proto::HeadsetStatus))
            return;
        proto::HeadsetStatus status;
        std::memcpy(&status, payload, sizeof(status));
        {
            std::lock_guard l(m_peerMutex);
            m_status = status;
        }
        if (m_cb.onStatus)
            m_cb.onStatus(status);
        break;
    }
    case proto::ControlType::HeadsetPerf: {
        if (size < sizeof(proto::HeadsetPerf))
            return;
        std::lock_guard l(m_peerMutex);
        std::memcpy(&m_perf, payload, sizeof(m_perf));
        m_perfTime = VsyncClock::Now();
        m_hsDroppedTotal += m_perf.droppedFrames; // repeats since the last report

        break;
    }
    case proto::ControlType::StreamFeedback: {
        if (size < sizeof(proto::StreamFeedback))
            return;
        proto::StreamFeedback fb;
        std::memcpy(&fb, payload, sizeof(fb));
        if (m_cb.onFeedback)
            m_cb.onFeedback(fb);
        break;
    }
    case proto::ControlType::RequestKeyframe:
        if (m_cb.onKeyframeRequest)
            m_cb.onKeyframeRequest();
        break;
    case proto::ControlType::Ping: {
        if (size < sizeof(proto::PingPayload))
            return;
        proto::PingPayload ping;
        std::memcpy(&ping, payload, sizeof(ping));
        proto::PongPayload pong{ ping.senderTimeUs, NowMicros() };
        SendControl(proto::ControlType::Pong, &pong, sizeof(pong));
        break;
    }
    case proto::ControlType::HeadsetLog:
        LogHeadsetLine(payload, size);
        break;
    default:
        break; // unknown messages are ignored so newer headsets can add some
    }
}

// One line of the headset app's own log into vrserver.txt, as "headset: ...". Budget: a burst at
// connect, then 2 lines a second on average; lines over it are counted and reported.
void NetworkServer::LogHeadsetLine(const uint8_t* payload, uint32_t size)
{
    if (size < sizeof(proto::HeadsetLogLine))
        return;
    proto::HeadsetLogLine line;
    std::memcpy(&line, payload, sizeof(line));
    const double now = VsyncClock::Now();
    m_logBudget = std::min(kHeadsetLogBurst, m_logBudget + (now - m_logBudgetAt) * kHeadsetLogPerSecond);
    m_logBudgetAt = now;
    if (m_logBudget < 1.0) {
        ++m_logSkipped;
        return;
    }
    m_logBudget -= 1.0;
    if (const uint32_t skipped = m_logSkipped.exchange(0))
        Log("headset: (%u lines skipped: it logged too fast)", skipped);

    char text[proto::kHeadsetLogMaxText + 1];
    const uint32_t n = std::min<uint32_t>(size - sizeof(line), proto::kHeadsetLogMaxText);
    for (uint32_t i = 0; i < n; ++i) {
        const char c = static_cast<char>(payload[sizeof(line) + i]);
        text[i] = (c >= 0 && c < 32) ? ' ' : c; // (no line breaks or control characters in the log)
    }
    text[n] = '\0';
    const char* level = line.level >= 3 ? "ERROR: " : line.level == 2 ? "warning: " : "";
    if (line.flags & proto::HeadsetLogPreviousRun)
        Log("headset (previous run): %s%s", level, text);
    else if (line.ageMs >= 2000)
        Log("headset: %s%s (%.0f s ago)", level, text, line.ageMs / 1000.0);
    else
        Log("headset: %s%s", level, text);
}

bool NetworkServer::SendControl(proto::ControlType type, const void* payload, uint32_t size)
{
    std::lock_guard l(m_controlSendMutex);
    if (m_client == INVALID_SOCKET)
        return false;
    std::vector<uint8_t> msg(sizeof(proto::ControlHeader) + size);
    proto::ControlHeader h{ static_cast<uint16_t>(type), 0, size };
    std::memcpy(msg.data(), &h, sizeof(h));
    if (size)
        std::memcpy(msg.data() + sizeof(h), payload, size);
    const bool sent = send(m_client, reinterpret_cast<const char*>(msg.data()), static_cast<int>(msg.size()), 0) ==
                      static_cast<int>(msg.size());
    if (!sent)
        m_sendFailed = true; // the control thread drops the connection: the headset can't make sense of the rest
    return sent;
}

// ---------------------------------------------------------------- stream

void NetworkServer::StreamThread()
{
    // Head and controller poses arrive here: a late wake-up is tracking latency.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    SetThreadDescription(GetCurrentThread(), L"FragmentsVR tracking receive");
    uint8_t buf[2048];
    while (m_running) {
        sockaddr_in from{};
        int fromLen = sizeof(from);
        const int n = recvfrom(m_streamSocket, reinterpret_cast<char*>(buf), sizeof(buf), 0,
            reinterpret_cast<sockaddr*>(&from), &fromLen);
        if (n <= 0)
            continue;

        if (buf[0] == static_cast<uint8_t>(proto::StreamType::Mic) && n >= static_cast<int>(sizeof(proto::AudioPacketHeader))) {
            {
                std::lock_guard l(m_peerMutex);
                if (m_clientIp == 0 || from.sin_addr.s_addr != m_clientIp)
                    continue;
            }
            proto::AudioPacketHeader h;
            std::memcpy(&h, buf, sizeof(h));
            const size_t bytes = static_cast<size_t>(h.frames) * h.channels * sizeof(int16_t);
            if (h.channels >= 1 && h.channels <= 2 && sizeof(h) + bytes <= static_cast<size_t>(n) && m_cb.onMic) {
                // Copy out so the samples are properly aligned for int16 access.
                int16_t samples[proto::kMaxAudioBytes / sizeof(int16_t)];
                if (bytes <= sizeof(samples)) {
                    std::memcpy(samples, buf + sizeof(h), bytes);
                    m_cb.onMic(h, samples);
                }
            }
            continue;
        }

        if (buf[0] == static_cast<uint8_t>(proto::StreamType::Face) && n >= static_cast<int>(sizeof(proto::FacePacket))) {
            {
                std::lock_guard l(m_peerMutex);
                if (m_clientIp == 0 || from.sin_addr.s_addr != m_clientIp)
                    continue;
            }
            proto::FacePacket face;
            std::memcpy(&face, buf, sizeof(face));
            if (m_cb.onFace)
                m_cb.onFace(face);
            continue;
        }

        if (n < static_cast<int>(sizeof(proto::TrackingPacket)) ||
            buf[0] != static_cast<uint8_t>(proto::StreamType::Tracking))
            continue;

        bool newPeer = false;
        {
            std::lock_guard l(m_peerMutex);
            if (m_clientIp == 0 || from.sin_addr.s_addr != m_clientIp)
                continue; // not our session's headset
            if (!m_haveVideoPeer || m_videoPeer.sin_port != from.sin_port) {
                m_videoPeer = from;
                m_haveVideoPeer = true;
                newPeer = true;
            }
        }
        if (newPeer) {
            Log("network: streaming video to %s:%u", IpToString(from.sin_addr.s_addr).c_str(), ntohs(from.sin_port));
            if (m_cb.onKeyframeRequest)
                m_cb.onKeyframeRequest(); // a fresh receiver needs a keyframe to start decoding
        }

        proto::TrackingPacket packet;
        std::memcpy(&packet, buf, sizeof(packet));
        ++m_trackingReceived;
        if (m_cb.onTracking)
            m_cb.onTracking(packet);
    }
}

void NetworkServer::SendFrame(const EncodedFrame& frame)
{
    if (!m_running || frame.data.empty())
        return;
    {
        std::lock_guard l(m_peerMutex);
        if (!m_haveVideoPeer)
            return;
    }
    bool askKeyframe = false;
    {
        std::lock_guard l(m_sendMutex);
        // Three frames waiting: the network can't keep up. Start over from a keyframe rather than
        // fall further behind (the ones left out would break the picture until then anyway). They
        // already have their numbers, so the headset sees the gap: it waits for the keyframe instead
        // of decoding a broken picture, and counts them as lost (auto bitrate).
        if (m_sendQueue.size() >= 3) {
            for (OutFrame& f : m_sendQueue)
                m_spare.push_back(std::move(f.data));
            m_framesDropped += m_sendQueue.size();
            m_sendQueue.clear();
            m_awaitKeyframe = true;
            m_awaitSkipped = 0;
            askKeyframe = !frame.isKeyframe;
        }
        if (m_awaitKeyframe && !frame.isKeyframe) {
            // Until the keyframe comes, the encoder's other frames refer to ones the headset never got.
            ++m_frameIndex; // (a gap, as above)
            ++m_framesDropped;
            if (++m_awaitSkipped % 10 == 0)
                askKeyframe = true; // (in case that request went nowhere)
        } else {
            m_awaitKeyframe = false;
            OutFrame f;
            if (!m_spare.empty()) {
                f.data = std::move(m_spare.back());
                m_spare.pop_back();
            }
            f.data.assign(frame.data.begin(), frame.data.end());
            f.index = m_frameIndex++; // numbered here, in encode order (the sender may lag behind)
            f.keyframe = frame.isKeyframe;
            f.trackingTimeUs = frame.trackingTimeUs;
            std::memcpy(f.foveaCenter, frame.foveaCenter, sizeof(f.foveaCenter));
            f.queuedAt = VsyncClock::Now();
            m_sendQueue.push_back(std::move(f));
        }
    }
    m_sendCv.notify_one();
    if (askKeyframe && m_cb.onKeyframeRequest)
        m_cb.onKeyframeRequest();
}

// Sends datagrams [first, first + count) of a frame laid out in `wire` (each sizeof header +
// kMaxVideoPayload bytes, the frame's last one `lastSize`). With UDP send offload, one call hands
// Windows up to ~64 KB and it cuts them into datagrams; otherwise one sendto each.
void NetworkServer::SendDatagrams(const sockaddr_in& peer, const uint8_t* wire, uint32_t first, uint32_t count, uint32_t lastSize)
{
    constexpr uint32_t kFull = sizeof(proto::VideoPacketHeader) + proto::kMaxVideoPayload;
    const SOCKET s = m_streamSocket;
    const uint8_t* p = wire + static_cast<size_t>(first) * kFull;
    const size_t bytes = static_cast<size_t>(count - 1) * kFull + lastSize;
    if (m_offload && count > 1) {
        WSABUF buf{ static_cast<ULONG>(bytes), reinterpret_cast<CHAR*>(const_cast<uint8_t*>(p)) };
        char control[WSA_CMSG_SPACE(sizeof(DWORD))] = {};
        WSAMSG msg{};
        msg.name = reinterpret_cast<LPSOCKADDR>(const_cast<sockaddr_in*>(&peer));
        msg.namelen = sizeof(peer);
        msg.lpBuffers = &buf;
        msg.dwBufferCount = 1;
        msg.Control.buf = control;
        msg.Control.len = sizeof(control);
        WSACMSGHDR* c = WSA_CMSG_FIRSTHDR(&msg);
        c->cmsg_level = IPPROTO_UDP;
        c->cmsg_type = UDP_SEND_MSG_SIZE;
        c->cmsg_len = WSA_CMSG_LEN(sizeof(DWORD));
        const DWORD segment = kFull;
        std::memcpy(WSA_CMSG_DATA(c), &segment, sizeof(segment));
        DWORD sent = 0;
        if (WSASendMsg(s, &msg, 0, &sent, nullptr, nullptr) == 0 && sent == bytes) {
            m_offloadWorked = true;
            return;
        }
        const int err = WSAGetLastError();
        // Only "not supported" answers turn offload off; anything else (no buffers, the Wi-Fi briefly gone)
        // is an ordinary send error.
        if (m_offloadWorked || (err != WSAEINVAL && err != WSAEOPNOTSUPP && err != WSAENOPROTOOPT && err != WSAEMSGSIZE)) {
            m_sendErrors += count;
            return;
        }
        // Never worked (an older Windows, or a network driver that refuses): one datagram per call from now on.
        m_offload = false;
        Log("network: UDP send offload unavailable (error %d): sending one datagram per call", err);
    }
    for (uint32_t i = 0; i < count; ++i) {
        const int len = static_cast<int>(i + 1 == count ? lastSize : kFull);
        if (sendto(s, reinterpret_cast<const char*>(p + static_cast<size_t>(i) * kFull), len, 0, reinterpret_cast<const sockaddr*>(&peer),
                sizeof(peer)) != len)
            ++m_sendErrors;
    }
}

// Sends each queued frame: its datagrams in a few batches spread over m_pacingPct of the frame
// interval, so the Wi-Fi access point gets a steadier stream instead of the whole frame in one burst
// (a common cause of lost packets). A frame waiting behind it ends the spreading early.
void NetworkServer::SendThread()
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST); // (its waits between batches must end on time)
    SetThreadDescription(GetCurrentThread(), L"FragmentsVR video send");
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    constexpr uint32_t kFull = sizeof(proto::VideoPacketHeader) + proto::kMaxVideoPayload;
    constexpr uint32_t kMaxBatch = 63 * 1024 / kFull; // datagrams per offloaded call (under 64 KB)
    double interval = 1.0 / 90.0, lastQueued = 0;      // between frames, smoothed
    OutFrame f;
    while (m_running) {
        {
            std::unique_lock l(m_sendMutex);
            m_sendCv.wait(l, [&] { return !m_running || !m_sendQueue.empty(); });
            if (!m_running)
                break;
            if (!f.data.empty() || f.data.capacity())
                m_spare.push_back(std::move(f.data));
            f = std::move(m_sendQueue.front());
            m_sendQueue.pop_front();
        }
        if (lastQueued > 0)
            interval += (std::clamp(f.queuedAt - lastQueued, 0.004, 0.034) - interval) * 0.1;
        lastQueued = f.queuedAt;

        sockaddr_in peer;
        {
            std::lock_guard l(m_peerMutex);
            if (!m_haveVideoPeer || m_streamSocket == INVALID_SOCKET)
                continue;
            peer = m_videoPeer;
        }
        const uint32_t size = static_cast<uint32_t>(f.data.size());
        const uint32_t count = (size + proto::kMaxVideoPayload - 1) / proto::kMaxVideoPayload;
        if (count == 0 || count > 0xFFFF)
            continue;

        // Lay the datagrams out back to back: header + payload each.
        proto::VideoPacketHeader h{};
        h.type = static_cast<uint8_t>(proto::StreamType::Video);
        h.flags = f.keyframe ? proto::VideoFlagKeyframe : 0;
        h.packetCount = static_cast<uint16_t>(count);
        h.frameIndex = f.index;
        h.frameSize = size;
        h.trackingTimeUs = f.trackingTimeUs;
        std::memcpy(h.foveaCenter, f.foveaCenter, sizeof(h.foveaCenter));
        m_wire.resize(static_cast<size_t>(count) * kFull);
        uint32_t lastSize = kFull;
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t offset = i * proto::kMaxVideoPayload;
            const uint32_t chunk = std::min(proto::kMaxVideoPayload, size - offset);
            h.packetIndex = static_cast<uint16_t>(i);
            uint8_t* out = m_wire.data() + static_cast<size_t>(i) * kFull;
            std::memcpy(out, &h, sizeof(h));
            std::memcpy(out + sizeof(h), f.data.data() + offset, chunk);
            lastSize = static_cast<uint32_t>(sizeof(h) + chunk);
        }

        // Batches: at least ~0.5 ms apart (what the timer can do), at most kMaxBatch datagrams each.
        // (an interval past ~14 ms is a stall or a dropped frame, not the frame rate: no longer windows)
        const double window = m_pacingPct / 100.0 * std::min(interval, 0.014);
        uint32_t batches = std::max<uint32_t>(1, std::min<uint32_t>((count + 15) / 16, static_cast<uint32_t>(window / 0.0005)));
        batches = std::max(batches, (count + kMaxBatch - 1) / kMaxBatch);
        const uint32_t per = (count + batches - 1) / batches;
        const double start = VsyncClock::Now();
        for (uint32_t first = 0, b = 0; first < count; first += per, ++b) {
            if (b > 0 && window > 0 && timer) {
                bool behind;
                {
                    std::lock_guard l(m_sendMutex);
                    behind = !m_sendQueue.empty();
                }
                const double wait = start + window * b / batches - VsyncClock::Now();
                if (!behind && wait > 0.0002) {
                    LARGE_INTEGER due;
                    due.QuadPart = -static_cast<LONGLONG>(wait * 1e7);
                    if (SetWaitableTimerEx(timer, &due, 0, nullptr, nullptr, nullptr, 0))
                        WaitForSingleObject(timer, 50);
                }
            }
            const uint32_t n = std::min(per, count - first);
            SendDatagrams(peer, m_wire.data(), first, n, first + n == count ? lastSize : kFull);
        }
        ++m_framesSent;
        m_packetsSent += count;
        m_bytesSent += size;
    }
    if (timer)
        CloseHandle(timer);
}

std::string NetworkServer::SendInfo() const
{
    return "pacing " + std::to_string(m_pacingPct.load()) + "%, send offload " + (m_offload ? "on" : "off") +
           ", frames dropped (network behind) " + std::to_string(m_framesDropped.load());
}

NetworkServer::Rates NetworkServer::TakeRates()
{
    std::lock_guard l(m_statsMutex);
    const double now = VsyncClock::Now();
    if (m_haveRates && now - m_statsStart < 0.25) // (asked twice at once: both get the same numbers)
        return m_lastRates;
    const double elapsed = std::max(now - m_statsStart, 0.001);
    m_statsStart = now;
    Rates r;
    r.fps = m_framesSent.exchange(0) / elapsed;
    r.mbps = m_bytesSent.exchange(0) * 8.0 / elapsed / 1e6;
    r.packetsPerSec = m_packetsSent.exchange(0) / elapsed;
    r.trackingHz = m_trackingReceived.exchange(0) / elapsed;
    r.errors = m_sendErrors.exchange(0);
    m_lastRates = r;
    m_haveRates = true;
    return r;
}

std::string NetworkServer::StatsLines()
{
    const double now = VsyncClock::Now();
    const Rates rates = TakeRates();
    std::string name;
    uint32_t ip;
    bool streaming;
    proto::HeadsetStatus status;
    proto::HeadsetPerf perf;
    bool perfFresh;
    uint64_t hsDroppedTotal;
    std::string appUpdate;
    {
        std::lock_guard l(m_peerMutex);
        perf = m_perf;
        hsDroppedTotal = m_hsDroppedTotal;
        perfFresh = m_perfTime >= 0 && now - m_perfTime < 3.0;
        appUpdate = m_appUpdateState;
        name = m_clientName;
        ip = m_clientIp;
        streaming = m_haveVideoPeer;
        status = m_status;
    }
    char b[640];
    snprintf(b, sizeof(b),
        "connected=%d\nstreaming=%d\nheadset=%s\nheadsetIp=%s\nsendFps=%.1f\nmbps=%.1f\ntrackingHz=%.0f\nsendErrors=%llu\n"
        "headsetBattery=%.0f\nheadsetCharging=%d\nwifiLinkMbps=%.0f\nwifiMhz=%.0f\nwifiRssi=%.0f\n",
        ip != 0 ? 1 : 0, streaming ? 1 : 0, name.c_str(), ip ? IpToString(ip).c_str() : "", rates.fps,
        rates.mbps, rates.trackingHz, static_cast<unsigned long long>(rates.errors),
        ip != 0 && status.headsetBattery >= 0 ? status.headsetBattery * 100.0f : -1.0f, status.headsetCharging ? 1 : 0,
        ip != 0 ? status.wifiLinkMbps : 0.0f, ip != 0 ? status.wifiFrequencyMhz : 0.0f, ip != 0 ? status.wifiRssiDbm : 0.0f);
    // The headset's own load (HeadsetPerf, ~1/s): left out when it stopped coming (older app,
    // disconnected, or our app in the background).
    char hp[512] = "";
    if (ip != 0 && perfFresh)
        snprintf(hp, sizeof(hp),
            "hsDisplayHz=%.0f\nhsAppFps=%.1f\nhsVideoFps=%.1f\nhsAppGpuMs=%.2f\nhsAppCpuMs=%.2f\nhsCompGpuMs=%.2f\n"
            "hsGpuPct=%.1f\nhsCpuPct=%.1f\nhsDecodeMs=%.1f\nhsPoseAgeMs=%.1f\nhsDropped=%u\n",
            perf.displayHz, perf.appFps, perf.videoFps, perf.appGpuMs, perf.appCpuMs, perf.compositorGpuMs, perf.gpuPercent,
            perf.cpuPercent, perf.decodeMs, perf.poseAgeMs, perf.droppedFrames);
    // The Quest app update this PC carries, and how sending it went (sending / sent <code> / failed).
    // Since the driver started (the watch's "Dropped" adds these up).
    const std::string totals = "hsDroppedTotal=" + std::to_string(hsDroppedTotal) + "\n";
    return std::string(b) + hp + totals + "questAppVersion=" + std::to_string(m_appVersionCode) + "\nquestAppUpdate=" + appUpdate + "\n" + QuestAppLines();
}

std::string NetworkServer::QuestAppLines() const
{
    // Probes from a mismatched app in the last 5 s: what the panel (and its desktop notice) should
    // say. Also while another headset is connected: a connected app speaks this version, so these
    // come from a second headset. No side effects: polled on its own, the panel's "stats" isn't.
    const double now = VsyncClock::Now();
    const bool needsUsb = m_lastPreUpdateProbe.load() > 0 && now - m_lastPreUpdateProbe.load() < 5.0;
    const bool pcOlder = m_lastNewerProbe.load() > 0 && now - m_lastNewerProbe.load() < 5.0;
    return std::string("questAppNeedsUsb=") + (needsUsb ? "1" : "0") + "\nquestAppNewer=" + (pcOlder ? "1" : "0") + "\n";
}

std::string NetworkServer::StatusLine()
{
    const Rates rates = TakeRates();

    std::string name;
    uint32_t ip;
    bool streaming;
    {
        std::lock_guard l(m_peerMutex);
        name = m_clientName;
        ip = m_clientIp;
        streaming = m_haveVideoPeer;
    }
    if (ip == 0)
        return "network: no headset connected";

    char line[256];
    snprintf(line, sizeof(line),
        "network: '%s' at %s, %s, sent %.1f fps / %.1f Mbps / %.0f pkt/s (%llu errors), tracking %.0f Hz",
        name.empty() ? "?" : name.c_str(), IpToString(ip).c_str(), streaming ? "streaming" : "waiting for tracking",
        rates.fps, rates.mbps, rates.packetsPerSec, static_cast<unsigned long long>(rates.errors), rates.trackingHz);
    return std::string(line) + "; " + SendInfo();
}

} // namespace fvr
