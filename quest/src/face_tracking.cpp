#include "face_tracking.h"

#include "common.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace fvr {

void FaceTracking::Init(XrInstance instance, XrSession session, bool eyeExtension, bool faceExtension)
{
    m_instance = instance;
    m_session = session;
    m_eyeExt = eyeExtension;
    m_faceExt = faceExtension;
    auto load = [&](const char* name, auto* fn) {
        xrGetInstanceProcAddr(instance, name, reinterpret_cast<PFN_xrVoidFunction*>(fn));
    };
    if (m_eyeExt) {
        load("xrCreateEyeTrackerFB", &m_createEye);
        load("xrDestroyEyeTrackerFB", &m_destroyEye);
        load("xrGetEyeGazesFB", &m_getGazes);
    }
    if (m_faceExt) {
        load("xrCreateFaceTracker2FB", &m_createFace);
        load("xrDestroyFaceTracker2FB", &m_destroyFace);
        load("xrGetFaceExpressionWeights2FB", &m_getWeights);
    }
    TryCreateTrackers();
}

void FaceTracking::TryCreateTrackers()
{
    if (m_eyeExt && m_createEye && m_eyeTracker == XR_NULL_HANDLE) {
        XrEyeTrackerCreateInfoFB ci{ XR_TYPE_EYE_TRACKER_CREATE_INFO_FB };
        const XrResult r = m_createEye(m_session, &ci, &m_eyeTracker);
        if (XR_SUCCEEDED(r)) {
            LOGI("eye tracking on");
        } else {
            m_eyeTracker = XR_NULL_HANDLE;
            if (!m_loggedEyeFailure)
                LOGW("eye tracking not available yet (%d) - permission or headset setting", r);
            m_loggedEyeFailure = true;
        }
    }
    if (m_faceExt && m_createFace && m_faceTracker == XR_NULL_HANDLE) {
        XrFaceTrackingDataSource2FB source = XR_FACE_TRACKING_DATA_SOURCE2_VISUAL_FB;
        XrFaceTrackerCreateInfo2FB ci{ XR_TYPE_FACE_TRACKER_CREATE_INFO2_FB };
        ci.faceExpressionSet = XR_FACE_EXPRESSION_SET2_DEFAULT_FB;
        ci.requestedDataSourceCount = 1;
        ci.requestedDataSources = &source;
        const XrResult r = m_createFace(m_session, &ci, &m_faceTracker);
        if (XR_SUCCEEDED(r)) {
            LOGI("face tracking on");
        } else {
            m_faceTracker = XR_NULL_HANDLE;
            if (!m_loggedFaceFailure)
                LOGW("face tracking not available yet (%d) - permission or headset setting", r);
            m_loggedFaceFailure = true;
        }
    }
}

void FaceTracking::Shutdown()
{
    if (m_eyeTracker != XR_NULL_HANDLE && m_destroyEye)
        m_destroyEye(m_eyeTracker);
    if (m_faceTracker != XR_NULL_HANDLE && m_destroyFace)
        m_destroyFace(m_faceTracker);
    m_eyeTracker = XR_NULL_HANDLE;
    m_faceTracker = XR_NULL_HANDLE;
}

bool FaceTracking::Read(XrSpace viewSpace, XrTime time, proto::FacePacket* out)
{
    *out = {};
    out->type = static_cast<uint8_t>(proto::StreamType::Face);
    out->sampleTimeUs = NowUs();
    for (auto& q : out->gaze) {
        q[0] = q[1] = q[2] = 0.0f;
        q[3] = 1.0f;
    }

    if (m_eyeTracker != XR_NULL_HANDLE) {
        // Gaze relative to the head: asking in view space gives exactly that.
        XrEyeGazesInfoFB info{ XR_TYPE_EYE_GAZES_INFO_FB };
        info.baseSpace = viewSpace;
        info.time = time;
        XrEyeGazesFB gazes{ XR_TYPE_EYE_GAZES_FB };
        if (XR_SUCCEEDED(m_getGazes(m_eyeTracker, &info, &gazes))) {
            for (int eye = 0; eye < 2; ++eye) {
                if (!gazes.gaze[eye].isValid)
                    continue;
                const XrQuaternionf& q = gazes.gaze[eye].gazePose.orientation;
                out->gaze[eye][0] = q.x;
                out->gaze[eye][1] = q.y;
                out->gaze[eye][2] = q.z;
                out->gaze[eye][3] = q.w;
                out->flags |= eye == 0 ? proto::FaceGazeLeftValid : proto::FaceGazeRightValid;
            }
        }
    }

    if (m_faceTracker != XR_NULL_HANDLE) {
        float weights[proto::kFaceExpressionCount] = {};
        float confidences[2] = {};
        XrFaceExpressionInfo2FB info{ XR_TYPE_FACE_EXPRESSION_INFO2_FB };
        info.time = time;
        XrFaceExpressionWeights2FB w{ XR_TYPE_FACE_EXPRESSION_WEIGHTS2_FB };
        w.weightCount = proto::kFaceExpressionCount;
        w.weights = weights;
        w.confidenceCount = 2;
        w.confidences = confidences;
        if (XR_SUCCEEDED(m_getWeights(m_faceTracker, &info, &w)) && w.isValid) {
            for (uint32_t i = 0; i < proto::kFaceExpressionCount; ++i)
                out->expressions[i] = static_cast<uint8_t>(std::lround(std::clamp(weights[i], 0.0f, 1.0f) * 255.0f));
            out->lowerFaceConfidence = static_cast<uint8_t>(std::lround(std::clamp(confidences[0], 0.0f, 1.0f) * 255.0f));
            out->upperFaceConfidence = static_cast<uint8_t>(std::lround(std::clamp(confidences[1], 0.0f, 1.0f) * 255.0f));
            out->flags |= proto::FaceExpressionsValid;
        }
    }
    return out->flags != 0;
}

} // namespace fvr
