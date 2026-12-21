#include "net_client.h"

#include "app_log.h"

#include <algorithm>

#include "common.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace fvr {

namespace {

// No real frame comes near this (a 4K keyframe at the top bitrate is a few MB).
constexpr uint32_t kMaxFrameBytes = 32u << 20;

std::string IpString(uint32_t ipNetworkOrder)
{
    char buf[INET_ADDRSTRLEN]{};
    in_addr a{};
    a.s_addr = ipNetworkOrder;
    inet_ntop(AF_INET, &a, buf, sizeof(buf));
    return buf;
}

void CloseFd(int& fd)
{
    if (fd >= 0) {
        close(fd);
        fd = -1;
    }
}

} // namespace

void NetClient::Start(const proto::Hello& hello, FrameHandler onFrame, HapticHandler onHaptic)
{
    m_hello = hello;
    m_onFrame = std::move(onFrame);
    m_onHaptic = std::move(onHaptic);
    {
        std::lock_guard l(m_outMutex);
        m_wake = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    }
    m_running = true;
    m_thread = std::thread(&NetClient::ThreadMain, this);
}

void NetClient::Stop()
{
    m_running = false;
    if (m_thread.joinable())
        m_thread.join();
    CloseSockets();
    std::lock_guard l(m_outMutex); // (the decoder can still be asking for a keyframe: never write to a closed fd)
    CloseFd(m_wake);
}

bool NetClient::GetStreamConfig(proto::StreamConfig* out)
{
    std::lock_guard l(m_mutex);
    if (!m_haveConfig)
        return false;
    *out = m_config;
    return true;
}

void NetClient::CloseSockets()
{
    std::lock_guard l(m_mutex);
    CloseFd(m_tcp);
    CloseFd(m_udp);
    m_haveConfig = false;
    m_pcIp = 0;
}

void NetClient::ThreadMain()
{
    while (m_running) {
        m_state = State::Searching;
        uint32_t ip = 0;
        uint16_t controlPort = 0, streamPort = 0;
        bool sameVersion = true;
        if (!Discover(&ip, &controlPort, &streamPort, &sameVersion))
            continue;
        RunSession(ip, controlPort, streamPort, !sameVersion);
        CloseSockets();
        m_state = State::Searching;
        // A PC of another version has nothing more for us (it sent an update if it had one):
        // ask again now and then, not twice a second.
        for (int i = 0; m_running && i < (sameVersion ? 1 : 20); ++i)
            usleep(500 * 1000);
    }
}

// Broadcasts a probe once a second until a PC answers (or we're stopped).
bool NetClient::Discover(uint32_t* pcIp, uint16_t* controlPort, uint16_t* streamPort, bool* sameVersion)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0)
        return false;
    int yes = 1;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
    timeval tv{ 0, 250 * 1000 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    proto::DiscoveryProbe probe{};
    std::memcpy(probe.magic, proto::kProbeMagic, 4);
    probe.version = proto::kVersion;
    sockaddr_in bcast{};
    bcast.sin_family = AF_INET;
    bcast.sin_port = htons(proto::kDiscoveryPort);
    bcast.sin_addr.s_addr = htonl(INADDR_BROADCAST);

    bool found = false;
    uint64_t lastProbe = 0;
    while (m_running && !found) {
        const uint64_t now = NowUs();
        if (now - lastProbe > 1000000) {
            sendto(s, &probe, sizeof(probe), 0, reinterpret_cast<sockaddr*>(&bcast), sizeof(bcast));
            lastProbe = now;
        }
        proto::DiscoveryAnnounce reply{};
        sockaddr_in from{};
        socklen_t fromLen = sizeof(from);
        const ssize_t n = recvfrom(s, &reply, sizeof(reply), 0, reinterpret_cast<sockaddr*>(&from), &fromLen);
        if (n != static_cast<ssize_t>(sizeof(reply)) || std::memcmp(reply.magic, proto::kAnnounceMagic, 4) != 0)
            continue;
        reply.hostName[sizeof(reply.hostName) - 1] = '\0';
        // Another protocol version: still connect, only to take a newer app if the PC has one.
        *sameVersion = reply.version == proto::kVersion;
        if (!*sameVersion)
            LOGW("PC '%s' speaks protocol %u, we speak %u: only an app update can come from it", reply.hostName,
                reply.version, proto::kVersion);
        *pcIp = from.sin_addr.s_addr;
        *controlPort = reply.controlPort;
        *streamPort = reply.streamPort;
        LOGI("found PC '%s' at %s", reply.hostName, IpString(*pcIp).c_str());
        found = true;
    }
    close(s);
    return found;
}

