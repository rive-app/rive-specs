#ifndef _EVI_GRAPHICS_CONTEXT_GL_H_
#define _EVI_GRAPHICS_CONTEXT_GL_H_

#if defined(EVI_BACKEND_GL)

#include "../native_window_ops.h"
#include "evi/graphics_context.hpp"

namespace evi
{

class GLGraphicsContext : public GraphicsContext
{
public:
  GLGraphicsContext();

  Backend backend() const override { return Backend::GL; }

  std::unique_ptr<Window> createWindow(const WindowDesc& desc) override;
  std::unique_ptr<Window> createOffscreenWindow(
      const OffscreenWindowDesc& desc) override;

#if defined(__ANDROID__) || defined(EVI_PLATFORM_LINUX)
  /// Called by the platform layer after the EGL surface is created.
  /// On Android, nativeWindow is an ANativeWindow*. On Linux (X11), it
  /// is the X11 Window handle cast to void* (unused here — the EGL
  /// surface already has it wired). ops, when given, is owned by the
  /// caller and must outlive the window.
  std::unique_ptr<Window> createWindowWithEGL(
      void* eglDisplay,
      void* eglSurface,
      void* eglContext,
      void* nativeWindow,
      uint32_t width,
      uint32_t height,
      NativeWindowOps* ops = nullptr);

  /// Points a window from createWindowWithEGL at a new surface on the same
  /// context. Android takes the surface away each time the app leaves the
  /// screen, while the context and every GL name in it live on.
  void setEGLSurface(Window* window, void* eglSurface, void* nativeWindow);
#endif
};

} // namespace evi

#endif // EVI_BACKEND_GL
#endif
