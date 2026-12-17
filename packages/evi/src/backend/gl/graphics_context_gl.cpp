#if defined(EVI_BACKEND_GL)

#include "graphics_context_gl.h"
#include "rive/renderer/gl/render_context_gl_impl.hpp"
#include "rive/renderer/gl/render_target_gl.hpp"

#if defined(__ANDROID__) || defined(EVI_PLATFORM_LINUX)
#include <EGL/egl.h>
#ifdef RIVE_DESKTOP_GL
#include "glad_custom.h"
#else
#include <GLES3/gl3.h>
#endif
#include <cstring>
#include <vector>
#endif

#if defined(EVI_PLATFORM_WEB)
#include <GLES3/gl3.h>
#include <emscripten/html5.h>
#endif

namespace evi
{

// --------------------------------------------------------------------------
// GL Frame (immediate mode — no external command buffer)
// --------------------------------------------------------------------------
class GLFrame : public Frame
{
public:
  GLFrame(rive::rcp<rive::gpu::RenderTarget> rt, uint32_t w, uint32_t h)
      : m_renderTarget(std::move(rt))
      , m_width(w)
      , m_height(h)
  {}

  rive::gpu::RenderTarget* renderTarget() override
  {
    return m_renderTarget.get();
  }
  uint32_t width() const override { return m_width; }
  uint32_t height() const override { return m_height; }

private:
  rive::rcp<rive::gpu::RenderTarget> m_renderTarget;
  uint32_t m_width;
  uint32_t m_height;
};

#if defined(__ANDROID__) || defined(EVI_PLATFORM_LINUX)

// --------------------------------------------------------------------------
// EGL-backed GL Window (shared Android + Linux X11 path).
// --------------------------------------------------------------------------
class EGLWindow : public Window
{
public:
  EGLWindow(
      EGLDisplay display,
      EGLSurface surface,
      EGLContext context,
      void* nativeWindow,
      rive::gpu::RenderContext* rc,
      uint32_t w,
      uint32_t h,
      NativeWindowOps* ops)
      : m_display(display)
      , m_surface(surface)
      , m_context(context)
      , m_nativeWindow(nativeWindow)
      , m_rc(rc)
      , m_width(w)
      , m_height(h)
      , m_ops(ops)
  {}

  void* nativeHandle() const override { return m_nativeWindow; }
  uint32_t width() const override { return m_width; }
  uint32_t height() const override { return m_height; }
  float dpiScale() const override
  {
    return m_ops != nullptr ? m_ops->dpiScale() : 1.f;
  }

  void setTitle(const char* title) override
  {
    if (m_ops != nullptr)
    {
      m_ops->setTitle(title);
    }
  }

  void setSize(uint32_t width, uint32_t height) override
  {
    if (m_ops != nullptr)
    {
      m_ops->setSize(width, height);
    }
  }

  Frame* beginFrame() override
  {
    eglMakeCurrent(m_display, m_surface, m_surface, m_context);

    // Query current surface size (handles resize).
    EGLint w, h;
    eglQuerySurface(m_display, m_surface, EGL_WIDTH, &w);
    eglQuerySurface(m_display, m_surface, EGL_HEIGHT, &h);
    m_width = static_cast<uint32_t>(w);
    m_height = static_cast<uint32_t>(h);

    if (m_width == 0 || m_height == 0)
      return nullptr;

    if (m_riveRenderTarget == nullptr ||
        m_riveRenderTarget->width() != m_width ||
        m_riveRenderTarget->height() != m_height)
    {
      // Default framebuffer (FBO 0) is the EGL surface.
      GLint sampleCount = 0;
      glGetIntegerv(GL_SAMPLES, &sampleCount);
      if (sampleCount < 1)
        sampleCount = 1;
      m_riveRenderTarget = rive::make_rcp<rive::gpu::FramebufferRenderTargetGL>(
          m_width,
          m_height,
          /*externalFramebufferID=*/0,
          sampleCount);
    }

    m_currentFrame = std::make_unique<GLFrame>(
        m_riveRenderTarget,
        m_width,
        m_height);
    return m_currentFrame.get();
  }

  void endFrame(Frame* frame) override
  {
    m_rc->flush({.renderTarget = frame->renderTarget()});
    eglSwapBuffers(m_display, m_surface);
    m_currentFrame.reset();
  }

  void updateSize(uint32_t w, uint32_t h)
  {
    m_width = w;
    m_height = h;
    m_riveRenderTarget.reset();
  }

