#include "controller_device.h"

#include "hand_skeleton.h"
#include "log.h"
#include "pose_math.h"
#include "world_transform.h"

#include <algorithm>
#include <cmath>

namespace fvr {

using namespace posemath;

void ControllerDevice::SetBattery(float level)
{
    if (m_objectId == vr::k_unTrackedDeviceIndexInvalid || level < 0.0f)
        return;
    vr::CVRPropertyHelpers* props = vr::VRProperties();
    const vr::PropertyContainerHandle_t c = props->TrackedDeviceToPropertyContainer(m_objectId);
    props->SetBoolProperty(c, vr::Prop_DeviceProvidesBatteryStatus_Bool, true);
    props->SetFloatProperty(c, vr::Prop_DeviceBatteryPercentage_Float, std::clamp(level, 0.0f, 1.0f));
}

ControllerDevice::ControllerDevice(int hand, const Config& config, const LiveSettings* settings)
    : m_hand(hand), m_config(config), m_settings(settings), m_serial(hand == 0 ? "FRAGMENTS-LEFT" : "FRAGMENTS-RIGHT")
{
    m_lastPose = DisconnectedPose();
}

vr::EVRInitError ControllerDevice::Activate(uint32_t objectId)
{
    m_objectId = objectId;
    const bool left = m_hand == 0;

    vr::CVRPropertyHelpers* props = vr::VRProperties();
    const vr::PropertyContainerHandle_t c = props->TrackedDeviceToPropertyContainer(objectId);
    props->SetStringProperty(c, vr::Prop_ManufacturerName_String, "Oculus");
    // Name and 3D model match the headset used last (the controllers are created before it connects).
    const std::string& hs = m_config.headsetId;
    const char* model = "Meta Quest Pro";
    const char* render = "oculus_quest_pro_controller_";
    if (hs == "quest2") { model = "Oculus Quest2"; render = "oculus_quest2_controller_"; }
    else if (hs == "quest3" || hs == "quest3s") { model = "Meta Quest Touch Plus"; render = "oculus_quest_plus_controller_"; }
    else if (hs == "quest") { model = "Oculus Quest"; render = "oculus_quest_controller_"; }
    props->SetStringProperty(c, vr::Prop_ModelNumber_String,
        (std::string(model) + (left ? " (Left Controller)" : " (Right Controller)")).c_str());
    props->SetStringProperty(c, vr::Prop_SerialNumber_String, m_serial.c_str());
    props->SetStringProperty(c, vr::Prop_TrackingSystemName_String, "fragments");
    props->SetStringProperty(c, vr::Prop_ControllerType_String, "oculus_touch");
    props->SetStringProperty(c, vr::Prop_InputProfilePath_String, "{oculus}/input/touch_profile.json");
    props->SetStringProperty(c, vr::Prop_RenderModelName_String, (std::string(render) + (left ? "left" : "right")).c_str());
    props->SetInt32Property(c, vr::Prop_ControllerRoleHint_Int32,
        left ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand);
    props->SetBoolProperty(c, vr::Prop_DeviceIsWireless_Bool, true);
    props->SetBoolProperty(c, vr::Prop_DeviceProvidesBatteryStatus_Bool, false);
    props->SetUint64Property(c, vr::Prop_CurrentUniverseId_Uint64, kUniverseId);
    // Status-window icons: the Rift S Touch pictures from SteamVR's Oculus driver, the
    // closest match to Quest controllers (without these it draws a plain "C").
    const std::string icon = std::string("{oculus}/icons/rifts_") + (left ? "left" : "right") + "_controller_";
    props->SetStringProperty(c, vr::Prop_NamedIconPathDeviceOff_String, (icon + "off.png").c_str());
    props->SetStringProperty(c, vr::Prop_NamedIconPathDeviceSearching_String, (icon + "searching.gif").c_str());
    props->SetStringProperty(c, vr::Prop_NamedIconPathDeviceSearchingAlert_String, (icon + "searching_alert.gif").c_str());
    props->SetStringProperty(c, vr::Prop_NamedIconPathDeviceReady_String, (icon + "ready.png").c_str());
    props->SetStringProperty(c, vr::Prop_NamedIconPathDeviceReadyAlert_String, (icon + "ready_alert.png").c_str());
    props->SetStringProperty(c, vr::Prop_NamedIconPathDeviceNotReady_String, (icon + "error.png").c_str());
    props->SetStringProperty(c, vr::Prop_NamedIconPathDeviceStandby_String, (icon + "off.png").c_str());
    props->SetStringProperty(c, vr::Prop_NamedIconPathDeviceAlertLow_String, (icon + "ready_low.png").c_str());

    vr::IVRDriverInput* input = vr::VRDriverInput();
    auto boolean = [&](Bool id, const char* path) { input->CreateBooleanComponent(c, path, &m_bools[id]); };
    auto scalar = [&](Scalar id, const char* path, vr::EVRScalarUnits units) {
        input->CreateScalarComponent(c, path, &m_scalars[id], vr::VRScalarType_Absolute, units);
    };
    scalar(Trigger, "/input/trigger/value", vr::VRScalarUnits_NormalizedOneSided);
    boolean(TriggerTouch, "/input/trigger/touch");
    scalar(Grip, "/input/grip/value", vr::VRScalarUnits_NormalizedOneSided);
    boolean(GripTouch, "/input/grip/touch");
    scalar(StickX, "/input/joystick/x", vr::VRScalarUnits_NormalizedTwoSided);
    scalar(StickY, "/input/joystick/y", vr::VRScalarUnits_NormalizedTwoSided);
    boolean(StickClick, "/input/joystick/click");
    boolean(StickTouch, "/input/joystick/touch");
    boolean(AClick, left ? "/input/x/click" : "/input/a/click");
    boolean(ATouch, left ? "/input/x/touch" : "/input/a/touch");
    boolean(BClick, left ? "/input/y/click" : "/input/b/click");
    boolean(BTouch, left ? "/input/y/touch" : "/input/b/touch");
    if (left) {
        boolean(SystemClick, "/input/system/click"); // the left menu button
        boolean(SystemTouch, "/input/system/touch");
    }
    boolean(ThumbrestTouch, "/input/thumbrest/touch");
    input->CreateHapticComponent(c, "/output/haptic", &m_haptic);
    if (m_settings->Get(Setting::FingerCurl) > 0.5f && HandSkeleton::Get().Loaded()) {
        const vr::EVRInputError err = input->CreateSkeletonComponent(c, left ? "/input/skeleton/left" : "/input/skeleton/right",
            left ? "/skeleton/hand/left" : "/skeleton/hand/right", "/pose/raw", vr::VRSkeletalTracking_Partial, nullptr, 0, &m_skeleton);
        if (err != vr::VRInputError_None) {
            Log("%s controller: skeleton not created (%d)", left ? "left" : "right", err);
            m_skeleton = vr::k_ulInvalidInputComponentHandle;
        }
    }

    // Start disconnected: SteamVR counts a new device as connected until told otherwise.
    vr::VRServerDriverHost()->TrackedDevicePoseUpdated(objectId, m_lastPose, sizeof(m_lastPose));
    Log("%s controller active", left ? "left" : "right");
    return vr::VRInitError_None;
}

void ControllerDevice::Deactivate()
{
    m_objectId = vr::k_unTrackedDeviceIndexInvalid;
}

void ControllerDevice::MarkDisconnected()
{
    if (!m_connected.exchange(false))
        return;
    vr::DriverPose_t pose = DisconnectedPose();
    {
        std::lock_guard l(m_poseMutex);
        m_lastPose = pose;
    }
    if (m_objectId != vr::k_unTrackedDeviceIndexInvalid)
        vr::VRServerDriverHost()->TrackedDevicePoseUpdated(m_objectId, pose, sizeof(pose));
}

void ControllerDevice::Update(const proto::ControllerState& s)
{
    m_grip = s.grip;
    m_trigger = s.trigger;
    m_stickX = s.stickX;
    m_stickY = s.stickY;
    m_buttons = s.buttons;
    if (m_objectId == vr::k_unTrackedDeviceIndexInvalid)
        return;
    if (!(s.flags & proto::ControllerActive)) {
        // Put down, asleep or off.
        MarkDisconnected();
        return;
    }
    if (!m_connected.exchange(true))
        Log("%s controller connected", m_hand == 0 ? "left" : "right");

    vr::DriverPose_t pose{};
    world::Apply(pose); // the panel's Space rotate (identity unless it is rotating the room)
    // The headset sends OpenXR's grip pose; SteamVR's Touch profile and Quest Pro model
    // expect the controller's own origin. SteamVR's model file gives the grip relative to
    // that origin ("openxr_grip": 0.102 m down the handle, tilted 20.6 degrees), so the
    // device origin = grip * inverse(openxr_grip). Settings can fine-tune on top.
    const float mirror = m_hand == 0 ? -1.0f : 1.0f; // values below are the right hand's
    const vr::HmdQuaternion_t base = FromEulerDegrees(-20.6f, 0.0f, 0.0f);
    const float baseT[3] = { mirror * 0.007f, -0.034157f, -0.096074f }; // -(R^-1 * grip origin)
    const LiveSettings& ls = *m_settings; // adjustable live from the settings panel
    const vr::HmdQuaternion_t user = FromEulerDegrees(ls.Get(Setting::ControllerPitch),
        mirror * ls.Get(Setting::ControllerYaw), mirror * ls.Get(Setting::ControllerRoll));
    const float userT[3] = { mirror * ls.Get(Setting::ControllerOffsetX) * 0.01f, ls.Get(Setting::ControllerOffsetY) * 0.01f,
        ls.Get(Setting::ControllerOffsetZ) * 0.01f };
    // driverFromHead = base then user (user offset expressed in the corrected frame).
    pose.qDriverFromHeadRotation = Multiply(base, user);
    const vr::HmdVector3_t rotatedUser = Rotate(base, userT);
    for (int i = 0; i < 3; ++i)
        pose.vecDriverFromHeadTranslation[i] = baseT[i] + rotatedUser.v[i];
    if (s.flags & proto::ControllerPoseValid) {
        const proto::Pose& p = s.pose;
        pose.qRotation = { p.orientation[3], p.orientation[0], p.orientation[1], p.orientation[2] };
        for (int i = 0; i < 3; ++i) {
            pose.vecPosition[i] = p.position[i];
            // Linear velocity is in room space, which is what SteamVR expects; it makes
            // throwing work. Angular velocity is left out (different frame conventions).
            pose.vecVelocity[i] = p.linearVelocity[i];
        }
        pose.poseIsValid = true;
        pose.result = vr::TrackingResult_Running_OK;
    } else {
        pose.qRotation = m_lastPose.qRotation;
        for (int i = 0; i < 3; ++i)
            pose.vecPosition[i] = m_lastPose.vecPosition[i];
        pose.poseIsValid = false;
        pose.result = vr::TrackingResult_Running_OutOfRange;
    }
    pose.deviceIsConnected = true;
    {
        std::lock_guard l(m_poseMutex);
        m_lastPose = pose;
    }
    vr::VRServerDriverHost()->TrackedDevicePoseUpdated(m_objectId, pose, sizeof(pose));

    vr::IVRDriverInput* input = vr::VRDriverInput();
    const auto b = [&](Bool id, bool v) {
        if (m_bools[id])
            input->UpdateBooleanComponent(m_bools[id], v, 0.0);
    };
    const auto f = [&](Scalar id, float v) { input->UpdateScalarComponent(m_scalars[id], v, 0.0); };
    // Parts the settings panel is using right now (see Hold) look idle to games: e.g. the
    // stick moving a floating panel shouldn't also walk you forward.
    const bool holdStick = Held(0), holdTrigger = Held(1), holdGrip = Held(2), holdButtons = Held(3);
    const uint32_t buttons = holdButtons ? s.buttons & ~(proto::ButtonAClick | proto::ButtonATouch | proto::ButtonBClick | proto::ButtonBTouch |
                                                           proto::ButtonStickClick | proto::ButtonStickTouch)
                                         : s.buttons;
    f(Trigger, holdTrigger ? 0.0f : s.trigger);
    f(Grip, holdGrip ? 0.0f : s.grip);
    f(StickX, holdStick ? 0.0f : s.stickX);
    f(StickY, holdStick ? 0.0f : s.stickY);
    b(TriggerTouch, !holdTrigger && (s.buttons & proto::ButtonTriggerTouch) != 0);
    b(GripTouch, !holdGrip && s.grip > 0.05f);
    b(StickClick, (buttons & proto::ButtonStickClick) != 0);
    b(StickTouch, (buttons & proto::ButtonStickTouch) != 0);
    b(AClick, (buttons & proto::ButtonAClick) != 0);
    b(ATouch, (buttons & proto::ButtonATouch) != 0);
    b(BClick, (buttons & proto::ButtonBClick) != 0);
    b(BTouch, (buttons & proto::ButtonBTouch) != 0);
    b(SystemClick, (s.buttons & proto::ButtonMenuClick) != 0);
    b(SystemTouch, (s.buttons & proto::ButtonMenuClick) != 0);
    b(ThumbrestTouch, (s.buttons & proto::ButtonThumbrestTouch) != 0);
    UpdateSkeleton(s);
}

// Finger curls from what the controller can sense, eased so fingers move instead of
// snapping when a touch sensor flips.
void ControllerDevice::UpdateSkeleton(const proto::ControllerState& s)
{
    if (m_skeleton == vr::k_ulInvalidInputComponentHandle)
        return;
    const uint32_t thumbTouches = proto::ButtonATouch | proto::ButtonBTouch | proto::ButtonStickTouch | proto::ButtonThumbrestTouch;
    const uint32_t thumbPresses = proto::ButtonAClick | proto::ButtonBClick | proto::ButtonStickClick;
    float target[5];
    target[HandSkeleton::Thumb] = (s.buttons & thumbPresses) ? 0.75f : (s.buttons & thumbTouches) ? 0.55f : 0.0f;
    // Not touching the trigger = pointing. Resting on it = half curled; pulling closes it.
    target[HandSkeleton::Index] = (s.buttons & proto::ButtonTriggerTouch) ? 0.35f + 0.65f * s.trigger : 0.0f;
    target[HandSkeleton::Middle] = s.grip;
    target[HandSkeleton::Ring] = s.grip;
    target[HandSkeleton::Pinky] = s.grip;
    for (int f = 0; f < 5; ++f)
        m_curl[f] += (target[f] - m_curl[f]) * 0.35f; // ~90 updates a second

    vr::VRBoneTransform_t bones[HandSkeleton::kBones];
    HandSkeleton::Get().Pose(m_hand == 0, m_curl, bones);
    vr::IVRDriverInput* input = vr::VRDriverInput();
    input->UpdateSkeletonComponent(m_skeleton, vr::VRSkeletalMotionRange_WithController, bones, HandSkeleton::kBones);
    input->UpdateSkeletonComponent(m_skeleton, vr::VRSkeletalMotionRange_WithoutController, bones, HandSkeleton::kBones);
}

bool ControllerDevice::DevicePose(float pos[3], float q[4]) const
{
    vr::DriverPose_t p;
    {
        std::lock_guard l(m_poseMutex);
        p = m_lastPose;
    }
    if (!p.poseIsValid || !p.deviceIsConnected)
        return false;
    // The device as SteamVR shows it: driver pose * driverFromHead.
    const float off[3] = { static_cast<float>(p.vecDriverFromHeadTranslation[0]), static_cast<float>(p.vecDriverFromHeadTranslation[1]),
        static_cast<float>(p.vecDriverFromHeadTranslation[2]) };
    const vr::HmdVector3_t o = Rotate(p.qRotation, off);
    for (int i = 0; i < 3; ++i)
        pos[i] = static_cast<float>(p.vecPosition[i] + o.v[i]);
    const vr::HmdQuaternion_t r = Normalize(Multiply(p.qRotation, p.qDriverFromHeadRotation));
    q[0] = static_cast<float>(r.w);
    q[1] = static_cast<float>(r.x);
    q[2] = static_cast<float>(r.y);
    q[3] = static_cast<float>(r.z);
    return true;
}
} // namespace fvr
