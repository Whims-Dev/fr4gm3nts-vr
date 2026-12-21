#include "renderer.h"

#include "common.h"

#include <GLES2/gl2ext.h>

#include <cstring>
#include <unistd.h>

namespace fvr {

namespace {

const char* kVertexShader = R"(#version 300 es
out vec2 vView;
void main() {
    // One triangle that covers the whole target.
    vec2 pos = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2)) * 2.0 - 1.0;
    vec2 screen = pos * 0.5 + 0.5;          // 0..1, origin bottom-left (GL)
    vView = vec2(screen.x, 1.0 - screen.y); // eye view position, rows top to bottom like the video
    gl_Position = vec4(pos, 0.0, 1.0);
}
)";

// The eye shader is built twice: reading the decoder's picture directly (samplerExternalOES, every
// read converts YUV to RGB) or reading the RGB copy made by kConvertShader (sampler2D, cheap reads).
const char* kExternalHeader = R"(#version 300 es
#extension GL_OES_EGL_image_external_essl3 : require
precision highp float;
#define VIDEO_SAMPLER samplerExternalOES
)";
const char* kRgbHeader = R"(#version 300 es
precision highp float;
#define VIDEO_SAMPLER sampler2D
)";

// Converts a new decoded picture to RGB once (one read per video pixel), into a texture of the
// same size and orientation: the eye shader's 3 sharpening reads then cost little. Reading the
// YUV picture 3 times per eye pixel at the panel's size was most of our GPU time (2026-12-08).
const char* kConvertShader = R"(#version 300 es
#extension GL_OES_EGL_image_external_essl3 : require
precision highp float;
uniform samplerExternalOES uVideo;
uniform vec2 uInvSize; // 1 / video size
out vec4 outColor;
void main() {
    outColor = vec4(texture(uVideo, gl_FragCoord.xy * uInvSize).rgb, 1.0);
}
)";

const char* kFragmentShader = R"(
uniform VIDEO_SAMPLER uVideo;
uniform int uLinearize;
uniform vec4 uRect; // this eye's part of the video: x offset, y offset, x scale, y scale
uniform vec4 uFovX; // foveation (fvr::proto::FoveateAxis): srcStart, srcEnd, encStart, encEnd
uniform vec4 uFovY;
uniform vec2 uTexel;    // one video pixel, in texture coordinates
uniform float uSharpen; // 0 = off
uniform int uColorOn;   // 1 = apply uColor
uniform vec4 uColor;    // gamma, brightness, contrast, saturation
uniform int uShowFovea; // 1 = outline the sharp area (debug)
in vec2 vView;
out vec4 outColor;

float Foveate(float s, vec4 f) {
    if (s < f.x) return f.x > 0.0 ? s * (f.z / f.x) : f.z;
    if (s <= f.y) return f.z + (s - f.x) * ((f.w - f.z) / (f.y - f.x));
    return f.y < 1.0 ? f.w + (s - f.y) * ((1.0 - f.w) / (1.0 - f.y)) : f.w;
}