  void setSurface(EGLSurface surface, void* nativeWindow)
  {
    m_surface = surface;
    m_nativeWindow = nativeWindow;
  }

private:
  EGLDisplay m_display;
  EGLSurface m_surface;
  EGLContext m_context;
  void* m_nativeWindow;
  rive::gpu::RenderContext* m_rc;
  rive::rcp<rive::gpu::RenderTarget> m_riveRenderTarget;
  std::unique_ptr<GLFrame> m_currentFrame;
  uint32_t m_width;
  uint32_t m_height;
  NativeWindowOps* m_ops;
};

#endif // __ANDROID__ || EVI_PLATFORM_LINUX

#if defined(EVI_PLATFORM_WEB)

// --------------------------------------------------------------------------
// Canvas-backed WebGL window. The browser presents whatever is in the
// drawing buffer when the frame callback returns, so endFrame only flushes.
// --------------------------------------------------------------------------
class CanvasGLWindow : public Window
{
public:
  CanvasGLWindow(const char* canvas, rive::gpu::RenderContext* rc)
      : m_canvas(canvas)
      , m_rc(rc)
  {
    syncSize();
  }

  uint32_t width() const override { return m_width; }
  uint32_t height() const override { return m_height; }
  float dpiScale() const override { return m_dpiScale; }

  Frame* beginFrame() override
  {
    // The page owns the canvas size; pick it up rather than have every
    // platform main push it in.
    if (syncSize())
    {
      m_riveRenderTarget.reset();
    }
    if (m_width == 0 || m_height == 0)
    {
      return nullptr;
    }
    if (m_riveRenderTarget == nullptr)
    {
      m_riveRenderTarget = rive::make_rcp<rive::gpu::FramebufferRenderTargetGL>(
          m_width,
          m_height,
          /*externalFramebufferID=*/0,
          /*sampleCount=*/1);
    }
    m_currentFrame = std::make_unique<GLFrame>(
        m_riveRenderTarget,
        m_width,
        m_height);
    return m_currentFrame.get();
  }

  void endFrame(Frame* frame) override
  {
    m_rc->flush({.renderTarget = frame->renderTarget()});
    m_currentFrame.reset();
  }

private:
  // True when the drawing buffer changed size.
  bool syncSize()
  {
    int width = 0, height = 0;
    emscripten_get_canvas_element_size(m_canvas, &width, &height);
    m_dpiScale = (float)emscripten_get_device_pixel_ratio();
    if ((uint32_t)width == m_width && (uint32_t)height == m_height)
    {
      return false;
    }
    m_width = (uint32_t)width;
    m_height = (uint32_t)height;
    return true;
  }

  const char* m_canvas;
  rive::gpu::RenderContext* m_rc;
  rive::rcp<rive::gpu::RenderTarget> m_riveRenderTarget;
  std::unique_ptr<GLFrame> m_currentFrame;
  uint32_t m_width = 0;
  uint32_t m_height = 0;
  float m_dpiScale = 1.f;
};

#endif // EVI_PLATFORM_WEB

// --------------------------------------------------------------------------
// Offscreen GL window — renders to an FBO, readback via glReadPixels.
// Used for headless mode on Linux and Android.
// --------------------------------------------------------------------------
#if defined(EVI_PLATFORM_LINUX) || defined(EVI_PLATFORM_ANDROID)

class OffscreenGLWindow : public Window
{
public:
  OffscreenGLWindow(rive::gpu::RenderContext* rc, uint32_t w, uint32_t h)
      : m_rc(rc)
      , m_width(w)
      , m_height(h)
  {
    glGenFramebuffers(1, &m_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);

    glGenTextures(1, &m_tex);
    glBindTexture(GL_TEXTURE_2D, m_tex);
    glTexImage2D(
        GL_TEXTURE_2D,
        0,
        GL_RGBA8,
        w,
        h,
        0,
        GL_RGBA,
        GL_UNSIGNED_BYTE,
        nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glFramebufferTexture2D(
        GL_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0,
        GL_TEXTURE_2D,
        m_tex,
        0);

    glGenRenderbuffers(1, &m_depthStencil);
    glBindRenderbuffer(GL_RENDERBUFFER, m_depthStencil);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, w, h);
    glFramebufferRenderbuffer(
        GL_FRAMEBUFFER,
        GL_DEPTH_STENCIL_ATTACHMENT,
        GL_RENDERBUFFER,
        m_depthStencil);
  }

  ~OffscreenGLWindow() override
  {
    if (m_tex)
      glDeleteTextures(1, &m_tex);
    if (m_depthStencil)
      glDeleteRenderbuffers(1, &m_depthStencil);
    if (m_fbo)
      glDeleteFramebuffers(1, &m_fbo);
  }

  bool isOffscreen() const override { return true; }
  uint32_t width() const override { return m_width; }
  uint32_t height() const override { return m_height; }

