#pragma once

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <android/hardware_buffer.h>

#include <fvr_protocol.h>

#include <cstdint>
#include <map>
#include <vector>

namespace fvr {

// OpenGL ES side: an offscreen EGL context for OpenXR, and the one shader that
// copies an eye's half of the decoded video into that eye's OpenXR swapchain image.
class Renderer
{
public:
    bool Init();
    void Shutdown();

    EGLDisplay Display() const { return m_display; }
    EGLConfig Config() const { return m_config; }
    EGLContext Context() const { return m_context; }

    // Points the video texture at a decoded picture (cheap: no copy).
    bool SetVideoBuffer(AHardwareBuffer* buffer);

    // After a new SetVideoBuffer: converts the picture to an RGB texture once, so the eye draws
    // read cheap RGB instead of converting YUV on every read. Returns false when the pass is off
    // (then DrawEye reads the decoder's picture directly).
    bool ConvertVideo(int width, int height);
    void SetRgbPass(bool on) { m_useRgbPass = on; if (!on) m_rgbReady = false; }
    // A new picture that won't be converted: draw it straight from the video (not the old copy).
    void SkipRgb() { m_rgbReady = false; }
    bool RgbPass() const { return m_useRgbPass; }

    // Draws into `target` (a swapchain GL texture). eye 0 samples the left half of
    // the video, eye 1 the right half. Without video, clears to `clearColor`.
    void DrawEye(GLuint target, int width, int height, int eye, bool haveVideo, const float clearColor[3],
        bool targetIsSrgb, const proto::EyeFoveation& foveation, int videoWidth, int videoHeight, const proto::HeadsetSettings& look);

    // Must be called when swapchains are destroyed: GL reuses texture names, and a
    // cached framebuffer would otherwise keep drawing into the old, deleted image.
    void ForgetTargets();

    // GPU fences (EGL_ANDROID_native_fence_sync), for handing decoded pictures back and forth
    // with the decoder. MakeDrawFence: a fence fd that signals once the GPU has done everything
    // asked of it so far (-1 if unsupported). GpuWait: later GPU work waits for `fd` (taken over;
    // -1 = nothing to wait for).
    bool HasFences() const { return m_createSync && m_dupFenceFd && m_waitSync && m_destroySync; }
    int MakeDrawFence();
    void GpuWait(int fd);

    // Debug capture: reads back what was just drawn into `target` as RGBA8 rows,
    // top row first.
    bool ReadTarget(GLuint target, int width, int height, std::vector<uint8_t>* rgba);

private:
    GLuint FramebufferFor(GLuint texture);

    EGLDisplay m_display = EGL_NO_DISPLAY;
    EGLConfig m_config = nullptr;
    EGLContext m_context = EGL_NO_CONTEXT;
    EGLSurface m_surface = EGL_NO_SURFACE;

    struct EyeProgram
    {
        GLuint program = 0;
        GLint uRect = -1, uLinearize = -1, uFovX = -1, uFovY = -1, uTexel = -1, uSharpen = -1, uColorOn = -1,
              uColor = -1, uShowFovea = -1;
    };
    bool BuildEyeProgram(EyeProgram* p, const char* header);
    EyeProgram m_direct;  // reads the decoder's picture (YUV, converted on every read)
    EyeProgram m_fromRgb; // reads the RGB copy (ConvertVideo)
    GLuint m_convertProgram = 0;
    GLint m_uInvSize = -1;
    GLuint m_rgbTexture = 0;
    GLuint m_rgbFbo = 0;
    int m_rgbWidth = 0, m_rgbHeight = 0;
    bool m_useRgbPass = true;
    bool m_rgbReady = false;
    GLuint m_vao = 0;
    GLuint m_videoTexture = 0;
    AHardwareBuffer* m_boundBuffer = nullptr;

    std::map<AHardwareBuffer*, EGLImageKHR> m_images;
    std::map<GLuint, GLuint> m_framebuffers;

    PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC m_getNativeClientBuffer = nullptr;
    PFNEGLCREATEIMAGEKHRPROC m_createImage = nullptr;
    PFNEGLDESTROYIMAGEKHRPROC m_destroyImage = nullptr;
    void (*m_imageTargetTexture)(GLenum, void*) = nullptr; // glEGLImageTargetTexture2DOES
    PFNEGLCREATESYNCKHRPROC m_createSync = nullptr;
    PFNEGLDESTROYSYNCKHRPROC m_destroySync = nullptr;
    PFNEGLWAITSYNCKHRPROC m_waitSync = nullptr;
    PFNEGLDUPNATIVEFENCEFDANDROIDPROC m_dupFenceFd = nullptr;
};

} // namespace fvr
