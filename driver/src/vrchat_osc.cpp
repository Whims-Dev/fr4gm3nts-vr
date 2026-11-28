#include "vrchat_osc.h"

#include "log.h"
#include "vsync_clock.h"

#include <ws2tcpip.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace fvr {

namespace {

// VRChat's native face tracking keys (Unified Expressions), in blob order.
enum Ue : int
{
    EyeLookOutRight, EyeLookInRight, EyeLookUpRight, EyeLookDownRight,
    EyeLookOutLeft, EyeLookInLeft, EyeLookUpLeft, EyeLookDownLeft,
    EyeClosedRight, EyeClosedLeft, EyeDilationRight, EyeDilationLeft, EyeConstrictRight, EyeConstrictLeft,
    EyeSquintRight, EyeSquintLeft, EyeWideRight, EyeWideLeft,
    BrowPinchRight, BrowPinchLeft, BrowLowererRight, BrowLowererLeft,
    BrowInnerUpRight, BrowInnerUpLeft, BrowOuterUpRight, BrowOuterUpLeft,
    NasalDilationRight, NasalDilationLeft, NasalConstrictRight, NasalConstrictLeft,
    CheekSquintRight, CheekSquintLeft, CheekPuffRight, CheekPuffLeft, CheekSuckRight, CheekSuckLeft,
    JawOpen, JawRight, JawLeft, JawForward, JawBackward, JawClench, JawMandibleRaise, MouthClosed,
    LipSuckUpperRight, LipSuckUpperLeft, LipSuckLowerRight, LipSuckLowerLeft, LipSuckCornerRight, LipSuckCornerLeft,
    LipFunnelUpperRight, LipFunnelUpperLeft, LipFunnelLowerRight, LipFunnelLowerLeft,
    LipPuckerUpperRight, LipPuckerUpperLeft, LipPuckerLowerRight, LipPuckerLowerLeft,
    MouthUpperUpRight, MouthUpperUpLeft, MouthUpperDeepenRight, MouthUpperDeepenLeft,
    NoseSneerRight, NoseSneerLeft, MouthLowerDownRight, MouthLowerDownLeft,
    MouthUpperRight, MouthUpperLeft, MouthLowerRight, MouthLowerLeft,
    MouthCornerPullRight, MouthCornerPullLeft, MouthCornerSlantRight, MouthCornerSlantLeft,
    MouthFrownRight, MouthFrownLeft, MouthStretchRight, MouthStretchLeft,
    MouthDimpleRight, MouthDimpleLeft, MouthRaiserUpper, MouthRaiserLower,
    MouthPressRight, MouthPressLeft, MouthTightenerRight, MouthTightenerLeft,
    TongueOut, TongueUp, TongueDown, TongueRight, TongueLeft, TongueRoll, TongueBendDown, TongueCurlUp,
    TongueSquish, TongueFlat, TongueTwistRight, TongueTwistLeft, SoftPalateClose, ThroatSwallow,
    NeckFlexRight, NeckFlexLeft,
    UeCount
};
static_assert(UeCount == 102);

// Meta XR_FB_face_tracking2 expression indices (XrFaceExpression2FB).
enum Fb : int
{
    BrowLowererL = 0, BrowLowererR, CheekPuffL, CheekPuffR, CheekRaiserL, CheekRaiserR, CheekSuckL, CheekSuckR,
    ChinRaiserB, ChinRaiserT, DimplerL, DimplerR, EyesClosedL, EyesClosedR, EyesLookDownL, EyesLookDownR,
    EyesLookLeftL, EyesLookLeftR, EyesLookRightL, EyesLookRightR, EyesLookUpL, EyesLookUpR,
    InnerBrowRaiserL, InnerBrowRaiserR, JawDrop, JawSidewaysLeft, JawSidewaysRight, JawThrust,
    LidTightenerL, LidTightenerR, LipCornerDepressorL, LipCornerDepressorR, LipCornerPullerL, LipCornerPullerR,
    LipFunnelerLB, LipFunnelerLT, LipFunnelerRB, LipFunnelerRT, LipPressorL, LipPressorR, LipPuckerL, LipPuckerR,
    LipStretcherL, LipStretcherR, LipSuckLB, LipSuckLT, LipSuckRB, LipSuckRT, LipTightenerL, LipTightenerR,
    LipsToward, LowerLipDepressorL, LowerLipDepressorR, MouthLeft, MouthRight, NoseWrinklerL, NoseWrinklerR,
    OuterBrowRaiserL, OuterBrowRaiserR, UpperLidRaiserL, UpperLidRaiserR, UpperLipRaiserL, UpperLipRaiserR,
    TongueTipInterdental, TongueTipAlveolar, TongueFrontDorsalPalate, TongueMidDorsalPalate,
    TongueBackDorsalVelar, FbTongueOut, TongueRetreat
};

// Meta's expressions -> VRChat's, following VRCFaceTracking's Quest Pro module.
void MapExpressions(const float* w, float* u)
{
    auto m = [](float v) { return std::clamp(v, 0.0f, 1.0f); };

    // Eyes (look direction as expressions; the eye-look OSC carries the precise gaze).
    u[EyeLookOutRight] = w[EyesLookRightR];
    u[EyeLookInRight] = w[EyesLookLeftR];
    u[EyeLookUpRight] = w[EyesLookUpR];
    u[EyeLookDownRight] = w[EyesLookDownR];
    u[EyeLookOutLeft] = w[EyesLookLeftL];
    u[EyeLookInLeft] = w[EyesLookRightL];
    u[EyeLookUpLeft] = w[EyesLookUpL];
    u[EyeLookDownLeft] = w[EyesLookDownL];
    u[EyeClosedRight] = m(w[EyesClosedR] + w[EyesClosedR] * w[LidTightenerR]);
    u[EyeClosedLeft] = m(w[EyesClosedL] + w[EyesClosedL] * w[LidTightenerL]);
    u[EyeWideRight] = w[UpperLidRaiserR];
    u[EyeWideLeft] = w[UpperLidRaiserL];
    u[EyeSquintRight] = w[LidTightenerR];
    u[EyeSquintLeft] = w[LidTightenerL];

    // Brows
    u[BrowLowererRight] = u[BrowPinchRight] = w[BrowLowererR];
    u[BrowLowererLeft] = u[BrowPinchLeft] = w[BrowLowererL];
    u[BrowInnerUpRight] = w[InnerBrowRaiserR];
    u[BrowInnerUpLeft] = w[InnerBrowRaiserL];
    u[BrowOuterUpRight] = w[OuterBrowRaiserR];
    u[BrowOuterUpLeft] = w[OuterBrowRaiserL];

    // Cheeks, nose
    u[CheekPuffRight] = w[CheekPuffR];
    u[CheekPuffLeft] = w[CheekPuffL];
    u[CheekSuckRight] = w[CheekSuckR];
    u[CheekSuckLeft] = w[CheekSuckL];
    u[CheekSquintRight] = w[CheekRaiserR];
    u[CheekSquintLeft] = w[CheekRaiserL];
    u[NoseSneerRight] = w[NoseWrinklerR];
    u[NoseSneerLeft] = w[NoseWrinklerL];

    // Jaw
    u[JawOpen] = w[JawDrop];
    u[JawLeft] = w[JawSidewaysLeft];
    u[JawRight] = w[JawSidewaysRight];
    u[JawForward] = w[JawThrust];
    u[MouthClosed] = w[LipsToward];

    // Mouth
    u[MouthUpperLeft] = u[MouthLowerLeft] = w[MouthLeft];
    u[MouthUpperRight] = u[MouthLowerRight] = w[MouthRight];
    u[MouthCornerPullRight] = u[MouthCornerSlantRight] = w[LipCornerPullerR];
    u[MouthCornerPullLeft] = u[MouthCornerSlantLeft] = w[LipCornerPullerL];
    u[MouthFrownRight] = w[LipCornerDepressorR];
    u[MouthFrownLeft] = w[LipCornerDepressorL];
    u[MouthLowerDownRight] = w[LowerLipDepressorR];
    u[MouthLowerDownLeft] = w[LowerLipDepressorL];
    u[MouthUpperUpRight] = u[MouthUpperDeepenRight] = std::max(w[UpperLipRaiserR], w[NoseWrinklerR]);
    u[MouthUpperUpLeft] = u[MouthUpperDeepenLeft] = std::max(w[UpperLipRaiserL], w[NoseWrinklerL]);
    u[MouthRaiserUpper] = w[ChinRaiserT];
    u[MouthRaiserLower] = w[ChinRaiserB];
    u[MouthDimpleRight] = w[DimplerR];
    u[MouthDimpleLeft] = w[DimplerL];
    u[MouthTightenerRight] = w[LipTightenerR];
    u[MouthTightenerLeft] = w[LipTightenerL];
    u[MouthPressRight] = w[LipPressorR];
    u[MouthPressLeft] = w[LipPressorL];
    u[MouthStretchRight] = w[LipStretcherR];
    u[MouthStretchLeft] = w[LipStretcherL];

    // Lips
    u[LipPuckerUpperRight] = u[LipPuckerLowerRight] = w[LipPuckerR];
    u[LipPuckerUpperLeft] = u[LipPuckerLowerLeft] = w[LipPuckerL];
    u[LipFunnelUpperRight] = w[LipFunnelerRT];
    u[LipFunnelLowerRight] = w[LipFunnelerRB];
    u[LipFunnelUpperLeft] = w[LipFunnelerLT];
    u[LipFunnelLowerLeft] = w[LipFunnelerLB];
    u[LipSuckLowerRight] = w[LipSuckRB];
    u[LipSuckLowerLeft] = w[LipSuckLB];
    // An upper-lip suck can't happen while the upper lip is raised; damp it accordingly.
    u[LipSuckUpperRight] = std::min(1.0f - std::pow(std::max(0.0f, w[UpperLipRaiserR]), 1.0f / 6.0f), w[LipSuckRT]);
    u[LipSuckUpperLeft] = std::min(1.0f - std::pow(std::max(0.0f, w[UpperLipRaiserL]), 1.0f / 6.0f), w[LipSuckLT]);

    // Tongue. With BoltOn (rooted Quest Pro tongue tracking) Meta's tongue slots carry
    // tongue directions; without it they stay ~0, so this mapping is harmless either way.
    u[TongueOut] = std::max(w[TongueTipInterdental], w[FbTongueOut]);
    u[TongueLeft] = w[TongueTipAlveolar];
    u[TongueRight] = w[TongueFrontDorsalPalate];
    u[TongueUp] = w[TongueMidDorsalPalate];
    u[TongueDown] = w[TongueBackDorsalVelar];
}

// Gaze quaternion (x, y, z, w) in head space -> VRChat pitch/yaw in degrees
// (positive pitch = looking down, positive yaw = looking right).
void PitchYaw(const float* q, float* pitch, float* yaw)
{
    // Rotate the forward vector (0, 0, -1) by q.
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float fx = -(2.0f * (x * z + w * y));
    const float fy = -(2.0f * (y * z - w * x));
    const float fz = -(1.0f - 2.0f * (x * x + y * y));
    constexpr float kDeg = 57.29578f;
    *yaw = std::atan2(fx, -fz) * kDeg;
    *pitch = -std::atan2(fy, std::sqrt(fx * fx + fz * fz)) * kDeg;
}

// ---- minimal OSC encoding (big-endian, 4-byte aligned) ----

void PadTo4(std::string& s)
{
    while (s.size() % 4)
        s.push_back('\0');
}

void PutString(std::string& s, const char* text)
{
    s.append(text);
    s.push_back('\0');
    PadTo4(s);
}

void PutInt(std::string& s, uint32_t v)
{
    const char b[4] = { char(v >> 24), char(v >> 16), char(v >> 8), char(v) };
    s.append(b, 4);
}

void PutFloat(std::string& s, float f)
{
    uint32_t v;
    std::memcpy(&v, &f, 4);
    PutInt(s, v);
}

std::string FloatsMessage(const char* address, const float* values, int count)
{
    std::string m;
    PutString(m, address);
    std::string tags = ",";
    tags.append(static_cast<size_t>(count), 'f');
    PutString(m, tags.c_str());
    for (int i = 0; i < count; ++i)
        PutFloat(m, values[i]);
    return m;
}

} // namespace

