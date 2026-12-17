#if defined(EVI_BACKEND_METAL)

#include "graphics_context_metal.h"
#include "evi/deferred_presenter.hpp"
#include "rive/renderer/metal/render_context_metal_impl.h"
#if !TARGET_OS_IPHONE
#import <Cocoa/Cocoa.h>
#include <objc/runtime.h>
#endif
#ifdef RIVE_CANVAS
#include "rive/renderer/ore/ore_context.hpp"
#endif

namespace evi
{

// --------------------------------------------------------------------------
// MetalFrame
// --------------------------------------------------------------------------
class MetalFrame : public Frame
{
public:
  MetalFrame(
      rive::rcp<rive::gpu::RenderTarget> rt,
      id<MTLCommandBuffer> cb,
      id<CAMetalDrawable> drawable,
      uint32_t w,
      uint32_t h)
      : m_renderTarget(std::move(rt))
      , m_commandBuffer(cb)
      , m_drawable(drawable)
      , m_width(w)
      , m_height(h)
  {}

  rive::gpu::RenderTarget* renderTarget() override
  {
    return m_renderTarget.get();
  }
  uint32_t width() const override { return m_width; }
  uint32_t height() const override { return m_height; }
  id<MTLCommandBuffer> commandBuffer() const { return m_commandBuffer; }
  id<CAMetalDrawable> drawable() const { return m_drawable; }

  void onPresented(std::function<void(double)> handler) override
  {
    m_presented = std::move(handler);
  }