void main() {
    // Where in the (foveated) video this spot of the real view was packed.
    vec2 enc = vec2(Foveate(vView.x, uFovX), Foveate(vView.y, uFovY));
    vec2 uv = uRect.xy + enc * uRect.zw;
    vec3 c = texture(uVideo, uv).rgb; // sRGB-encoded, as SteamVR produced it
    if (uSharpen > 0.0) {
        // Light sharpening to undo the softening of the resampling steps (same idea as
        // Steam Link's). Two reads half a pixel off diagonally: bilinear filtering makes
        // each one the average of a 2x2 block, so together they cover the 3x3 around this
        // pixel with 3 reads instead of 5 (every read of the video costs a YUV->RGB
        // conversion; 5 of them pushed the GPU into tearing). Clamped to their range so
        // it can't add halos.
        vec3 a = texture(uVideo, uv + 0.5 * uTexel).rgb;
        vec3 b = texture(uVideo, uv - 0.5 * uTexel).rgb;
        vec3 blur = (a + b) * 0.5;
        vec3 lo = min(c, min(a, b));
        vec3 hi = max(c, max(a, b));
        c = clamp(c + uSharpen * 2.5 * (c - blur), lo, hi);
    }
    if (uColorOn == 1) {
        // On the sRGB-encoded values, so the sliders feel even across dark and light.
        c = pow(max(c, vec3(0.0)), vec3(1.0 / uColor.x));
        c = (c - 0.5) * uColor.z + 0.5 + uColor.y;
        float luma = dot(c, vec3(0.2126, 0.7152, 0.0722));
        c = clamp(mix(vec3(luma), c, uColor.w), 0.0, 1.0);
    }
    if (uShowFovea == 1) {
        // The sharp area is the rectangle [srcStart, srcEnd] on each axis of the real view.
        vec2 lo = vec2(uFovX.x, uFovY.x);
        vec2 hi = vec2(uFovX.y, uFovY.y);
        vec2 px = fwidth(vView) * 3.0; // ~3 pixels
        bool inside = all(greaterThanEqual(vView, lo)) && all(lessThanEqual(vView, hi));
        if (inside && (any(lessThan(vView - lo, px)) || any(lessThan(hi - vView, px))))
            c = mix(c, vec3(0.36, 0.88, 0.92), 0.85);
        // Circle at its center, round on screen (pixels aren't square in view units).
        vec2 d = (vView - (lo + hi) * 0.5) / px;
        float ring = abs(length(d) - 9.0); // radius ~27 pixels
        if (ring < 1.0)
            c = mix(c, vec3(0.89, 0.36, 0.85), 0.9);
    }
    // Dither: under half a step of 8-bit noise, so dark gradients (few brightness steps
    // to work with) blend smoothly instead of showing bands and blocks.
    float noise = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    c += (noise - 0.5) / 255.0;
    if (uLinearize == 1) {
        // The swapchain is sRGB, so the GPU re-encodes on write; hand it linear values.
        c = max(c, vec3(0.0));
        c = mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));
    }
    outColor = vec4(c, 1.0);
}
)";

