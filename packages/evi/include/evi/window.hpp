#ifndef _EVI_WINDOW_HPP_
#define _EVI_WINDOW_HPP_

#include "evi/backend.hpp"
#include "evi/event.hpp"
#include "rive/refcnt.hpp"
#include "rive/renderer/render_context.hpp"
#include "rive/renderer/render_target.hpp"
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace rive
{
class Renderer;
class RiveRenderer;
} // namespace rive

namespace evi
{

class GraphicsContext;

/// How the OS title bar relates to the content.
enum class TitleBarStyle : uint8_t
{
  /// A separate title bar strip above the content: the platform default.
  Standard,
  /// The content spans the whole window and draws under the native window
  /// controls; the title text is hidden. The controls themselves stay
  /// native. macOS only so far; other platforms keep Standard.
  Integrated,
};

struct TitleBarDesc
{
  TitleBarStyle style = TitleBarStyle::Standard;
  /// Top-left corner of the native window controls (the macOS traffic
  /// lights) in points from the window's top-left corner. Read only in the
  /// Integrated style; a negative coordinate keeps the platform's own
  /// placement. AppKit has no supported API for this, so evi moves the
  /// real buttons and re-applies after every layout the OS does.
  float controlsX = -1.0f;
  float controlsY = -1.0f;
};

/// Native chrome drawn over the content area, in points from the window's
/// top-left corner: the space pointer events arrive in. Every field is zero
/// when nothing overlaps the content, which is the Standard title bar, a
/// full-screen window with its title bar hidden, and every platform without
/// an integrated title bar.
struct WindowChrome
{
  /// The strip along the top the title bar occupies, across the full
  /// width. Content under it is visible and receives events.
  float titleBarHeight = 0.0f;
  /// The native window controls' bounds. Empty when there are none.
  float controlsX = 0.0f;
  float controlsY = 0.0f;
  float controlsWidth = 0.0f;
  float controlsHeight = 0.0f;

  bool overlapsContent() const
  {
    return titleBarHeight > 0.0f || controlsWidth > 0.0f;
  }
};

struct WindowDesc
{
  std::string title = "evi";
  uint32_t width = 640;
  uint32_t height = 480;
  bool highDPI = true;
  bool resizable = true;
  bool enableFileDrop = true;
  uint32_t maxDroppedFiles = 8;
  TitleBarDesc titleBar;
};

enum class PixelFormat : uint8_t
{
  RGBA8_UNORM,
  BGRA8_UNORM,
  RGBA8_UNORM_SRGB,
  BGRA8_UNORM_SRGB,
  RGBA16F,
};

struct OffscreenWindowDesc
{
  uint32_t width = 512;
  uint32_t height = 512;
  PixelFormat colorFormat = PixelFormat::RGBA8_UNORM;
  uint32_t sampleCount = 1;
  bool depthStencil = false;
  bool readback = true;
};

/// What an ore frame records into. Backends whose ore context owns its
/// command buffer keep the defaults; zero serials disable backing reuse.
struct OreFrame
{
  void* commandBuffer = nullptr;
  uint64_t currentFrameNumber = 0;
  uint64_t safeFrameNumber = 0;
};

/// Per-frame rendering state. Acquired from Window::beginFrame(), consumed by
/// Window::endFrame(). Holds the backend-specific command buffer/encoder/list
/// and the render target for this frame.
class Frame
{
public:
  Frame();
  virtual ~Frame();

  /// Opens the Rive frame over this target and returns the renderer to draw
  /// through. Deferred frames override it with the window's recorder, so an
  /// app that draws through this seam never names the render context.
  virtual rive::Renderer* beginRiveFrame(
      rive::gpu::RenderContext* rc,
      uint32_t clearColor,
      RenderMode mode = RenderMode::Default);

  /// The render target for this frame's swapchain image or offscreen texture.
  virtual rive::gpu::RenderTarget* renderTarget() = 0;

  /// Width/height of the render target in pixels.
  virtual uint32_t width() const = 0;
  virtual uint32_t height() const = 0;

  /// The command buffer and frame serials an ore frame opened over this
  /// window frame records with; the Rive flush at endFrame uses the same.
  virtual OreFrame oreFrame() const { return {}; }

  /// What a Rive flush records into ahead of endFrame, with oreFrame()'s
  /// serials. Null where each flush submits its own work.
  virtual void* riveCommandBuffer() { return nullptr; }