  // Hands the handler to the drawable, which calls it from Metal's own
  // thread once the display shows it, or with zero if it never does.
  void addPresentedHandler()
  {
    // The simulator SDK does not declare the presented handler.
#if !TARGET_OS_SIMULATOR
    if (!m_presented)
    {
      return;
    }
    std::function<void(double)> handler = std::move(m_presented);
    [m_drawable addPresentedHandler:^(id<MTLDrawable> drawable) {
      handler(drawable.presentedTime);
    }];
#endif
  }

private:
  rive::rcp<rive::gpu::RenderTarget> m_renderTarget;
  id<MTLCommandBuffer> m_commandBuffer;
  id<CAMetalDrawable> m_drawable;
  std::function<void(double)> m_presented;
  uint32_t m_width;
  uint32_t m_height;
};

#if !TARGET_OS_IPHONE
// --------------------------------------------------------------------------
// Integrated title bar: AppKit has no API to place the traffic lights, so
// evi moves the real buttons (the ones standardWindowButton: hands out) and
// grows their container when they need more room than the stock strip. The
// stock layout is captured the first time a window is touched so a later
// desc can restore it, and AppKit re-lays the buttons out on every resize,
// so the platform layer re-applies through setTitleBar after each one.
// --------------------------------------------------------------------------
namespace
{
struct StockControlLayout
{
  NSRect close;
  NSRect miniaturize;
  NSRect zoom;
  CGFloat containerHeight;
};

static const void* kStockControlLayoutKey = &kStockControlLayoutKey;

NSButton* windowControl(NSWindow* window, NSWindowButton which)
{
  return [window standardWindowButton:which];
}

// The layout AppKit gave the buttons before evi touched them.
bool stockControlLayout(NSWindow* window, StockControlLayout& out)
{
  NSData* stored = objc_getAssociatedObject(window, kStockControlLayoutKey);
  if (stored != nil && stored.length == sizeof(StockControlLayout))
  {
    memcpy(&out, stored.bytes, sizeof(out));
    return true;
  }
  NSButton* close = windowControl(window, NSWindowCloseButton);
  NSButton* mini = windowControl(window, NSWindowMiniaturizeButton);
  NSButton* zoom = windowControl(window, NSWindowZoomButton);
  if (close == nil || mini == nil || zoom == nil || close.superview == nil ||
      close.superview.superview == nil)
  {
    return false;
  }
  out.close = close.frame;
  out.miniaturize = mini.frame;
  out.zoom = zoom.frame;
  out.containerHeight = close.superview.superview.frame.size.height;
  objc_setAssociatedObject(
      window,
      kStockControlLayoutKey,
      [NSData dataWithBytes:&out length:sizeof(out)],
      OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  return true;
}

void layoutWindowControls(NSWindow* window, const evi::TitleBarDesc& desc)
{
  if (window.styleMask & NSWindowStyleMaskFullScreen)
  {
    // AppKit hides and owns the controls in full screen.
    return;
  }
  StockControlLayout stock;
  if (!stockControlLayout(window, stock))
  {
    return;
  }
  NSButton* buttons[3] = {
      windowControl(window, NSWindowCloseButton),
      windowControl(window, NSWindowMiniaturizeButton),
      windowControl(window, NSWindowZoomButton)};
  NSView* titlebar = buttons[0].superview;
  NSView* container = titlebar.superview;
  NSView* frameView = container.superview;
  if (titlebar == nil || container == nil || frameView == nil)
  {
    return;
  }

  bool custom = desc.style == evi::TitleBarStyle::Integrated &&
                (desc.controlsX >= 0.0f || desc.controlsY >= 0.0f);
  CGFloat buttonHeight = stock.close.size.height;
  CGFloat gap = stock.miniaturize.origin.x - NSMaxX(stock.close);
  // Measured from the top so the values survive a taller container.
  CGFloat topInset = stock.containerHeight - NSMaxY(stock.close);
  CGFloat left = stock.close.origin.x;
  if (custom && desc.controlsX >= 0.0f)
  {
    left = desc.controlsX;
  }
  if (custom && desc.controlsY >= 0.0f)
  {
    topInset = desc.controlsY;
  }
  CGFloat height = stock.containerHeight;
  if (custom)
  {
    // The buttons must stay inside their container: older AppKit clips
    // subviews, and a clipped button neither draws nor takes clicks.
    height = MAX(height, topInset * 2 + buttonHeight);
  }
  NSRect containerFrame = container.frame;
  containerFrame.size.height = height;
  containerFrame.origin.y = frameView.bounds.size.height - height;
  NSRect frames[3];
  CGFloat x = left;
  for (int i = 0; i < 3; i++)
  {
    frames[i] = buttons[i].frame;
    frames[i].origin.x = x;
    frames[i].origin.y = height - topInset - frames[i].size.height;
    x += frames[i].size.width + gap;
  }
  // Setting frames from inside the frame-change notifications this layout
  // is also driven by; an early out on "already there" is what keeps that
  // from cycling.
  if (NSEqualRects(container.frame, containerFrame) &&
      NSEqualRects(buttons[0].frame, frames[0]) &&
      NSEqualRects(buttons[1].frame, frames[1]) &&
      NSEqualRects(buttons[2].frame, frames[2]))
  {
    return;
  }
  if (!NSEqualRects(container.frame, containerFrame))
  {
    container.frame = containerFrame;
  }
  for (int i = 0; i < 3; i++)
  {
    if (!NSEqualRects(buttons[i].frame, frames[i]))
    {
      buttons[i].frame = frames[i];
    }
  }
}

void applyTitleBar(NSWindow* window, const evi::TitleBarDesc& desc)
{
  bool integrated = desc.style == evi::TitleBarStyle::Integrated;
  NSUInteger mask = window.styleMask;
  NSUInteger wanted = integrated
                          ? (mask | NSWindowStyleMaskFullSizeContentView)
                          : (mask & ~NSWindowStyleMaskFullSizeContentView);
  if (wanted != mask)
  {
    window.styleMask = wanted;
  }
  if (window.titlebarAppearsTransparent != integrated)
  {
    window.titlebarAppearsTransparent = integrated;
  }
  NSWindowTitleVisibility visibility = integrated ? NSWindowTitleHidden
                                                  : NSWindowTitleVisible;
  if (window.titleVisibility != visibility)
  {
    window.titleVisibility = visibility;
  }
  layoutWindowControls(window, desc);
}
} // namespace
#endif

// --------------------------------------------------------------------------
// MetalWindow
// --------------------------------------------------------------------------
class MetalWindow : public Window
{
public:
  MetalWindow(
      CAMetalLayer* layer,
      id<MTLCommandQueue> queue,
      rive::gpu::RenderContext* rc,
      void* nsWindow)
      : m_layer(layer)
      , m_queue(queue)
      , m_rc(rc)
      , m_nsWindow(nsWindow)
  {}

  ~MetalWindow() override
  {
#if !TARGET_OS_IPHONE
    stopObservingControls();
#endif
  }