  Frame* beginFrame() override
  {
    glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);
    if (!m_riveRenderTarget)
    {
      m_riveRenderTarget = rive::make_rcp<rive::gpu::FramebufferRenderTargetGL>(
          m_width,
          m_height,
          m_fbo,
          /*sampleCount=*/1);
    }
    m_currentFrame = std::make_unique<GLFrame>(
        m_riveRenderTarget,
        m_width,
        m_height);
    return m_currentFrame.get();
  }

  void endFrame(Frame* frame) override
  {
    m_rc->flush({.renderTarget = frame->renderTarget()});
    glFinish();
    m_currentFrame.reset();
  }

  bool readPixels(uint8_t* dst, size_t dstSize) override
  {
    if (dstSize < requiredReadbackBytes())
      return false;
    glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);

    // glReadPixels is bottom-left origin; flip rows during copy-out
    // to match evi's top-left convention (same as testing_window_egl).
    std::vector<uint8_t> tmp(m_width * m_height * 4);
    glReadPixels(
        0,
        0,
        m_width,
        m_height,
        GL_RGBA,
        GL_UNSIGNED_BYTE,
        tmp.data());
    for (uint32_t y = 0; y < m_height; ++y)
    {
      const uint8_t* src = tmp.data() + (m_height - 1 - y) * m_width * 4;
      memcpy(dst + y * m_width * 4, src, m_width * 4);
    }
    return true;
  }

  size_t requiredReadbackBytes() const override
  {
    return m_width * m_height * 4;
  }

private:
  rive::gpu::RenderContext* m_rc;
  rive::rcp<rive::gpu::RenderTarget> m_riveRenderTarget;
  std::unique_ptr<GLFrame> m_currentFrame;
  uint32_t m_width;
  uint32_t m_height;
  GLuint m_fbo = 0;
  GLuint m_tex = 0;
  GLuint m_depthStencil = 0;
};

#endif // EVI_PLATFORM_LINUX || EVI_PLATFORM_ANDROID

// --------------------------------------------------------------------------
// GLGraphicsContext
// --------------------------------------------------------------------------
GLGraphicsContext::GLGraphicsContext()
{
#if defined(__ANDROID__) || defined(EVI_PLATFORM_LINUX)
  // The platform layer bootstraps EGL before this constructor in the app
  // flow; a direct factory call on a headless host arrives with no context
  // current, where GL entry points are garbage and MakeContext crashes on
  // the first unresolved pointer. No current context means no device.
  if (eglGetCurrentContext() == EGL_NO_CONTEXT)
  {
    return;
  }
#endif
  // A half-broken setup can still reach here with GL limping: an empty
  // version string means the same thing.
  const char* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
  if (version == nullptr || version[0] == '\0')
  {
    return;
  }
  m_renderContext = rive::gpu::RenderContextGLImpl::MakeContext();
}

std::unique_ptr<Window> GLGraphicsContext::createWindow(const WindowDesc& desc)
{
#if defined(EVI_PLATFORM_WEB)
  // The WebGL context is already current: main_web.cpp has to create it
  // before this context, since MakeContext() needs GL up.
  return std::make_unique<CanvasGLWindow>("#canvas", m_renderContext.get());
#else
  return nullptr; // Platform layer calls createWindowWithEGL() instead.
#endif
}

std::unique_ptr<Window> GLGraphicsContext::createOffscreenWindow(
    const OffscreenWindowDesc& desc)
{
#if defined(EVI_PLATFORM_LINUX) || defined(EVI_PLATFORM_ANDROID)
  return std::make_unique<OffscreenGLWindow>(
      m_renderContext.get(),
      desc.width,
      desc.height);
#else
  return nullptr;
#endif
}

#if defined(__ANDROID__) || defined(EVI_PLATFORM_LINUX)
std::unique_ptr<Window> GLGraphicsContext::createWindowWithEGL(
    void* eglDisplay,
    void* eglSurface,
    void* eglContext,
    void* nativeWindow,
    uint32_t width,
    uint32_t height,
    NativeWindowOps* ops)
{
  return std::make_unique<EGLWindow>(
      static_cast<EGLDisplay>(eglDisplay),
      static_cast<EGLSurface>(eglSurface),
      static_cast<EGLContext>(eglContext),
      nativeWindow,
      m_renderContext.get(),
      width,
      height,
      ops);
}

void GLGraphicsContext::setEGLSurface(
    Window* window,
    void* eglSurface,
    void* nativeWindow)
{
  static_cast<EGLWindow*>(window)->setSurface(
      static_cast<EGLSurface>(eglSurface),
      nativeWindow);
}
#endif

} // namespace evi

std::unique_ptr<evi::GraphicsContext> evi_make_gl_context()
{
  return std::make_unique<evi::GLGraphicsContext>();
}

#endif // EVI_BACKEND_GL