  /// Asks to hear when this frame reaches the screen, with the time it did
  /// in evi::hostTime() seconds, or zero if it never did. Called on a thread
  /// of the backend's choosing, after endFrame. Backends that cannot tell
  /// never call it. Set before endFrame.
  virtual void onPresented(std::function<void(double)> handler) {}

protected:
  std::unique_ptr<rive::RiveRenderer> m_riveRenderer;
};

/// A window — either OS-backed (has a native window handle and swapchain) or
/// offscreen (no native window, renders to a texture for readback).
class Window
{
public:
  virtual ~Window() = default;

  /// True if this window has no OS backing.
  virtual bool isOffscreen() const { return false; }

  /// False while none of the window can be seen (fully covered, minimised,
  /// its app hidden, on another Space), so an app can stop drawing it.
  /// Platforms that can't tell report true. Main thread only.
  virtual bool isVisible() const { return true; }

  /// Native window handle (NSWindow*, HWND, ANativeWindow*, etc.) or nullptr
  /// for offscreen windows.
  virtual void* nativeHandle() const { return nullptr; }

  /// Set the OS window title. No-op for offscreen windows and platforms
  /// without titled windows.
  virtual void setTitle(const char* title) {}

  /// Changes the title bar style after creation, so a window opened with
  /// the default can switch once the app knows what it wants. Idempotent:
  /// re-applying the current desc re-lays out the native controls, which
  /// the platform layer also does after OS-driven layout. No-op for
  /// offscreen windows and platforms without an integrated style, where
  /// titleBar() keeps reporting Standard.
  virtual void setTitleBar(const TitleBarDesc& desc) {}
  virtual TitleBarDesc titleBar() const { return {}; }

  /// What native chrome currently overlaps the content. Changes with the
  /// title bar style and with full screen; re-read it from onResize.
  virtual WindowChrome chrome() const { return {}; }

  /// Whether scripts may render into this window's frames under Rive's
  /// content, and whether those frames are bgra8 rather than rgba8.
  /// Answered without opening a frame.
  struct TargetFormat
  {
    bool exposed = false;
    bool bgra = false;
  };
  virtual TargetFormat targetFormat() const { return {}; }

  /// Current drawable size in pixels.
  virtual uint32_t width() const = 0;
  virtual uint32_t height() const = 0;

  /// Top left of the window frame in screen points, y growing downward.
  /// False for offscreen windows and platforms without window frames.
  virtual bool position(int& x, int& y) const { return false; }

  /// Moves the window frame's top left, in the same coordinates.
  virtual void setPosition(int x, int y) {}

  /// Resizes the content area, in screen points. Clamped to the screen's
  /// work area, so a request larger than the display lands at the display.
  /// No-op for offscreen windows and platforms without resizable frames.
  virtual void setSize(uint32_t width, uint32_t height) {}

  /// DPI scale factor (1.0 on non-retina, 2.0 on retina, etc.).
  virtual float dpiScale() const { return 1.0f; }

  /// Seconds between refreshes of the display the window is on, or zero
  /// where the platform does not say. UI thread.
  virtual double refreshInterval() const { return 0; }

  /// Begin a frame. Returns a Frame the app draws into. The Frame is valid
  /// until endFrame() is called.
  virtual Frame* beginFrame() = 0;

  /// End a frame: submit GPU work and present (for windowed) or prepare
  /// readback (for offscreen).
  virtual void endFrame(Frame* frame) = 0;

  /// Catches the surface up with the window's size where beginFrame is what
  /// does, so a frame recorded before playback begins it is laid out for
  /// the size it is shown at. Only with no frame open on any thread.
  virtual void resizeSurface() {}

  /// Whether endFrameUndrawn() is supported.
  virtual bool canEndFrameUndrawn() const { return false; }

  /// End a frame nothing drew into the window with: its commands still run,
  /// and the window's own picture is left as it was.
  virtual void endFrameUndrawn(Frame* frame) { endFrame(frame); }

  /// Synchronously read back the last rendered frame into dst. Only valid on
  /// offscreen windows with readback enabled. Returns false if not supported.
  /// Pixels are top-left origin, tightly packed, matching the
  /// OffscreenWindowDesc::colorFormat.
  virtual bool readPixels(uint8_t* dst, size_t dstSize) { return false; }

  /// Required buffer size for readPixels().
  virtual size_t requiredReadbackBytes() const { return 0; }
};

} // namespace evi
#endif