bool NetClient::SendControl(proto::ControlType type, const void* payload, uint32_t size)
{
    if (size > 256)
        return false; // (queued while no session runs: cleared when the next one starts)
    proto::ControlHeader h{ static_cast<uint16_t>(type), 0, size };
    {
        std::lock_guard l(m_outMutex);
        if (m_out.size() > 64 * 1024)
            return false; // the link has been stuck for a while: these would be stale anyway
        const uint8_t* hb = reinterpret_cast<const uint8_t*>(&h);
        m_out.insert(m_out.end(), hb, hb + sizeof(h));
        if (size)
            m_out.insert(m_out.end(), static_cast<const uint8_t*>(payload), static_cast<const uint8_t*>(payload) + size);
        if (m_wake >= 0) {
            const uint64_t one = 1;
            (void)!write(m_wake, &one, sizeof(one));
        }
    }
    return true;
}

bool NetClient::SendControlNow(const uint8_t* bytes, size_t size)
{
    // Never waits: a stalled Wi-Fi link must not stop this thread from taking in video and audio.
    // Whatever the socket can't take now goes out when poll says it can (messages stay whole and in order).
    if (m_txPending.size() + size > 1024 * 1024)
        return false; // stuck for a long while: start over
    m_txPending.insert(m_txPending.end(), bytes, bytes + size);
    return SendPending();
}