  void* nativeHandle() const override { return m_nsWindow; }

#if !TARGET_OS_IPHONE
  bool isVisible() const override
  {
    if (m_nsWindow == nullptr)
    {
      return true;
    }
    NSWindow* window = (__bridge NSWindow*)m_nsWindow;
    return (window.occlusionState & NSWindowOcclusionStateVisible) != 0;
  }

  // The screen's fastest rate: a ProMotion display may refresh slower when
  // the content does, but frames still land on this grid.
  double refreshInterval() const override
  {
    if (m_nsWindow == nullptr)
    {
      return 0;
    }
    NSScreen* screen = ((__bridge NSWindow*)m_nsWindow).screen;
    if (@available(macOS 12.0, *))
    {
      NSInteger rate = screen != nil ? screen.maximumFramesPerSecond : 0;
      return rate > 0 ? 1.0 / (double)rate : 0;
    }
    return 0;
  }
#endif

  void setTitle(const char* title) override
  {
#if !TARGET_OS_IPHONE
    if (m_nsWindow == nullptr)
    {
      return;
    }
    NSWindow* window = (__bridge NSWindow*)m_nsWindow;
    NSString* nsTitle = [NSString stringWithUTF8String:title];
    if ([NSThread isMainThread])
    {
      [window setTitle:nsTitle];
    }
    else
    {
      dispatch_async(dispatch_get_main_queue(), ^{
        [window setTitle:nsTitle];
      });
    }
#endif
  }

  void setTitleBar(const TitleBarDesc& desc) override
  {
#if !TARGET_OS_IPHONE
    if (m_nsWindow == nullptr)
    {
      return;
    }
    m_titleBar = desc;
    NSWindow* window = (__bridge NSWindow*)m_nsWindow;
    auto apply = ^{
      applyTitleBar(window, desc);
      if (desc.style == TitleBarStyle::Integrated)
      {
        observeControls(window);
      }
    };
    if ([NSThread isMainThread])
    {
      apply();
    }
    else
    {
      dispatch_async(dispatch_get_main_queue(), apply);
    }
#endif
  }

  TitleBarDesc titleBar() const override { return m_titleBar; }

  WindowChrome chrome() const override
  {
    WindowChrome chrome;
#if !TARGET_OS_IPHONE
    if (m_nsWindow == nullptr || m_titleBar.style != TitleBarStyle::Integrated)
    {
      return chrome;
    }
    NSWindow* window = (__bridge NSWindow*)m_nsWindow;
    NSView* content = window.contentView;
    if (content == nil || (window.styleMask & NSWindowStyleMaskFullScreen))
    {
      // Full screen hides the title bar; it only overlays the content
      // while the pointer reveals it, which is not a layout concern.
      return chrome;
    }
    CGFloat contentHeight = content.bounds.size.height;
    // contentLayoutRect is the part of the content view the title bar
    // does not cover.
    CGFloat titleBar = contentHeight - window.contentLayoutRect.size.height;
    NSButton* close = [window standardWindowButton:NSWindowCloseButton];
    NSButton* zoom = [window standardWindowButton:NSWindowZoomButton];
    if (close != nil && zoom != nil && close.superview != nil)
    {
      NSRect closeInWindow = [close convertRect:close.bounds toView:nil];
      NSRect zoomInWindow = [zoom convertRect:zoom.bounds toView:nil];
      NSRect controls = NSUnionRect(closeInWindow, zoomInWindow);
      controls = [content convertRect:controls fromView:nil];
      chrome.controlsX = (float)controls.origin.x;
      chrome.controlsY = (float)(contentHeight - NSMaxY(controls));
      chrome.controlsWidth = (float)controls.size.width;
      chrome.controlsHeight = (float)controls.size.height;
      // A container evi grew for the controls is part of the strip.
      if (close.superview.superview != nil)
      {
        titleBar = MAX(titleBar, close.superview.superview.frame.size.height);
      }
    }
    chrome.titleBarHeight = (float)MAX(titleBar, 0.0);
#endif
    return chrome;
  }

  bool position(int& x, int& y) const override
  {
#if !TARGET_OS_IPHONE
    NSScreen* screen = [NSScreen screens].firstObject;
    if (m_nsWindow == nullptr || screen == nil)
    {
      return false;
    }
    NSRect frame = ((__bridge NSWindow*)m_nsWindow).frame;
    x = static_cast<int>(frame.origin.x);
    // cocoa measures up from the primary screen's bottom
    y = static_cast<int>(NSMaxY(screen.frame) - NSMaxY(frame));
    return true;
#else
    return false;
#endif
  }

