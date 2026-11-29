#include "controllers.h"

#include "common.h"

#include <cstring>
#include <vector>

namespace fvr {

XrPath ControllerInput::Path(const char* s)
{
    XrPath p = XR_NULL_PATH;
    xrStringToPath(m_instance, s, &p);
    return p;
}

XrAction ControllerInput::MakeAction(const char* name, const char* localized, XrActionType type)
{
    XrActionCreateInfo ci{ XR_TYPE_ACTION_CREATE_INFO };
    std::strncpy(ci.actionName, name, XR_MAX_ACTION_NAME_SIZE - 1);
    std::strncpy(ci.localizedActionName, localized, XR_MAX_LOCALIZED_ACTION_NAME_SIZE - 1);
    ci.actionType = type;
    ci.countSubactionPaths = 2;
    ci.subactionPaths = m_hand;
    XrAction a = XR_NULL_HANDLE;
    if (XR_FAILED(xrCreateAction(m_set, &ci, &a)))
        LOGE("couldn't create action %s", name);
    return a;
}

bool ControllerInput::Init(XrInstance instance, XrSession session)
{
    m_instance = instance;
    m_session = session;
    m_hand[0] = Path("/user/hand/left");
    m_hand[1] = Path("/user/hand/right");

    XrActionSetCreateInfo si{ XR_TYPE_ACTION_SET_CREATE_INFO };
    std::strcpy(si.actionSetName, "fragments");
    std::strcpy(si.localizedActionSetName, "FragmentsVR");
    if (XR_FAILED(xrCreateActionSet(m_instance, &si, &m_set))) {
        LOGE("couldn't create action set");
        return false;
    }

    m_gripPose = MakeAction("grip_pose", "Hand pose", XR_ACTION_TYPE_POSE_INPUT);
    m_trigger = MakeAction("trigger", "Trigger", XR_ACTION_TYPE_FLOAT_INPUT);
    m_triggerTouch = MakeAction("trigger_touch", "Trigger touch", XR_ACTION_TYPE_BOOLEAN_INPUT);
    m_squeeze = MakeAction("squeeze", "Grip", XR_ACTION_TYPE_FLOAT_INPUT);
    m_stick = MakeAction("thumbstick", "Thumbstick", XR_ACTION_TYPE_VECTOR2F_INPUT);
    m_stickClick = MakeAction("thumbstick_click", "Thumbstick click", XR_ACTION_TYPE_BOOLEAN_INPUT);
    m_stickTouch = MakeAction("thumbstick_touch", "Thumbstick touch", XR_ACTION_TYPE_BOOLEAN_INPUT);
    m_aClick = MakeAction("a_click", "A / X", XR_ACTION_TYPE_BOOLEAN_INPUT);
    m_aTouch = MakeAction("a_touch", "A / X touch", XR_ACTION_TYPE_BOOLEAN_INPUT);
    m_bClick = MakeAction("b_click", "B / Y", XR_ACTION_TYPE_BOOLEAN_INPUT);
    m_bTouch = MakeAction("b_touch", "B / Y touch", XR_ACTION_TYPE_BOOLEAN_INPUT);
    m_menu = MakeAction("menu", "Menu", XR_ACTION_TYPE_BOOLEAN_INPUT);
    m_thumbrest = MakeAction("thumbrest_touch", "Thumbrest touch", XR_ACTION_TYPE_BOOLEAN_INPUT);
    m_haptic = MakeAction("haptic", "Vibration", XR_ACTION_TYPE_VIBRATION_OUTPUT);

    // Oculus Touch bindings. Quest Pro controllers are also offered to apps under this
    // profile, and it's the one SteamVR games expect, so the buttons map one to one.
    std::vector<XrActionSuggestedBinding> b;
    auto bind = [&](XrAction a, const char* path) { b.push_back({ a, Path(path) }); };
    for (const char* side : { "left", "right" }) {
        char p[128];
        auto at = [&](const char* rest) {
            snprintf(p, sizeof(p), "/user/hand/%s/%s", side, rest);
            return p;
        };
        bind(m_gripPose, at("input/grip/pose"));
        bind(m_trigger, at("input/trigger/value"));
        bind(m_triggerTouch, at("input/trigger/touch"));
        bind(m_squeeze, at("input/squeeze/value"));
        bind(m_stick, at("input/thumbstick"));
        bind(m_stickClick, at("input/thumbstick/click"));
        bind(m_stickTouch, at("input/thumbstick/touch"));
        bind(m_thumbrest, at("input/thumbrest/touch"));
        bind(m_haptic, at("output/haptic"));
    }
    bind(m_aClick, "/user/hand/right/input/a/click");
    bind(m_aTouch, "/user/hand/right/input/a/touch");
    bind(m_bClick, "/user/hand/right/input/b/click");
    bind(m_bTouch, "/user/hand/right/input/b/touch");
    bind(m_aClick, "/user/hand/left/input/x/click");
    bind(m_aTouch, "/user/hand/left/input/x/touch");
    bind(m_bClick, "/user/hand/left/input/y/click");
    bind(m_bTouch, "/user/hand/left/input/y/touch");
    bind(m_menu, "/user/hand/left/input/menu/click");

    XrInteractionProfileSuggestedBinding sb{ XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING };
    sb.interactionProfile = Path("/interaction_profiles/oculus/touch_controller");
    sb.countSuggestedBindings = static_cast<uint32_t>(b.size());
    sb.suggestedBindings = b.data();
    XrResult r = xrSuggestInteractionProfileBindings(m_instance, &sb);
    if (XR_FAILED(r)) {
        LOGE("controller bindings rejected (%d)", r);
        return false;
    }

    XrSessionActionSetsAttachInfo ai{ XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO };
    ai.countActionSets = 1;
    ai.actionSets = &m_set;
    if (XR_FAILED(xrAttachSessionActionSets(m_session, &ai))) {
        LOGE("couldn't attach controller actions");
        return false;
    }

    for (int h = 0; h < 2; ++h) {
        XrActionSpaceCreateInfo sc{ XR_TYPE_ACTION_SPACE_CREATE_INFO };
        sc.action = m_gripPose;
        sc.subactionPath = m_hand[h];
        sc.poseInActionSpace = { { 0, 0, 0, 1 }, { 0, 0, 0 } };
        xrCreateActionSpace(m_session, &sc, &m_gripSpace[h]);
    }
    m_ready = true;
    LOGI("controller input ready");
    return true;
}

void ControllerInput::Shutdown()
{
    for (XrSpace& s : m_gripSpace) {
        if (s != XR_NULL_HANDLE)
            xrDestroySpace(s);
        s = XR_NULL_HANDLE;
    }
    if (m_set != XR_NULL_HANDLE)
        xrDestroyActionSet(m_set); // also destroys its actions
    m_set = XR_NULL_HANDLE;
    m_ready = false;
}

void ControllerInput::Sync()
{
    if (!m_ready)
        return;
    XrActiveActionSet active{ m_set, XR_NULL_PATH };
    XrActionsSyncInfo si{ XR_TYPE_ACTIONS_SYNC_INFO };
    si.countActiveActionSets = 1;
    si.activeActionSets = &active;
    xrSyncActions(m_session, &si); // XR_SESSION_NOT_FOCUSED while a system menu is up: fine
}

bool ControllerInput::GetBool(XrAction action, int hand)
{
    XrActionStateGetInfo gi{ XR_TYPE_ACTION_STATE_GET_INFO };
    gi.action = action;
    gi.subactionPath = m_hand[hand];
    XrActionStateBoolean st{ XR_TYPE_ACTION_STATE_BOOLEAN };
    return XR_SUCCEEDED(xrGetActionStateBoolean(m_session, &gi, &st)) && st.isActive && st.currentState;
}

float ControllerInput::GetFloat(XrAction action, int hand)
{
    XrActionStateGetInfo gi{ XR_TYPE_ACTION_STATE_GET_INFO };
    gi.action = action;
    gi.subactionPath = m_hand[hand];
    XrActionStateFloat st{ XR_TYPE_ACTION_STATE_FLOAT };
    return (XR_SUCCEEDED(xrGetActionStateFloat(m_session, &gi, &st)) && st.isActive) ? st.currentState : 0.0f;
}

void ControllerInput::Read(XrSpace baseSpace, XrTime time, proto::ControllerState out[2])
{
    for (int h = 0; h < 2; ++h) {
        proto::ControllerState& c = out[h];
        c = {};
        if (!m_ready)
            continue;

        XrActionStateGetInfo gi{ XR_TYPE_ACTION_STATE_GET_INFO };
        gi.action = m_gripPose;
        gi.subactionPath = m_hand[h];
        XrActionStatePose pose{ XR_TYPE_ACTION_STATE_POSE };
        if (XR_FAILED(xrGetActionStatePose(m_session, &gi, &pose)) || !pose.isActive)
            continue;
        c.flags |= proto::ControllerActive;

        XrSpaceVelocity vel{ XR_TYPE_SPACE_VELOCITY };
        XrSpaceLocation loc{ XR_TYPE_SPACE_LOCATION, &vel };
        if (XR_SUCCEEDED(xrLocateSpace(m_gripSpace[h], baseSpace, time, &loc)) &&
            (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) &&
            (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) {
            c.flags |= proto::ControllerPoseValid;
            const XrPosef& p = loc.pose;
            c.pose = { { p.position.x, p.position.y, p.position.z },
                { p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w },
                { vel.linearVelocity.x, vel.linearVelocity.y, vel.linearVelocity.z },
                { vel.angularVelocity.x, vel.angularVelocity.y, vel.angularVelocity.z } };
        }

        c.trigger = GetFloat(m_trigger, h);
        c.grip = GetFloat(m_squeeze, h);

        XrActionStateVector2f stick{ XR_TYPE_ACTION_STATE_VECTOR2F };
        gi.action = m_stick;
        if (XR_SUCCEEDED(xrGetActionStateVector2f(m_session, &gi, &stick)) && stick.isActive) {
            c.stickX = stick.currentState.x;
            c.stickY = stick.currentState.y;
        }

        uint32_t b = 0;
        if (GetBool(m_aClick, h)) b |= proto::ButtonAClick;
        if (GetBool(m_aTouch, h)) b |= proto::ButtonATouch;
        if (GetBool(m_bClick, h)) b |= proto::ButtonBClick;
        if (GetBool(m_bTouch, h)) b |= proto::ButtonBTouch;
        if (GetBool(m_stickClick, h)) b |= proto::ButtonStickClick;
        if (GetBool(m_stickTouch, h)) b |= proto::ButtonStickTouch;
        if (GetBool(m_triggerTouch, h)) b |= proto::ButtonTriggerTouch;
        if (h == 0 && GetBool(m_menu, h)) b |= proto::ButtonMenuClick;
        if (GetBool(m_thumbrest, h)) b |= proto::ButtonThumbrestTouch;
        c.buttons = b;
    }
}

void ControllerInput::Vibrate(int hand, float durationSeconds, float frequency, float amplitude)
{
    if (!m_ready || hand < 0 || hand > 1)
        return;
    XrHapticActionInfo hi{ XR_TYPE_HAPTIC_ACTION_INFO };
    hi.action = m_haptic;
    hi.subactionPath = m_hand[hand];
    XrHapticVibration v{ XR_TYPE_HAPTIC_VIBRATION };
    v.duration = durationSeconds > 0.0f ? static_cast<XrDuration>(durationSeconds * 1e9) : XR_MIN_HAPTIC_DURATION;
    v.frequency = frequency > 0.0f ? frequency : XR_FREQUENCY_UNSPECIFIED;
    v.amplitude = amplitude < 0.0f ? 0.0f : (amplitude > 1.0f ? 1.0f : amplitude);
    xrApplyHapticFeedback(m_session, &hi, reinterpret_cast<const XrHapticBaseHeader*>(&v));
}

float ControllerInput::Battery(int hand) const
{
    if (!m_ready || hand < 0 || hand > 1)
        return -1.0f;
    XrBatteryStateDisplayEXT battery{ XR_TYPE_BATTERY_STATE_DISPLAY_EXT };
    XrInteractionProfileState state{ XR_TYPE_INTERACTION_PROFILE_STATE, &battery };
    if (XR_FAILED(xrGetCurrentInteractionProfile(m_session, m_hand[hand], &state)) ||
        (battery.stateFlags & XR_BATTERY_STATE_DISPLAY_STATE_VALID_BIT_EXT) == 0)
        return -1.0f;
    return battery.batteryLevel < 0.0f ? 0.0f : (battery.batteryLevel > 1.0f ? 1.0f : battery.batteryLevel);
}

} // namespace fvr
