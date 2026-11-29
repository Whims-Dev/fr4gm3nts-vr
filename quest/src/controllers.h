#pragma once

#include <fvr_protocol.h>

#include <openxr/openxr.h>

namespace fvr {

// Reads the Touch controllers through OpenXR actions (the standard Oculus Touch
// interaction profile, which Quest Pro controllers also answer to) and plays
// vibration on them.
class ControllerInput
{
public:
    // Must run before the session starts (actions are attached to the session once).
    bool Init(XrInstance instance, XrSession session);
    void Shutdown();

    // Once per frame, before Read.
    void Sync();

    // Controller state for `time` in `baseSpace`, ready to send.
    void Read(XrSpace baseSpace, XrTime time, proto::ControllerState out[2]);

    void Vibrate(int hand, float durationSeconds, float frequency, float amplitude);

    // Battery 0..1 through XR_EXT_interaction_profile_battery_state_display (when the
    // runtime has it and it was enabled); -1 when unknown.
    float Battery(int hand) const;

private:
    XrAction MakeAction(const char* name, const char* localized, XrActionType type);
    XrPath Path(const char* s);
    bool GetBool(XrAction action, int hand);
    float GetFloat(XrAction action, int hand);

    XrInstance m_instance = XR_NULL_HANDLE;
    XrSession m_session = XR_NULL_HANDLE;
    XrActionSet m_set = XR_NULL_HANDLE;
    XrPath m_hand[2] = {};

    XrAction m_gripPose = XR_NULL_HANDLE;
    XrAction m_trigger = XR_NULL_HANDLE;
    XrAction m_triggerTouch = XR_NULL_HANDLE;
    XrAction m_squeeze = XR_NULL_HANDLE;
    XrAction m_stick = XR_NULL_HANDLE;
    XrAction m_stickClick = XR_NULL_HANDLE;
    XrAction m_stickTouch = XR_NULL_HANDLE;
    XrAction m_aClick = XR_NULL_HANDLE; // A / X
    XrAction m_aTouch = XR_NULL_HANDLE;
    XrAction m_bClick = XR_NULL_HANDLE; // B / Y
    XrAction m_bTouch = XR_NULL_HANDLE;
    XrAction m_menu = XR_NULL_HANDLE;
    XrAction m_thumbrest = XR_NULL_HANDLE;
    XrAction m_haptic = XR_NULL_HANDLE;

    XrSpace m_gripSpace[2] = { XR_NULL_HANDLE, XR_NULL_HANDLE };
    bool m_ready = false;
};

} // namespace fvr