bool VrchatOsc::Start()
{
    m_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    return m_socket != INVALID_SOCKET;
}

void VrchatOsc::Stop()
{
    if (m_socket != INVALID_SOCKET) {
        closesocket(m_socket);
        m_socket = INVALID_SOCKET;
    }
}

void VrchatOsc::Send(const std::string& message)
{
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(m_port.load());
    inet_pton(AF_INET, "127.0.0.1", &to.sin_addr);
    sendto(m_socket, message.data(), static_cast<int>(message.size()), 0, reinterpret_cast<sockaddr*>(&to), sizeof(to));
}

void VrchatOsc::OnFace(const proto::FacePacket& p)
{
    ++m_received;
    m_eyes = (p.flags & (proto::FaceGazeLeftValid | proto::FaceGazeRightValid)) != 0;
    m_face = (p.flags & proto::FaceExpressionsValid) != 0;
    if (!m_enabled || m_socket == INVALID_SOCKET)
        return;

    const double now = VsyncClock::Now();
    if (now - m_lastSend < 1.0 / 60.0)
        return; // VRChat doesn't need more than 60 Hz
    m_lastSend = now;

    float closedLeft = 0, closedRight = 0;
    if (p.flags & proto::FaceExpressionsValid) {
        float w[proto::kFaceExpressionCount];
        for (uint32_t i = 0; i < proto::kFaceExpressionCount; ++i)
            w[i] = p.expressions[i] / 255.0f;
        float u[UeCount] = {};
        MapExpressions(w, u);
        closedLeft = u[EyeClosedLeft];
        closedRight = u[EyeClosedRight];

        std::string m;
        PutString(m, "/tracking/face/v1");
        PutString(m, ",b");
        PutInt(m, UeCount);
        for (float v : u)
            m.push_back(static_cast<char>(static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f))));
        PadTo4(m);
        Send(m);

        const float closed = 0.5f * (closedLeft + closedRight);
        Send(FloatsMessage("/tracking/eye/EyesClosedAmount", &closed, 1));
    }

    const bool leftOk = (p.flags & proto::FaceGazeLeftValid) != 0;
    const bool rightOk = (p.flags & proto::FaceGazeRightValid) != 0;
    if (leftOk || rightOk) {
        float lp, ly, rp, ry;
        PitchYaw(p.gaze[leftOk ? 0 : 1], &lp, &ly);
        PitchYaw(p.gaze[rightOk ? 1 : 0], &rp, &ry);
        const float v[4] = { lp, ly, rp, ry };
        Send(FloatsMessage("/tracking/eye/LeftRightPitchYaw", v, 4));
    }
    ++m_sent;
}

std::string VrchatOsc::StatsLines()
{
    char b[96];
    snprintf(b, sizeof(b), "eyes=%d\nface=%d\nvrchatOsc=%d\n", m_eyes ? 1 : 0, m_face ? 1 : 0, m_enabled ? 1 : 0);
    return b;
}

std::string VrchatOsc::StatusLine()
{
    char line[200];
    snprintf(line, sizeof(line), "face/eyes: %s, eyes %s, face %s, %llu packets in, %llu sent to VRChat (port %u)",
        m_enabled ? "VRChat OSC on" : "VRChat OSC off", m_eyes ? "tracking" : "no data", m_face ? "tracking" : "no data",
        static_cast<unsigned long long>(m_received.load()), static_cast<unsigned long long>(m_sent.load()), m_port.load());
    return line;
}

} // namespace fvr
