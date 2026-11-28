#pragma once

#include <fvr_protocol.h>

#include <winsock2.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

namespace fvr {

// Sends Quest Pro eye + face tracking to VRChat's native OSC inputs (no VRCFaceTracking):
//   /tracking/face/v1                 102-byte blob, VRChat's Unified Expressions order
//   /tracking/eye/LeftRightPitchYaw   per-eye gaze, degrees (positive = down / right)
//   /tracking/eye/EyesClosedAmount    0 open .. 1 closed
// Sent to 127.0.0.1:<port> (VRChat listens on 9000), at most 60 times a second.
class VrchatOsc
{
public:
    bool Start();
    void Stop();

    void SetEnabled(bool enabled) { m_enabled = enabled; }
    void SetPort(uint16_t port) { m_port = port; }

    // A face packet from the headset (network thread).
    void OnFace(const proto::FacePacket& packet);

    std::string StatusLine();
    std::string StatsLines(); // key=value lines for the settings panel

private:
    void Send(const std::string& message);

    SOCKET m_socket = INVALID_SOCKET;
    std::atomic<bool> m_enabled{ true };
    std::atomic<uint16_t> m_port{ 9000 };
    double m_lastSend = 0.0;

    std::atomic<uint64_t> m_received{ 0 };
    std::atomic<uint64_t> m_sent{ 0 };
    std::atomic<bool> m_eyes{ false };
    std::atomic<bool> m_face{ false };
};

} // namespace fvr