  void setPosition(int x, int y) override
  {
#if !TARGET_OS_IPHONE
    NSScreen* screen = [NSScreen screens].firstObject;
    if (m_nsWindow == nullptr || screen == nil)
    {
      return;
    }
    [(__bridge NSWindow*)m_nsWindow
        setFrameTopLeftPoint:NSMakePoint(x, NSMaxY(screen.frame) - y)];
#endif
  }

  void setSize(uint32_t width, uint32_t height) override
  {
#if !TARGET_OS_IPHONE
    if (m_nsWindow == nullptr || width == 0 || height == 0)
    {
      return;
    }
    NSWindow* window = (__bridge NSWindow*)m_nsWindow;
    auto resize = ^{
      // visibleFrame is the screen minus the menu bar and dock, and it
      // is the window's own screen once it has one.
      NSScreen* screen = window.screen ?: [NSScreen screens].firstObject;
      CGFloat maxWidth = (CGFloat)width;
      CGFloat maxHeight = (CGFloat)height;
      if (screen != nil)
      {
        // The frame carries the title bar; the content area is what
        // has to fit inside the visible area.
        NSRect content = [window contentRectForFrameRect:screen.visibleFrame];
        maxWidth = MIN(maxWidth, content.size.width);
        maxHeight = MIN(maxHeight, content.size.height);
      }
      [window setContentSize:NSMakeSize(maxWidth, maxHeight)];
    };
    if ([NSThread isMainThread])
    {
      resize();
    }
    else
    {
      dispatch_async(dispatch_get_main_queue(), resize);
    }
#endif
  }

  TargetFormat targetFormat() const override { return {true, true}; }
  uint32_t width() const override
  {
    return static_cast<uint32_t>(m_layer.drawableSize.width);
  }
  uint32_t height() const override
  {
    return static_cast<uint32_t>(m_layer.drawableSize.height);
  }
  float dpiScale() const override
  {
    return static_cast<float>(m_layer.contentsScale);
  }

  Frame* beginFrame() override
  {
    // A frame begun and never ended still holds its drawable; give it back
    // first, or with two drawables nextDrawable waits on it until timeout.
    m_currentFrame.reset();
    id<CAMetalDrawable> drawable = [m_layer nextDrawable];
    if (drawable == nil)
    {
      static bool logged = false;
      if (!logged)
      {
        logged = true;
        fprintf(
            stderr,
            "evi: nextDrawable nil (drawableSize %.0fx%.0f, "
            "contentsScale %.2f, bounds %.0fx%.0f, device %s)\n",
            m_layer.drawableSize.width,
            m_layer.drawableSize.height,
            m_layer.contentsScale,
            m_layer.bounds.size.width,
            m_layer.bounds.size.height,
            m_layer.device != nil ? "set" : "nil");
      }
      return nullptr;
    }

    id<MTLTexture> texture = drawable.texture;
    uint32_t w = static_cast<uint32_t>(texture.width);
    uint32_t h = static_cast<uint32_t>(texture.height);

    if (w == 0 || h == 0)
      return nullptr;

    if (m_riveRenderTarget == nullptr || m_riveRenderTarget->width() != w ||
        m_riveRenderTarget->height() != h)
    {
      auto* impl = m_rc->static_impl_cast<rive::gpu::RenderContextMetalImpl>();
      m_riveRenderTarget = impl->makeRenderTarget(texture.pixelFormat, w, h);
    }

    static_cast<rive::gpu::RenderTargetMetal*>(m_riveRenderTarget.get())
        ->setTargetTexture(texture);

    id<MTLCommandBuffer> cb = [m_queue commandBuffer];

    m_currentFrame = std::make_unique<MetalFrame>(
        m_riveRenderTarget, cb, drawable, w, h);
    return m_currentFrame.get();
  }

