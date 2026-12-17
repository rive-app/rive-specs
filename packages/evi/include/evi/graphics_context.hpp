#ifndef _EVI_GRAPHICS_CONTEXT_HPP_
#define _EVI_GRAPHICS_CONTEXT_HPP_

#include "evi/backend.hpp"
#include "evi/window.hpp"
#include "rive/renderer/render_context.hpp"
#include <memory>

namespace evi
{

class DeferredPresenter;

/// Shared graphics state for a single GPU device. Owns the Rive RenderContext
/// and the device/queue/adapter objects. Shared across all windows in the
/// process (windowed and offscreen).
///
/// Created once by the platform main, passed to App::onCreate(). The app does
/// not own it — the platform layer does.
class GraphicsContext
{
public:
  GraphicsContext();
  virtual ~GraphicsContext();

  /// Which backend this context was created with.
  virtual Backend backend() const = 0;

  /// The Rive RenderContext. Used to begin frames, create renderers, and
  /// create factories. Shared across all windows.
  rive::gpu::RenderContext* renderContext() const
  {
    return m_renderContext.get();
  }

  /// Rive Factory for creating render paths, paints, images, etc. Under
  /// deferred this is the recording session, and every resource a recorded
  /// draw names has to come from it.
  rive::Factory* factory() const;

  /// Move window rendering onto a playback thread: the app's draws record on
  /// the UI thread and a worker acquires drawables, replays and presents.
  /// False when the backend has no deferred lane or EVI_IMMEDIATE is set.
  bool enableDeferred();
  DeferredPresenter* deferredPresenter() const { return m_deferred.get(); }

  /// Opens the frame's Rive frame and returns the renderer to draw through.
  /// The same call works in both modes; only who owns the drawable moves.
  rive::Renderer* beginRiveFrame(Frame* frame, uint32_t clearColor);

  /// How frames from beginRiveFrame draw, from the next one on.
  void setRenderMode(RenderMode mode) { m_renderMode = mode; }
  RenderMode renderMode() const { return m_renderMode; }

  /// Create a new OS-backed window with a swapchain.
  virtual std::unique_ptr<Window> createWindow(const WindowDesc& desc) = 0;

  /// Create a new offscreen window (no OS window, renders to texture).
  virtual std::unique_ptr<Window> createOffscreenWindow(
      const OffscreenWindowDesc& desc) = 0;

  /// This context's rive::ore::Context*, as void* so Ore's Metal headers
  /// stay out of plain .cpp app code. Null when Ore is off.
  void* oreContextPtr();

  /// Open/close the command buffer scripted drawCanvas() handlers render
  /// into; call around Artboard::drawCanvases(). No-ops without Ore.
  /// Ore records into the frame's command buffer on D3D12 and Vulkan, so
  /// the window frame must already be begun.
  void beginOreFrame(Frame* frame);
  void endOreFrame();

  /// Blocks until the last endOreFrame() submission completes; required
  /// before destroying script-owned GPU resources.
  void waitForOreGPU();

  /// Create a graphics context for the given backend. Returns nullptr on
  /// failure (e.g. backend not compiled in, GPU not available).
  static std::unique_ptr<GraphicsContext> make(Backend backend);

protected:
  std::unique_ptr<rive::gpu::RenderContext> m_renderContext;
  std::unique_ptr<DeferredPresenter> m_deferred;
  RenderMode m_renderMode = RenderMode::Default;
};

} // namespace evi
#endif