bool NetClient::SendPending()
{
    size_t sent = 0;
    while (sent < m_txPending.size()) {
        const ssize_t n = send(m_tcp, m_txPending.data() + sent, m_txPending.size() - sent, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n > 0) {
            sent += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
            break;
        return false; // the connection is gone
    }
    m_txPending.erase(m_txPending.begin(), m_txPending.begin() + static_cast<ptrdiff_t>(sent));
    const uint64_t now = NowUs();
    if (m_txPending.empty() || sent > 0)
        m_txStuckSinceUs = now;
    // Nothing taken for 3 s (what the blocking send used to wait at most): the link is gone in all but name.
    return m_txPending.empty() || now - m_txStuckSinceUs < 3000000;
}

bool NetClient::FlushControl()
{
    m_outSending.clear();
    {
        std::lock_guard l(m_outMutex);
        m_outSending.swap(m_out);
    }
    if (!m_outSending.empty())
        return SendControlNow(m_outSending.data(), m_outSending.size());
    return m_txPending.empty() || SendPending();
}

void NetClient::SendTracking(const proto::TrackingPacket& packet)
{
    std::lock_guard l(m_mutex);
    if (m_udp < 0 || m_pcIp == 0)
        return;
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = m_pcIp;
    to.sin_port = htons(m_pcStreamPort);
    sendto(m_udp, &packet, sizeof(packet), MSG_DONTWAIT, reinterpret_cast<sockaddr*>(&to), sizeof(to)); // (never wait: render thread)
}

void NetClient::SendFace(const proto::FacePacket& packet)
{
    // Same path as the microphone: one datagram to the PC's stream port.
    SendMic(reinterpret_cast<const uint8_t*>(&packet), sizeof(packet));
}

void NetClient::SendMic(const uint8_t* packet, size_t size)
{
    std::lock_guard l(m_mutex);
    if (m_udp < 0 || m_pcIp == 0 || m_state.load() != State::Connected)
        return;
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = m_pcIp;
    to.sin_port = htons(m_pcStreamPort);
    sendto(m_udp, packet, size, MSG_DONTWAIT, reinterpret_cast<sockaddr*>(&to), sizeof(to));
}

void NetClient::HandleAudioPacket(const uint8_t* data, int size)
{
    if (size < static_cast<int>(sizeof(proto::AudioPacketHeader)) || !m_onAudio)
        return;
    proto::AudioPacketHeader h;
    std::memcpy(&h, data, sizeof(h));
    const size_t bytes = static_cast<size_t>(h.frames) * h.channels * sizeof(int16_t);
    if (h.channels == 0 || h.channels > 2 || sizeof(h) + bytes > static_cast<size_t>(size) || bytes > proto::kMaxAudioBytes)
        return;
    int16_t samples[proto::kMaxAudioBytes / sizeof(int16_t)];
    std::memcpy(samples, data + sizeof(h), bytes); // aligned copy
    m_onAudio(h, samples);
}

proto::HeadsetSettings NetClient::Settings()
{
    std::lock_guard l(m_settingsMutex);
    return m_settings;
}

void NetClient::SendStatus(const proto::HeadsetStatus& status)
{
    if (m_state.load() != State::Searching)
        SendControl(proto::ControlType::HeadsetStatus, &status, sizeof(status));
}

void NetClient::SendPerf(const proto::HeadsetPerf& perf)
{
    if (m_state.load() == State::Connected)
        SendControl(proto::ControlType::HeadsetPerf, &perf, sizeof(perf));
}

void NetClient::ForwardLog()
{
    if (LogLastSeq() <= m_logSent)
        return;
    std::vector<LogEntry> lines;
    LogTake(m_logSent, 50, &lines); // (more next time round: the loop runs at least every 100 ms)
    const uint64_t now = NowUs();
    std::vector<uint8_t> bytes;
    for (const LogEntry& e : lines) {
        m_logSent = e.seq;
        const uint32_t textSize = static_cast<uint32_t>(std::min<size_t>(e.text.size(), proto::kHeadsetLogMaxText));
        const proto::ControlHeader h{ static_cast<uint16_t>(proto::ControlType::HeadsetLog), 0,
            static_cast<uint32_t>(sizeof(proto::HeadsetLogLine) + textSize) };
        const uint64_t ageMs = e.timeUs && now > e.timeUs ? (now - e.timeUs) / 1000 : 0;
        const proto::HeadsetLogLine line{ e.level, e.flags, 0, static_cast<uint32_t>(std::min<uint64_t>(ageMs, 0xFFFFFFFFu)) };
        const uint8_t* hb = reinterpret_cast<const uint8_t*>(&h);
        const uint8_t* lb = reinterpret_cast<const uint8_t*>(&line);
        bytes.insert(bytes.end(), hb, hb + sizeof(h));
        bytes.insert(bytes.end(), lb, lb + sizeof(line));
        bytes.insert(bytes.end(), e.text.begin(), e.text.begin() + textSize);
    }
    if (!bytes.empty())
        SendControlNow(bytes.data(), bytes.size()); // (a stuck link is noticed by FlushControl)
}

void NetClient::RequestKeyframe()
{
    const uint64_t now = NowUs();
    if (now - m_lastKeyframeRequestUs < 100000)
        return; // one request per 100 ms is plenty
    m_lastKeyframeRequestUs = now;
    SendControl(proto::ControlType::RequestKeyframe, nullptr, 0);
}

uint32_t NetClient::PendingUpdateCode() const
{
    if (m_updateDir.empty() || access((m_updateDir + "/update.apk").c_str(), F_OK) != 0)
        return 0;
    unsigned code = 0;
    if (FILE* f = fopen((m_updateDir + "/update.apk.version").c_str(), "rb")) {
        if (fscanf(f, "%u", &code) != 1)
            code = 0;
        fclose(f);
    }
    return code;
}

// One piece of a newer app from the PC. Pieces come in order; anything else drops the update.
void NetClient::HandleAppUpdate(const uint8_t* data, uint32_t size)
{
    if (m_updateDir.empty() || size < sizeof(proto::AppUpdateChunk))
        return;
    proto::AppUpdateChunk c;
    std::memcpy(&c, data, sizeof(c));
    const uint32_t n = size - static_cast<uint32_t>(sizeof(c));
    const std::string part = m_updateDir + "/update.apk.part";
    auto abandon = [&](const char* why) {
        LOGW("app update %u: %s", c.versionCode, why);
        if (m_updateFile)
            fclose(m_updateFile);
        m_updateFile = nullptr;
        unlink(part.c_str());
        m_receivingUpdate = false;
    };
    if (c.totalSize == 0 || c.totalSize > proto::kAppUpdateMaxSize || c.offset + n > c.totalSize)
        return abandon("bad piece");
    if (c.offset == 0) {
        if (m_updateFile)
            fclose(m_updateFile);
        m_updateFile = fopen(part.c_str(), "wb");
        m_updateNext = 0;
        if (!m_updateFile)
            return abandon("can't write the file");
        m_receivingUpdate = true;
        LOGI("app update %u: receiving %u bytes", c.versionCode, c.totalSize);
    }
    if (!m_updateFile || c.offset != m_updateNext)
        return abandon("piece out of order");
    if (fwrite(data + sizeof(c), 1, n, m_updateFile) != n)
        return abandon("write failed");
    m_updateNext += n;
    if (m_updateNext < c.totalSize)
        return;
    fclose(m_updateFile);
    m_updateFile = nullptr;
    const std::string apk = m_updateDir + "/update.apk";
    if (rename(part.c_str(), apk.c_str()) != 0)
        return abandon("rename failed");
    if (FILE* f = fopen((apk + ".version").c_str(), "wb")) {
        fprintf(f, "%u\n", c.versionCode);
        fclose(f);
    }
    m_receivingUpdate = false;
    const bool required = (c.flags & proto::AppUpdateRequired) != 0;
    LOGI("app update %u: received%s", c.versionCode, required ? " (needed to stream: installing now)" : "");
    if (m_onUpdate)
        m_onUpdate(required);
}

void NetClient::RunSession(uint32_t pcIp, uint16_t controlPort, uint16_t streamPort, bool updateOnly)
{
    int tcp = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = pcIp;
    addr.sin_port = htons(controlPort);
    timeval tv{ 3, 0 };
    setsockopt(tcp, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    if (connect(tcp, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        LOGW("connect to %s:%u failed: %s", IpString(pcIp).c_str(), controlPort, strerror(errno));
        close(tcp);
        return;
    }
    int one = 1;
    setsockopt(tcp, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    fcntl(tcp, F_SETFL, fcntl(tcp, F_GETFL, 0) | O_NONBLOCK); // (sends never wait: SendControlNow)
    m_txPending.clear();
    m_txStuckSinceUs = NowUs();

    int udp = socket(AF_INET, SOCK_DGRAM, 0);
    int rcvbuf = 8 * 1024 * 1024;
    setsockopt(udp, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
    sockaddr_in any{};
    any.sin_family = AF_INET;
    any.sin_addr.s_addr = htonl(INADDR_ANY);
    bind(udp, reinterpret_cast<sockaddr*>(&any), sizeof(any));

    {
        std::lock_guard l(m_mutex);
        m_tcp = tcp;
        m_udp = udp;
        m_pcIp = pcIp;
        m_pcStreamPort = streamPort;
        m_haveConfig = false;
    }
    m_partials.clear();
    m_newestDone = -1;
    m_waitingForKeyframe = true;
    m_statsStartUs = NowUs();
    m_framesOk = m_framesLost = 0;
    m_bytes = 0;

    {
        std::lock_guard l(m_outMutex);
        m_out.clear(); // anything left from the last session
    }
    m_hello.pendingUpdateCode = PendingUpdateCode();
    {
        uint8_t hello[sizeof(proto::ControlHeader) + sizeof(proto::Hello)];
        const proto::ControlHeader h{ static_cast<uint16_t>(proto::ControlType::Hello), 0, sizeof(proto::Hello) };
        std::memcpy(hello, &h, sizeof(h));
        std::memcpy(hello + sizeof(h), &m_hello, sizeof(m_hello));
        SendControlNow(hello, sizeof(hello));
    }
    LOGI("connected to %s, sent hello", IpString(pcIp).c_str());

    std::vector<uint8_t> rx;
    std::vector<uint8_t> dgram(2048);
    std::vector<uint8_t> tcpBuf(64 * 1024); // app updates come in 32 KB pieces
    while (m_running) {
        const short tcpEvents = static_cast<short>(POLLIN | (m_txPending.empty() ? 0 : POLLOUT)); // (POLLOUT: room to send again)
        pollfd fds[3] = { { tcp, tcpEvents, 0 }, { udp, POLLIN, 0 }, { m_wake, POLLIN, 0 } };
        const int ready = poll(fds, m_wake >= 0 ? 3 : 2, 100);
        if (ready < 0 && errno != EINTR)
            break;

        if (fds[0].revents & (POLLERR | POLLHUP)) {
            LOGW("control connection lost");
            break;
        }
        if (fds[0].revents & POLLIN) {
            uint8_t* buf = tcpBuf.data();
            const ssize_t n = recv(tcp, buf, tcpBuf.size(), 0);
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
                continue; // (non-blocking: nothing after all)
            if (n <= 0) {
                LOGW("PC closed the session");
                break;
            }
            if (rx.size() + n > 4u * 1024 * 1024) {
                LOGW("control stream garbled");
                break;
            }
            rx.insert(rx.end(), buf, buf + n);
            size_t off = 0;
            while (rx.size() - off >= sizeof(proto::ControlHeader)) {
                proto::ControlHeader h;
                std::memcpy(&h, rx.data() + off, sizeof(h));
                if (rx.size() - off < sizeof(h) + h.size)
                    break;
                const uint8_t* p = rx.data() + off + sizeof(h);
                const auto type = static_cast<proto::ControlType>(h.type);
                if (type == proto::ControlType::AppUpdate) {
                    HandleAppUpdate(p, h.size);
                } else if (updateOnly) {
                    // another protocol version: nothing else it sends can be trusted to fit
                } else if (type == proto::ControlType::StreamConfig && h.size >= sizeof(proto::StreamConfig)) {
                    std::lock_guard l(m_mutex);
                    std::memcpy(&m_config, p, sizeof(m_config));
                    m_haveConfig = true;
                    LOGI("stream: %ux%u @ %.0f fps, %.0f Mbps", m_config.width, m_config.height, m_config.fps,
                        m_config.bitrateBps / 1e6);
                    m_state = State::Connected;
                } else if (type == proto::ControlType::HeadsetSettings && h.size >= sizeof(proto::HeadsetSettings)) {
                    proto::HeadsetSettings hs;
                    std::memcpy(&hs, p, sizeof(hs));
                    // Clamp to sane ranges: a bad value must not black out the view.
                    hs.sharpening = std::clamp(hs.sharpening, 0.0f, 1.0f);
                    hs.gamma = std::clamp(hs.gamma, 0.25f, 4.0f);
                    hs.brightness = std::clamp(hs.brightness, -0.5f, 0.5f);
                    hs.contrast = std::clamp(hs.contrast, 0.25f, 2.0f);
                    hs.saturation = std::clamp(hs.saturation, 0.0f, 3.0f);
                    if (hs.localDimming > 2)
                        hs.localDimming = 0;
                    if (hs.compositorFilter > 3)
                        hs.compositorFilter = 0;
                    {
                        std::lock_guard l(m_settingsMutex);
                        m_settings = hs;
                    }
                    LOGV("settings: sharpening %.2f, gamma %.2f, brightness %.2f, contrast %.2f, saturation %.2f, local dimming %u",
                        hs.sharpening, hs.gamma, hs.brightness, hs.contrast, hs.saturation, hs.localDimming);
                } else if (type == proto::ControlType::Haptic && h.size >= sizeof(proto::HapticPayload)) {
                    proto::HapticPayload hp;
                    std::memcpy(&hp, p, sizeof(hp));
                    if (m_onHaptic)
                        m_onHaptic(hp);
                } else if (type == proto::ControlType::Pong && h.size >= sizeof(proto::PongPayload)) {
                    proto::PongPayload pong;
                    std::memcpy(&pong, p, sizeof(pong));
                    m_lastRttMs = static_cast<float>(NowUs() - pong.echoedTimeUs) / 1000.0f;
                }
                off += sizeof(h) + h.size;
            }
            rx.erase(rx.begin(), rx.begin() + static_cast<ptrdiff_t>(off));
        }

        // Drain every queued datagram before polling again.
        if (fds[1].revents & POLLIN) {
            for (;;) {
                const ssize_t n = recv(udp, dgram.data(), dgram.size(), MSG_DONTWAIT);
                if (n <= 0)
                    break;
                if (dgram[0] == static_cast<uint8_t>(proto::StreamType::Audio))
                    HandleAudioPacket(dgram.data(), static_cast<int>(n));
                else
                    HandleVideoPacket(dgram.data(), static_cast<int>(n));
            }
        }

        if (m_wake >= 0 && (fds[2].revents & POLLIN)) {
            uint64_t count;
            (void)!read(m_wake, &count, sizeof(count));
        }
        if (!updateOnly)
            ForwardLog();
        if (!FlushControl()) {
            LOGW("control connection stalled or lost");
            break;
        }

        const uint64_t now = NowUs();
        if (now - m_lastPingUs > 1000000) {
            proto::PingPayload ping{ now };
            SendControl(proto::ControlType::Ping, &ping, sizeof(ping));
            m_lastPingUs = now;
        }
        if (m_state.load() == State::Connected && now - m_lastFeedbackUs > 500000) {
            proto::StreamFeedback fb{ m_feedbackOk, m_feedbackLost, m_lastRttMs,
                m_background.load() ? uint32_t(proto::FeedbackInBackground) : 0u };
            SendControl(proto::ControlType::StreamFeedback, &fb, sizeof(fb));
            m_feedbackOk = m_feedbackLost = 0;
            m_lastFeedbackUs = now;
        }
        if (now - m_statsStartUs > 5000000) {
            const double s = (now - m_statsStartUs) / 1e6;
            LOGV("net: %.1f fps ok, %u lost, %.1f Mbps, rtt %.1f ms", m_framesOk / s, m_framesLost,
                m_bytes * 8.0 / s / 1e6, m_lastRttMs);
            m_statsStartUs = now;
            m_framesOk = m_framesLost = 0;
            m_bytes = 0;
        }
    }
    if (m_updateFile) { // the connection ended halfway through an app update
        fclose(m_updateFile);
        m_updateFile = nullptr;
        unlink((m_updateDir + "/update.apk.part").c_str());
        m_receivingUpdate = false;
    }
}

void NetClient::HandleVideoPacket(const uint8_t* data, int size)
{
    if (size < static_cast<int>(sizeof(proto::VideoPacketHeader)) || data[0] != static_cast<uint8_t>(proto::StreamType::Video))
        return;
    if (m_background.load()) {
        // Not shown anyway, and decoding costs the headset what its own menus need.
        // (An older PC keeps sending; a newer one stops within ~0.5 s.)
        if (!m_droppingVideo) {
            LOGI("net: app in the background, dropping video");
            m_droppingVideo = true;
        }
        m_partials.clear();
        return;
    }
    if (m_droppingVideo) {
        // The PC skipped frames on purpose: don't count the gap as lost, just wait for a keyframe.
        LOGI("net: app in front again, waiting for a keyframe");
        m_droppingVideo = false;
        m_newestDone = -1;
        m_waitingForKeyframe = true;
        RequestKeyframe();
    }
    proto::VideoPacketHeader h;
    std::memcpy(&h, data, sizeof(h));
    if (static_cast<int64_t>(h.frameIndex) <= m_newestDone || h.packetCount == 0 || h.packetIndex >= h.packetCount)
        return; // late fragment of a frame already finished or abandoned

    if (h.frameSize == 0 || h.frameSize > kMaxFrameBytes)
        return; // (no real frame is that big: don't reserve gigabytes for a stray packet)
    Partial& part = m_partials[h.frameIndex];
    if (part.count != 0 && (h.packetCount != part.count || h.frameSize != part.frameSize))
        return; // a packet that doesn't belong to this frame (its slots were sized from the first one)
    if (part.count == 0) {
        part.count = h.packetCount;
        part.flags = h.flags;
        part.frameSize = h.frameSize;
        part.trackingTimeUs = h.trackingTimeUs;
        std::memcpy(part.foveaCenter, h.foveaCenter, sizeof(part.foveaCenter));
        part.chunks.assign(h.packetCount, {});
    }
    auto& chunk = part.chunks[h.packetIndex];
    if (chunk.empty()) {
        chunk.assign(data + sizeof(h), data + size);
        ++part.received;
    }
    if (part.received < part.count)
        return;

    // Complete. Anything older that is still incomplete will never finish.
    for (auto it = m_partials.begin(); it != m_partials.end() && it->first < h.frameIndex;)
        it = m_partials.erase(it);
    // The PC numbers frames consecutively, so a jump means frames went missing: partly
    // received ones (just erased above) and also ones where *every* packet was lost, which
    // leave no trace at all. Decoding on without them shows corrupted blocks until the
    // encoder's intra refresh repairs the picture, so wait for a clean keyframe instead.
    if (m_newestDone >= 0 && static_cast<int64_t>(h.frameIndex) > m_newestDone + 1) {
        m_framesLost += static_cast<uint32_t>(h.frameIndex - m_newestDone - 1);
        m_feedbackLost += static_cast<uint32_t>(h.frameIndex - m_newestDone - 1);
        m_waitingForKeyframe = true;
    }

    ReceivedFrame frame;
    frame.frameIndex = h.frameIndex;
    frame.keyframe = (part.flags & proto::VideoFlagKeyframe) != 0;
    frame.trackingTimeUs = part.trackingTimeUs;
    std::memcpy(frame.foveaCenter, part.foveaCenter, sizeof(frame.foveaCenter));
    frame.data.reserve(part.frameSize);
    for (auto& c : part.chunks)
        frame.data.insert(frame.data.end(), c.begin(), c.end());
    const bool sizeOk = frame.data.size() == part.frameSize;
    m_partials.erase(h.frameIndex);
    m_newestDone = h.frameIndex;

    if (!sizeOk) {
        ++m_framesLost;
        ++m_feedbackLost;
        m_waitingForKeyframe = true;
    }
    if (m_waitingForKeyframe && !(sizeOk && frame.keyframe)) {
        RequestKeyframe();
        return; // P-frames are useless until the decoder has a fresh keyframe
    }
    m_waitingForKeyframe = false;
    ++m_framesOk;
    ++m_feedbackOk;
    m_bytes += frame.data.size();
    if (m_onFrame)
        m_onFrame(std::move(frame));
}

} // namespace fvr