GLuint Compile(GLenum type, const char* src, const char* header = nullptr)
{
    GLuint s = glCreateShader(type);
    const char* parts[2] = { header ? header : "", src };
    glShaderSource(s, 2, parts, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        LOGE("shader compile failed: %s", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

} // namespace

bool Renderer::BuildEyeProgram(EyeProgram* p, const char* header)
{
    GLuint vs = Compile(GL_VERTEX_SHADER, kVertexShader);
    GLuint fs = Compile(GL_FRAGMENT_SHADER, kFragmentShader, header);
    if (!vs || !fs)
        return false;
    p->program = glCreateProgram();
    glAttachShader(p->program, vs);
    glAttachShader(p->program, fs);
    glLinkProgram(p->program);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint linked = 0;
    glGetProgramiv(p->program, GL_LINK_STATUS, &linked);
    if (!linked) {
        LOGE("shader link failed");
        return false;
    }
    p->uRect = glGetUniformLocation(p->program, "uRect");
    p->uLinearize = glGetUniformLocation(p->program, "uLinearize");
    p->uFovX = glGetUniformLocation(p->program, "uFovX");
    p->uFovY = glGetUniformLocation(p->program, "uFovY");
    p->uTexel = glGetUniformLocation(p->program, "uTexel");
    p->uSharpen = glGetUniformLocation(p->program, "uSharpen");
    p->uColorOn = glGetUniformLocation(p->program, "uColorOn");
    p->uColor = glGetUniformLocation(p->program, "uColor");
    p->uShowFovea = glGetUniformLocation(p->program, "uShowFovea");
    glUseProgram(p->program);
    glUniform1i(glGetUniformLocation(p->program, "uVideo"), 0);
    return true;
}

bool Renderer::Init()
{
    m_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(m_display, nullptr, nullptr)) {
        LOGE("eglInitialize failed");
        return false;
    }

    const EGLint configAttribs[] = {
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR,
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_NONE,
    };
    EGLint count = 0;
    if (!eglChooseConfig(m_display, configAttribs, &m_config, 1, &count) || count == 0) {
        LOGE("no suitable EGL config");
        return false;
    }
    const EGLint contextAttribs[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
    m_context = eglCreateContext(m_display, m_config, EGL_NO_CONTEXT, contextAttribs);
    const EGLint pbufferAttribs[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
    m_surface = eglCreatePbufferSurface(m_display, m_config, pbufferAttribs);
    if (m_context == EGL_NO_CONTEXT || m_surface == EGL_NO_SURFACE ||
        !eglMakeCurrent(m_display, m_surface, m_surface, m_context)) {
        LOGE("EGL context setup failed (0x%x)", eglGetError());
        return false;
    }

    m_getNativeClientBuffer = reinterpret_cast<PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC>(
        eglGetProcAddress("eglGetNativeClientBufferANDROID"));
    m_createImage = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
    m_destroyImage = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
    m_imageTargetTexture = reinterpret_cast<void (*)(GLenum, void*)>(eglGetProcAddress("glEGLImageTargetTexture2DOES"));
    m_createSync = reinterpret_cast<PFNEGLCREATESYNCKHRPROC>(eglGetProcAddress("eglCreateSyncKHR"));
    m_destroySync = reinterpret_cast<PFNEGLDESTROYSYNCKHRPROC>(eglGetProcAddress("eglDestroySyncKHR"));
    m_waitSync = reinterpret_cast<PFNEGLWAITSYNCKHRPROC>(eglGetProcAddress("eglWaitSyncKHR"));
    m_dupFenceFd = reinterpret_cast<PFNEGLDUPNATIVEFENCEFDANDROIDPROC>(eglGetProcAddress("eglDupNativeFenceFDANDROID"));
    LOGI("GPU fences: %s", HasFences() ? "available" : "NOT available");
    if (!m_getNativeClientBuffer || !m_createImage || !m_destroyImage || !m_imageTargetTexture) {
        LOGE("missing EGL image extensions");
        return false;
    }

    if (!BuildEyeProgram(&m_direct, kExternalHeader) || !BuildEyeProgram(&m_fromRgb, kRgbHeader))
        return false;
    {
        GLuint vs = Compile(GL_VERTEX_SHADER, kVertexShader);
        GLuint fs = Compile(GL_FRAGMENT_SHADER, kConvertShader);
        if (!vs || !fs)
            return false;
        m_convertProgram = glCreateProgram();
        glAttachShader(m_convertProgram, vs);
        glAttachShader(m_convertProgram, fs);
        glLinkProgram(m_convertProgram);
        glDeleteShader(vs);
        glDeleteShader(fs);
        GLint linked = 0;
        glGetProgramiv(m_convertProgram, GL_LINK_STATUS, &linked);
        if (!linked) {
            LOGE("convert shader link failed");
            return false;
        }
        m_uInvSize = glGetUniformLocation(m_convertProgram, "uInvSize");
        glUseProgram(m_convertProgram);
        glUniform1i(glGetUniformLocation(m_convertProgram, "uVideo"), 0);
    }

    glGenVertexArrays(1, &m_vao);
    glGenTextures(1, &m_videoTexture);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, m_videoTexture);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    LOGI("GL ready: %s / %s", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    return true;
}

void Renderer::Shutdown()
{
    if (m_display == EGL_NO_DISPLAY)
        return;
    for (auto& [buffer, image] : m_images)
        m_destroyImage(m_display, image);
    m_images.clear();
    for (auto& [tex, fbo] : m_framebuffers)
        glDeleteFramebuffers(1, &fbo);
    m_framebuffers.clear();
    if (m_videoTexture)
        glDeleteTextures(1, &m_videoTexture);
    if (m_vao)
        glDeleteVertexArrays(1, &m_vao);
    for (GLuint prog : { m_direct.program, m_fromRgb.program, m_convertProgram })
        if (prog)
            glDeleteProgram(prog);
    if (m_rgbFbo)
        glDeleteFramebuffers(1, &m_rgbFbo);
    if (m_rgbTexture)
        glDeleteTextures(1, &m_rgbTexture);
    eglMakeCurrent(m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (m_surface != EGL_NO_SURFACE)
        eglDestroySurface(m_display, m_surface);
    if (m_context != EGL_NO_CONTEXT)
        eglDestroyContext(m_display, m_context);
    eglTerminate(m_display);
    m_display = EGL_NO_DISPLAY;
}

bool Renderer::SetVideoBuffer(AHardwareBuffer* buffer)
{
    if (buffer == m_boundBuffer)
        return true;

    auto it = m_images.find(buffer);
    if (it == m_images.end()) {
        // The image reader cycles through a few buffers; one EGLImage each, made once.
        if (m_images.size() > 8) {
            for (auto& [b, img] : m_images)
                m_destroyImage(m_display, img);
            m_images.clear();
        }
        EGLClientBuffer client = m_getNativeClientBuffer(buffer);
        const EGLint attribs[] = { EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE };
        EGLImageKHR image = m_createImage(m_display, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, client, attribs);
        if (image == EGL_NO_IMAGE_KHR) {
            LOGE("eglCreateImageKHR failed (0x%x)", eglGetError());
            return false;
        }
        it = m_images.emplace(buffer, image).first;
    }
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, m_videoTexture);
    m_imageTargetTexture(GL_TEXTURE_EXTERNAL_OES, it->second);
    m_boundBuffer = buffer;
    return true;
}

int Renderer::MakeDrawFence()
{
    if (!HasFences())
        return -1;
    const EGLint attribs[] = { EGL_SYNC_NATIVE_FENCE_FD_ANDROID, EGL_NO_NATIVE_FENCE_FD_ANDROID, EGL_NONE };
    EGLSyncKHR sync = m_createSync(m_display, EGL_SYNC_NATIVE_FENCE_ANDROID, attribs);
    if (sync == EGL_NO_SYNC_KHR)
        return -1;
    glFlush(); // (the fence only gets its fd once it's been sent to the GPU)
    const int fd = m_dupFenceFd(m_display, sync);
    m_destroySync(m_display, sync);
    return fd == EGL_NO_NATIVE_FENCE_FD_ANDROID ? -1 : fd;
}

void Renderer::GpuWait(int fd)
{
    if (fd < 0)
        return;
    if (!HasFences()) {
        close(fd);
        return;
    }
    const EGLint attribs[] = { EGL_SYNC_NATIVE_FENCE_FD_ANDROID, fd, EGL_NONE };
    EGLSyncKHR sync = m_createSync(m_display, EGL_SYNC_NATIVE_FENCE_ANDROID, attribs); // (takes the fd)
    if (sync == EGL_NO_SYNC_KHR) {
        close(fd);
        return;
    }
    m_waitSync(m_display, sync, 0);
    m_destroySync(m_display, sync);
}

void Renderer::ForgetTargets()
{
    for (auto& [tex, fbo] : m_framebuffers)
        glDeleteFramebuffers(1, &fbo);
    m_framebuffers.clear();
}

bool Renderer::ReadTarget(GLuint target, int width, int height, std::vector<uint8_t>* rgba)
{
    glBindFramebuffer(GL_FRAMEBUFFER, FramebufferFor(target));
    std::vector<uint8_t> bottomUp(static_cast<size_t>(width) * height * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, bottomUp.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    const GLenum err = glGetError();
    if (err != GL_NO_ERROR) {
        LOGE("glReadPixels failed (0x%x)", err);
        return false;
    }
    // GL rows start at the bottom; flip so the file reads top to bottom like an image.
    rgba->resize(bottomUp.size());
    const size_t row = static_cast<size_t>(width) * 4;
    for (int y = 0; y < height; ++y)
        std::memcpy(rgba->data() + y * row, bottomUp.data() + (height - 1 - y) * row, row);
    return true;
}

GLuint Renderer::FramebufferFor(GLuint texture)
{
    auto it = m_framebuffers.find(texture);
    if (it != m_framebuffers.end())
        return it->second;
    GLuint fbo = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        LOGE("swapchain framebuffer incomplete");
    m_framebuffers.emplace(texture, fbo);
    return fbo;
}

bool Renderer::ConvertVideo(int width, int height)
{
    m_rgbReady = false;
    if (!m_useRgbPass || width <= 0 || height <= 0)
        return false;
    if (width != m_rgbWidth || height != m_rgbHeight) {
        if (m_rgbFbo)
            glDeleteFramebuffers(1, &m_rgbFbo);
        if (m_rgbTexture)
            glDeleteTextures(1, &m_rgbTexture);
        glGenTextures(1, &m_rgbTexture);
        glBindTexture(GL_TEXTURE_2D, m_rgbTexture);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenFramebuffers(1, &m_rgbFbo);
        glBindFramebuffer(GL_FRAMEBUFFER, m_rgbFbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_rgbTexture, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            LOGE("RGB copy framebuffer incomplete: drawing straight from the video");
            m_useRgbPass = false;
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            return false;
        }
        m_rgbWidth = width;
        m_rgbHeight = height;
        LOGI("RGB copy of the video: %dx%d", width, height);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, m_rgbFbo);
    glViewport(0, 0, width, height);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glUseProgram(m_convertProgram);
    glUniform2f(m_uInvSize, 1.0f / width, 1.0f / height);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, m_videoTexture);
    glBindVertexArray(m_vao);
    const GLenum discard = GL_COLOR_ATTACHMENT0;
    glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &discard); // every pixel is rewritten: don't load the old ones
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    m_rgbReady = true;
    return true;
}

void Renderer::DrawEye(GLuint target, int width, int height, int eye, bool haveVideo, const float clearColor[3],
    bool targetIsSrgb, const proto::EyeFoveation& fov, int videoWidth, int videoHeight, const proto::HeadsetSettings& look)
{
    glBindFramebuffer(GL_FRAMEBUFFER, FramebufferFor(target));
    glViewport(0, 0, width, height);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);

    if (!haveVideo) {
        glClearColor(clearColor[0], clearColor[1], clearColor[2], 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
    } else {
        // Every pixel is drawn over: say so, or the tiled GPU first loads the old picture (a whole eye's worth of
        // memory reads per eye, every frame).
        const GLenum color = GL_COLOR_ATTACHMENT0;
        glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &color);
        const bool rgb = m_useRgbPass && m_rgbReady;
        const EyeProgram& p = rgb ? m_fromRgb : m_direct;
        glUseProgram(p.program);
        glUniform4f(p.uRect, eye == 0 ? 0.0f : 0.5f, 0.0f, 0.5f, 1.0f);
        glUniform1i(p.uLinearize, targetIsSrgb ? 1 : 0);
        glUniform4f(p.uFovX, fov.srcStartX, fov.srcEndX, fov.encStartX, fov.encEndX);
        glUniform4f(p.uFovY, fov.srcStartY, fov.srcEndY, fov.encStartY, fov.encEndY);
        glUniform2f(p.uTexel, videoWidth > 0 ? 1.0f / videoWidth : 0.0f, videoHeight > 0 ? 1.0f / videoHeight : 0.0f);
        glUniform1f(p.uSharpen, look.sharpening);
        const bool neutral = look.gamma == 1.0f && look.brightness == 0.0f && look.contrast == 1.0f && look.saturation == 1.0f;
        glUniform1i(p.uColorOn, neutral ? 0 : 1);
        glUniform4f(p.uColor, look.gamma, look.brightness, look.contrast, look.saturation);
        glUniform1i(p.uShowFovea, (look.debugFlags & proto::DebugShowFovea) ? 1 : 0);
        glActiveTexture(GL_TEXTURE0);
        if (rgb)
            glBindTexture(GL_TEXTURE_2D, m_rgbTexture);
        else
            glBindTexture(GL_TEXTURE_EXTERNAL_OES, m_videoTexture);
        glBindVertexArray(m_vao);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

} // namespace fvr
