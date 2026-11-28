// fvrctl - talks to the running FragmentsVR driver through SteamVR.
//
//   fvrctl status            current frame rate, bitrate, encode time
//   fvrctl keyframe          force the next frame to be a keyframe
//   fvrctl record [seconds]  save the next N seconds of video as .h265 (default 5)
//
// Connects as a background app, so it never launches SteamVR or takes over the headset.

#include <openvr.h>

#include <cmath>
#include <cstdio>
#include <string>

int main(int argc, char** argv)
{
    std::string request = argc > 1 ? argv[1] : "status";
    for (int i = 2; i < argc; ++i)
        request += std::string(" ") + argv[i];

    vr::EVRInitError err = vr::VRInitError_None;
    vr::IVRSystem* system = vr::VR_Init(&err, vr::VRApplication_Background);
    if (err != vr::VRInitError_None || !system) {
        std::fprintf(stderr, "Can't reach SteamVR (%s). Is it running?\n",
            vr::VR_GetVRInitErrorAsEnglishDescription(err));
        return 1;
    }

    if (request == "devices") {
        // Every device SteamVR knows: what it is, whether it's tracking, where it is,
        // and (for controllers) the raw button/axis state.
        vr::TrackedDevicePose_t poses[vr::k_unMaxTrackedDeviceCount];
        system->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding, 0.0f, poses, vr::k_unMaxTrackedDeviceCount);
        for (uint32_t i = 0; i < vr::k_unMaxTrackedDeviceCount; ++i) {
            const vr::ETrackedDeviceClass cls = system->GetTrackedDeviceClass(i);
            if (cls == vr::TrackedDeviceClass_Invalid)
                continue;
            char model[128]{}, serial[64]{};
            system->GetStringTrackedDeviceProperty(i, vr::Prop_ModelNumber_String, model, sizeof(model));
            system->GetStringTrackedDeviceProperty(i, vr::Prop_SerialNumber_String, serial, sizeof(serial));
            const vr::HmdMatrix34_t& m = poses[i].mDeviceToAbsoluteTracking;
            std::printf("#%u %-34s %-18s connected %d valid %d  pos (%.2f, %.2f, %.2f)\n", i, model, serial,
                poses[i].bDeviceIsConnected, poses[i].bPoseIsValid, m.m[0][3], m.m[1][3], m.m[2][3]);
            if (cls == vr::TrackedDeviceClass_Controller) {
                vr::VRControllerState_t st{};
                if (system->GetControllerState(i, &st, sizeof(st)))
                    std::printf("    buttons pressed 0x%llx touched 0x%llx  axis0 (%.2f, %.2f) axis1 %.2f axis2 %.2f\n",
                        static_cast<unsigned long long>(st.ulButtonPressed),
                        static_cast<unsigned long long>(st.ulButtonTouched), st.rAxis[0].x, st.rAxis[0].y,
                        st.rAxis[1].x, st.rAxis[2].x);
            }
        }
        vr::VR_Shutdown();
        return 0;
    }

    if (request == "display") {
        // What SteamVR itself believes about the headset's display - what games render with.
        uint32_t w = 0, h = 0;
        system->GetRecommendedRenderTargetSize(&w, &h);
        std::printf("render target per eye: %ux%u\n", w, h);
        for (int eye = 0; eye < 2; ++eye) {
            float l, r, t, b;
            system->GetProjectionRaw(static_cast<vr::EVREye>(eye), &l, &r, &t, &b);
            const vr::HmdMatrix34_t e = system->GetEyeToHeadTransform(static_cast<vr::EVREye>(eye));
            std::printf("%s eye: tan L %.3f R %.3f T %.3f B %.3f  (deg L %.1f R %.1f U %.1f D %.1f), eye offset x %.4f\n",
                // OpenVR raw: "top" is the downward edge, "bottom" the upward edge.
                eye == 0 ? "left " : "right", l, r, t, b, std::atan(l) * 57.2958, std::atan(r) * 57.2958,
                std::atan(b) * 57.2958, -std::atan(t) * 57.2958, e.m[0][3]);
        }
        vr::VR_Shutdown();
        return 0;
    }

    vr::IVRDebug* debug = vr::VRDebug();
    if (!debug) {
        std::fprintf(stderr, "SteamVR's debug interface isn't available.\n");
        vr::VR_Shutdown();
        return 1;
    }

    char response[4096]{};
    debug->DriverDebugRequest(vr::k_unTrackedDeviceIndex_Hmd, request.c_str(), response, sizeof(response));
    std::printf("%s\n", response);

    vr::VR_Shutdown();
    return std::string(response).rfind("error", 0) == 0 ? 2 : 0;
}
