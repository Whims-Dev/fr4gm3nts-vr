#pragma once

#include <fvr_protocol.h>

#include <openxr/openxr.h>

namespace fvr {

// Quest Pro eye and face tracking through Meta's OpenXR extensions:
//   XR_FB_eye_tracking_social - where each eye is looking
//   XR_FB_face_tracking2      - 70 expression weights (brows, eyes, cheeks, jaw, lips, tongue)
// Both need the user to allow eye/face tracking for the app (Android permissions) and to
// have it enabled in the headset's settings; until then they quietly report nothing.
class FaceTracking
{
public:
    void Init(XrInstance instance, XrSession session, bool eyeExtension, bool faceExtension);
    void Shutdown();

    // Creating the trackers fails until permission is granted; call this now and then.
    void TryCreateTrackers();

    // Fills a packet for `time`. False if neither eyes nor face produced data.
    bool Read(XrSpace viewSpace, XrTime time, proto::FacePacket* out);

    bool EyesActive() const { return m_eyeTracker != XR_NULL_HANDLE; }
    bool FaceActive() const { return m_faceTracker != XR_NULL_HANDLE; }

private:
    XrInstance m_instance = XR_NULL_HANDLE;
    XrSession m_session = XR_NULL_HANDLE;
    bool m_eyeExt = false;
    bool m_faceExt = false;

    XrEyeTrackerFB m_eyeTracker = XR_NULL_HANDLE;
    XrFaceTracker2FB m_faceTracker = XR_NULL_HANDLE;

    PFN_xrCreateEyeTrackerFB m_createEye = nullptr;
    PFN_xrDestroyEyeTrackerFB m_destroyEye = nullptr;
    PFN_xrGetEyeGazesFB m_getGazes = nullptr;
    PFN_xrCreateFaceTracker2FB m_createFace = nullptr;
    PFN_xrDestroyFaceTracker2FB m_destroyFace = nullptr;
    PFN_xrGetFaceExpressionWeights2FB m_getWeights = nullptr;

    bool m_loggedEyeFailure = false;
    bool m_loggedFaceFailure = false;
};

} // namespace fvr