  void endFrame(Frame* frame) override
  {
    auto* mf = static_cast<MetalFrame*>(frame);

    // Flush Rive rendering onto the frame's command buffer, present,
    // and commit. The app is NOT expected to call rc->flush() — endFrame
    // owns the flush so that the CB lifecycle is fully controlled here.
    m_rc->flush(
        {.renderTarget = mf->renderTarget(),
         .externalCommandBuffer = (__bridge void*)mf->commandBuffer()});

    mf->addPresentedHandler();
    [mf->commandBuffer() presentDrawable:mf->drawable()];
    [mf->commandBuffer() commit];

    m_currentFrame.reset();
  }

private:
#if !TARGET_OS_IPHONE
  // AppKit lays the title bar out again on its own schedule -- after a
  // style change, after leaving full screen -- and puts the buttons and
  // their container back where it wants them. Watching those frames is
  // what makes a placement stick; the re-apply is a no-op once they are
  // where the desc asks.
  void observeControls(NSWindow* window)
  {
    NSButton* close = [window standardWindowButton:NSWindowCloseButton];
    NSView* container = close.superview.superview;
    if (close == nil || container == nil)
    {
      return;
    }
    if (m_controlObservers != nil && close == m_observedClose)
    {
      return;
    }
    // A style change can replace the buttons outright, on a later pass;
    // the observers then follow the new ones.
    stopObservingControls();
    m_observedClose = close;
    m_controlObservers = [NSMutableArray array];
    MetalWindow* thisWindow = this;
    for (NSView* view in @[ close, container ])
    {
      view.postsFrameChangedNotifications = YES;
      id token = [[NSNotificationCenter defaultCenter]
          addObserverForName:NSViewFrameDidChangeNotification
                      object:view
                       queue:nil
                  usingBlock:^(NSNotification*) {
                    if (thisWindow->m_titleBar.style ==
                        TitleBarStyle::Integrated)
                    {
                      layoutWindowControls(window, thisWindow->m_titleBar);
                    }
                  }];
      [m_controlObservers addObject:token];
    }
  }

  void stopObservingControls()
  {
    for (id token in m_controlObservers)
    {
      [[NSNotificationCenter defaultCenter] removeObserver:token];
    }
    m_controlObservers = nil;
    m_observedClose = nil;
  }

  NSMutableArray* m_controlObservers = nil;
  NSView* m_observedClose = nil;
#endif
  CAMetalLayer* m_layer;
  id<MTLCommandQueue> m_queue;
  rive::gpu::RenderContext* m_rc;
  void* m_nsWindow;
  TitleBarDesc m_titleBar;
  rive::rcp<rive::gpu::RenderTarget> m_riveRenderTarget;
  std::unique_ptr<MetalFrame> m_currentFrame;
};

// --------------------------------------------------------------------------
// MetalGraphicsContext
// --------------------------------------------------------------------------
MetalGraphicsContext::MetalGraphicsContext(
    id<MTLDevice> device, id<MTLCommandQueue> queue)
{
  m_device = device;
  m_queue = queue;
  m_renderContext = rive::gpu::RenderContextMetalImpl::MakeContext(m_device);
  // Required before makeOreContext() and for canvas flushes.
  m_renderContext->static_impl_cast<rive::gpu::RenderContextMetalImpl>()
      ->setCommandQueue(m_queue);
}

MetalGraphicsContext::~MetalGraphicsContext()
{
  // Playback commits frames until it stops.
  m_deferred.reset();
  // A frame on the GPU reports back to the render context when it finishes.
  // The queue finishes in order, so one more command buffer waits for all.
  @autoreleasepool
  {
    id<MTLCommandBuffer> last = [m_queue commandBuffer];
    [last commit];
    [last waitUntilCompleted];
  }
}

std::unique_ptr<Window> MetalGraphicsContext::createWindow(
    const WindowDesc& desc)
{
  return nullptr; // Platform layer calls createWindowWithLayer() instead.
}

// createOffscreenWindow is defined in offscreen_metal.mm.

std::unique_ptr<Window> MetalGraphicsContext::createWindowWithLayer(
    CAMetalLayer* layer, void* nsWindow)
{
  layer.device = m_device;
  layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
  return std::make_unique<MetalWindow>(
      layer, m_queue, m_renderContext.get(), nsWindow);
}

} // namespace evi

// Factory — called by GraphicsContext::make(Backend::Metal).
std::unique_ptr<evi::GraphicsContext> evi_make_metal_context()
{
  id<MTLDevice> device = MTLCreateSystemDefaultDevice();
  if (device == nil)
  {
    fprintf(stderr, "Metal is not available on this device.\n");
    return nullptr;
  }
  id<MTLCommandQueue> queue = [device newCommandQueue];
  return std::make_unique<evi::MetalGraphicsContext>(device, queue);
}

#endif // EVI_BACKEND_METAL
