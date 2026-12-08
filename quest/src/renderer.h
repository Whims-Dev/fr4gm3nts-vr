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

    GLuint m_program = 0;
    GLint m_uRect = -1;
    GLint m_uLinearize = -1;
    GLint m_uFovX = -1;
    GLint m_uFovY = -1;
    GLint m_uTexel = -1;
    GLint m_uSharpen = -1;
    GLint m_uColorOn = -1;
    GLint m_uColor = -1;
    GLint m_uShowFovea = -1;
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
