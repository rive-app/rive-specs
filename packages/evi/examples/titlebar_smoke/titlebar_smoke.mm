// Integrated title bar, exercised end to end on a live macOS window.
//
// Opens the primary window with the stock title bar, records how it looks,
// switches it to the Integrated style with the traffic lights placed in a
// 52pt header, and then drives the window through the transitions AppKit
// owns -- a resize, full screen and back -- checking after each one that the
// chrome evi reports and the buttons AppKit draws agree, that presses in the
// header reach the content view (or the drag hook) at the right coordinates,
// and that the traffic lights are still where they were asked to be.
//
// A window's own contents may be captured without the screen recording
// permission, so each stage also writes a PNG of the composited window,
// traffic lights included, next to the log. Every check prints one line
// starting with CHECK; the process exits non-zero if any failed.
//
// Built as evi_titlebar_smoke by packages/rive-cli/build.sh (the standalone
// bin/evi app build lacks the core sources it needs):
//
//   cd packages/rive-cli && ./build.sh
//   TITLEBAR_SMOKE_OUT=/tmp/shots ./out/debug/evi_titlebar_smoke
//
// The minimal example of the API itself is the first thirty lines of
// onCreate/onDraw/onWindowDragHitTest; everything after `// ---- checks`
// is the harness.
#include "evi/app.hpp"
#include "rive/renderer/rive_renderer.hpp"
#include "rive/math/raw_path.hpp"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unistd.h>
#include <vector>

#ifdef __APPLE__
#import <Cocoa/Cocoa.h>
#import <ImageIO/ImageIO.h>
#endif

using namespace rive;

namespace
{
constexpr float kHeaderHeight = 52.0f;
constexpr float kControlsX = 16.0f;
constexpr float kControlsY = 19.0f;
// The "button" in the header: this wide, this far in from the right edge.
constexpr float kButtonWidth = 132.0f;
constexpr float kButtonMargin = 12.0f;
constexpr float kButtonY = 11.0f;
constexpr float kButtonHeight = 30.0f;
} // namespace

class TitleBarSmoke : public evi::App
{
public:
  void onCreate(evi::GraphicsContext* gc, evi::Window* window) override
  {
    App::onCreate(gc, window);
    // Line buffered, so a crash mid-run keeps the lines before it.
    setvbuf(stdout, nullptr, _IOLBF, 0);
#ifdef __APPLE__
    // The style mask flips at the start of a full-screen animation and a
    // toggle issued before it ends is dropped, so the stages wait on the
    // notifications that mark the end.
    NSNotificationCenter* center = [NSNotificationCenter defaultCenter];
    [center addObserverForName:NSWindowDidEnterFullScreenNotification
                        object:nil
                         queue:nil
                    usingBlock:^(NSNotification*) {
                      m_transitionDone = true;
                    }];
    [center addObserverForName:NSWindowDidExitFullScreenNotification
                        object:nil
                         queue:nil
                    usingBlock:^(NSNotification*) {
                      m_transitionDone = true;
                    }];
#endif
    window->setTitle("Title Bar Smoke");
    window->setSize(960, 600);
    m_outDir = getenv("TITLEBAR_SMOKE_OUT") ? getenv("TITLEBAR_SMOKE_OUT")
                                            : ".";
  }

  // The app's own drag regions: the header, except where its button is.
  // The harness flips m_hookAnswersDrag so a synthetic press can be seen
  // arriving at onPointerDown instead of starting a drag.
  bool onWindowDragHitTest(
      evi::Window* window, const evi::PointerEvent& event) override
  {
    m_lastHookPoint = {event.x, event.y};
    m_hookCalls++;
    if (!m_hookAnswersDrag)
    {
      return false;
    }
    bool inHeader = event.y < window->chrome().titleBarHeight;
    float kButtonX = buttonX(window);
    bool onButton = event.x >= kButtonX && event.x < kButtonX + kButtonWidth &&
                    event.y >= kButtonY && event.y < kButtonY + kButtonHeight;
    return inHeader && !onButton;
  }

  void onPointerDown(
      evi::Window* window, const evi::PointerEvent& event) override
  {
    m_lastDownPoint = {event.x, event.y};
    m_downCalls++;
  }

  void onResize(evi::Window* window, const evi::ResizeEvent& event) override
  {
    m_resizeCalls++;
  }

  void onDraw(evi::Window* window, evi::Frame* frame, double) override
  {
    if (frame != nullptr)
    {
      draw(window, frame);
    }
    // Stages run on the next turn of the event loop, outside any frame:
    // a resize or style change makes AppKit draw a frame re-entrantly
    // (windowDidResize), and the platform loop's own frame is open for
    // the whole of onDraw. Hosts that resize from onDraw drive frames
    // themselves (App::appDrivesFrames) for the same reason.
    int stage = ++m_frame;
#ifdef __APPLE__
    dispatch_async(dispatch_get_main_queue(), ^{
      step(window, stage);
    });
#endif
  }

private:
  static float buttonX(evi::Window* window)
  {
    return (float)window->width() / window->dpiScale() - kButtonMargin -
           kButtonWidth;
  }

  // Header band, a button in it, a sidebar and a divider: enough for a
  // capture to show what sits under the traffic lights.
  void draw(evi::Window* window, evi::Frame* frame)
  {
    float kButtonX = buttonX(window);
    auto* rc = graphics()->renderContext();
    rc->beginFrame({
        .renderTargetWidth = frame->width(),
        .renderTargetHeight = frame->height(),
        .loadAction = gpu::LoadAction::clear,
        .clearColor = 0xFF1B1F27,
    });
    float scale = window->dpiScale();
    float width = (float)frame->width() / scale;
    float height = (float)frame->height() / scale;
    auto renderer = std::make_unique<RiveRenderer>(rc);
    renderer->scale(scale, scale);
    auto fill = [&](AABB box, uint32_t color) {
      auto path = rc->makeEmptyRenderPath();
      RawPath raw;
      raw.addRect(box);
      path->addRawPath(raw);
      auto paint = rc->makeRenderPaint();
      paint->color(color);
      renderer->drawPath(path.get(), paint.get());
    };
    evi::WindowChrome chrome = window->chrome();
    float header = chrome.titleBarHeight > 0 ? chrome.titleBarHeight
                                             : kHeaderHeight;
    fill(AABB(0, 0, width, header), 0xFF1E222B);
    // The strip the native controls occupy, so the capture shows the
    // reported rectangle against the drawn buttons.
    fill(
        AABB(
            chrome.controlsX,
            chrome.controlsY,
            chrome.controlsX + chrome.controlsWidth,
            chrome.controlsY + chrome.controlsHeight),
        0x3355FF55);
    fill(
        AABB(
            kButtonX,
            kButtonY,
            kButtonX + kButtonWidth,
            kButtonY + kButtonHeight),
        0xFF5B8DEF);
    fill(AABB(0, header, 240, height), 0xFF191C23);
    fill(AABB(240, header, 248, height), 0xFF2A2F3A);
  }

  // ---- checks ----------------------------------------------------------

  void check(const char* name, bool ok, const std::string& detail)
  {
    std::printf(
        "CHECK %-44s %s  %s\n", name, ok ? "PASS" : "FAIL", detail.c_str());
    if (!ok)
    {
      m_failures++;
    }
  }

  static std::string fmt(const char* format, ...)
  {
    char buffer[512];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    return buffer;
  }

#ifdef __APPLE__
  NSWindow* nsWindow(evi::Window* window)
  {
    return (__bridge NSWindow*)window->nativeHandle();
  }

  // The window server has nothing to hand over while a window is still
  // animating (leaving full screen), so a capture gets a few tries.
  void capture(evi::Window* window, const char* name)
  {
    NSWindow* ns = nsWindow(window);
    CGImageRef image = nullptr;
    for (int attempt = 0; attempt < 8 && image == nullptr; attempt++)
    {
      if (attempt > 0)
      {
        usleep(250000);
      }
      image = CGWindowListCreateImage(
          CGRectNull,
          kCGWindowListOptionIncludingWindow,
          (CGWindowID)ns.windowNumber,
          kCGWindowImageBestResolution | kCGWindowImageBoundsIgnoreFraming);
      if (image != nullptr && CGImageGetWidth(image) <= 1)
      {
        CFRelease(image);
        image = nullptr;
      }
    }
    std::string path = m_outDir + "/" + name + ".png";
    bool ok = false;
    if (image != nullptr && CGImageGetWidth(image) > 1)
    {
      NSURL* url = [NSURL
          fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
      CGImageDestinationRef dest = CGImageDestinationCreateWithURL(
          (__bridge CFURLRef)url, CFSTR("public.png"), 1, nullptr);
      if (dest != nullptr)
      {
        CGImageDestinationAddImage(dest, image, nullptr);
        ok = CGImageDestinationFinalize(dest);
        CFRelease(dest);
      }
    }
    std::printf(
        "CAPTURE %s %s (%zux%zu)\n",
        ok ? path.c_str() : "failed",
        name,
        image ? CGImageGetWidth(image) : 0,
        image ? CGImageGetHeight(image) : 0);
    if (image != nullptr)
    {
      CFRelease(image);
    }
  }

  // The three traffic lights, as AppKit has them, in points from the
  // content view's top-left.
  struct Buttons
  {
    NSRect close, mini, zoom;
    bool visible;
  };
  Buttons buttons(evi::Window* window)
  {
    NSWindow* ns = nsWindow(window);
    NSView* content = ns.contentView;
    auto topLeft = [&](NSButton* b) {
      NSRect r = [content convertRect:[b convertRect:b.bounds toView:nil]
                             fromView:nil];
      r.origin.y = content.bounds.size.height - NSMaxY(r);
      return r;
    };
    NSButton* close = [ns standardWindowButton:NSWindowCloseButton];
    NSButton* mini = [ns standardWindowButton:NSWindowMiniaturizeButton];
    NSButton* zoom = [ns standardWindowButton:NSWindowZoomButton];
    return {
        topLeft(close),
        topLeft(mini),
        topLeft(zoom),
        !close.hidden && !close.superview.hidden};
  }

  // What AppKit routes a press at a top-left point to.
  NSString* viewUnder(evi::Window* window, float x, float yTop)
  {
    NSWindow* ns = nsWindow(window);
    NSView* content = ns.contentView;
    NSView* frameView = content.superview;
    NSPoint inWindow = NSMakePoint(x, content.bounds.size.height - yTop);
    NSView* hit = [frameView hitTest:[frameView convertPoint:inWindow
                                                    fromView:nil]];
    return hit == nil ? @"nil" : NSStringFromClass([hit class]);
  }

  void sendPress(evi::Window* window, float x, float yTop)
  {
    NSWindow* ns = nsWindow(window);
    NSView* content = ns.contentView;
    NSPoint inWindow = NSMakePoint(x, content.bounds.size.height - yTop);
    NSEvent* down = [NSEvent
        mouseEventWithType:NSEventTypeLeftMouseDown
                  location:inWindow
             modifierFlags:0
                 timestamp:[NSDate timeIntervalSinceReferenceDate]
              windowNumber:ns.windowNumber
                   context:nil
               eventNumber:0
                clickCount:1
                  pressure:1.0];
    NSEvent* up = [NSEvent
        mouseEventWithType:NSEventTypeLeftMouseUp
                  location:inWindow
             modifierFlags:0
                 timestamp:[NSDate timeIntervalSinceReferenceDate]
              windowNumber:ns.windowNumber
                   context:nil
               eventNumber:0
                clickCount:1
                  pressure:0.0];
    [ns sendEvent:down];
    [ns sendEvent:up];
  }

  void checkGeometry(evi::Window* window, const char* stage, bool integrated)
  {
    NSWindow* ns = nsWindow(window);
    NSRect frame = ns.frame;
    NSRect content = ns.contentView.frame;
    evi::WindowChrome chrome = window->chrome();
    float scale = window->dpiScale();
    std::string s = fmt(
        "%s: frame %.0fx%.0f content %.0fx%.0f drawable %ux%u @%.0fx "
        "chrome{bar %.1f controls %.1f,%.1f %.1fx%.1f}",
        stage,
        frame.size.width,
        frame.size.height,
        content.size.width,
        content.size.height,
        window->width(),
        window->height(),
        scale,
        chrome.titleBarHeight,
        chrome.controlsX,
        chrome.controlsY,
        chrome.controlsWidth,
        chrome.controlsHeight);
    std::printf("INFO %s\n", s.c_str());
    bool drawableMatches = std::lround(content.size.width * scale) ==
                               (long)window->width() &&
                           std::lround(content.size.height * scale) ==
                               (long)window->height();
    check(
        fmt("%s drawable covers content view", stage).c_str(),
        drawableMatches,
        s);
    if (integrated)
    {
      check(
          fmt("%s content spans full frame", stage).c_str(),
          content.size.height == frame.size.height,
          s);
      check(
          fmt("%s title bar reported", stage).c_str(),
          chrome.titleBarHeight >= kHeaderHeight - 0.5f,
          s);
      check(
          fmt("%s controls rect in header", stage).c_str(),
          chrome.controlsWidth > 30 && chrome.controlsHeight > 8 &&
              chrome.controlsY + chrome.controlsHeight <=
                  chrome.titleBarHeight + 0.5f,
          s);
      Buttons b = buttons(window);
      std::string bs = fmt(
          "close %.1f,%.1f %.0fx%.0f mini %.1f,%.1f "
          "zoom %.1f,%.1f visible %d",
          b.close.origin.x,
          b.close.origin.y,
          b.close.size.width,
          b.close.size.height,
          b.mini.origin.x,
          b.mini.origin.y,
          b.zoom.origin.x,
          b.zoom.origin.y,
          b.visible);
      std::printf("INFO %s buttons %s\n", stage, bs.c_str());
      check(
          fmt("%s traffic lights at requested spot", stage).c_str(),
          std::fabs(b.close.origin.x - kControlsX) < 0.6f &&
              std::fabs(b.close.origin.y - kControlsY) < 0.6f && b.visible,
          bs);
      check(
          fmt("%s chrome rect encloses the buttons", stage).c_str(),
          chrome.controlsX <= b.close.origin.x + 0.01f &&
              chrome.controlsX + chrome.controlsWidth >=
                  NSMaxX(b.zoom) - 0.01f &&
              chrome.controlsY <= b.close.origin.y + 0.01f &&
              chrome.controlsY + chrome.controlsHeight >=
                  NSMaxY(b.close) - 0.01f,
          bs);
      check(
          fmt("%s title text hidden", stage).c_str(),
          ns.titleVisibility == NSWindowTitleHidden &&
              ns.titlebarAppearsTransparent,
          s);
    }
    else
    {
      check(
          fmt("%s title bar strip above content", stage).c_str(),
          frame.size.height > content.size.height + 20,
          s);
      check(
          fmt("%s no chrome reported", stage).c_str(),
          !chrome.overlapsContent(),
          s);
      check(
          fmt("%s title text visible", stage).c_str(),
          ns.titleVisibility == NSWindowTitleVisible &&
              !ns.titlebarAppearsTransparent,
          s);
    }
  }

  void checkRouting(evi::Window* window, const char* stage)
  {
    float kButtonX = buttonX(window);
    Buttons b = buttons(window);
    NSString* overClose = viewUnder(window, NSMidX(b.close), NSMidY(b.close));
    NSString* overHeader = viewUnder(window, 400, 26);
    NSString* overBody = viewUnder(window, 400, 300);
    std::string s = fmt(
        "close->%s header->%s body->%s",
        overClose.UTF8String,
        overHeader.UTF8String,
        overBody.UTF8String);
    check(
        fmt("%s press over close reaches the native button", stage).c_str(),
        [overClose isEqualToString:@"_NSThemeCloseWidget"] ||
            [overClose containsString:@"Widget"] ||
            [overClose containsString:@"Button"],
        s);
    check(
        fmt("%s press in header reaches the content view", stage).c_str(),
        [overHeader isEqualToString:@"EviView"],
        s);
    check(
        fmt("%s press in body reaches the content view", stage).c_str(),
        [overBody isEqualToString:@"EviView"],
        s);

    // A press in the header, with the hook declining: the app sees it at
    // the same top-left points the capture uses.
    m_hookAnswersDrag = false;
    int hookBefore = m_hookCalls;
    int downBefore = m_downCalls;
    sendPress(window, 400, 26);
    std::string r = fmt(
        "hook (%.1f,%.1f) down (%.1f,%.1f)",
        m_lastHookPoint.x,
        m_lastHookPoint.y,
        m_lastDownPoint.x,
        m_lastDownPoint.y);
    check(
        fmt("%s header press consults the drag hook", stage).c_str(),
        m_hookCalls == hookBefore + 1 &&
            std::fabs(m_lastHookPoint.x - 400) < 0.5f &&
            std::fabs(m_lastHookPoint.y - 26) < 0.5f,
        r);
    check(
        fmt("%s declined press lands as pointer down", stage).c_str(),
        m_downCalls == downBefore + 1 &&
            std::fabs(m_lastDownPoint.x - 400) < 0.5f &&
            std::fabs(m_lastDownPoint.y - 26) < 0.5f,
        r);

    // The button in the header keeps its press even while the hook
    // answers for the header around it.
    m_hookAnswersDrag = true;
    downBefore = m_downCalls;
    sendPress(window, kButtonX + 10, kButtonY + 10);
    check(
        fmt("%s press on header button is not a drag", stage).c_str(),
        m_downCalls == downBefore + 1,
        fmt("down calls %d -> %d", downBefore, m_downCalls));

    // A press the hook claims never reaches the app; a synthetic event
    // cannot be tracked as a real drag, so AppKit ends it at once.
    downBefore = m_downCalls;
    sendPress(window, 400, 26);
    check(
        fmt("%s claimed press never reaches the app", stage).c_str(),
        m_downCalls == downBefore,
        fmt("down calls %d -> %d", downBefore, m_downCalls));
    m_hookAnswersDrag = false;
  }
#endif

  void step(evi::Window* window, int stage)
  {
#ifdef __APPLE__
    NSWindow* ns = nsWindow(window);
    switch (stage)
    {
      case 20:
      {
        // Check startup before a resize or full-screen toggle can repair focus.
        check(
            "app active and primary window key at startup",
            NSApp.active && ns.keyWindow,
            "");
        const int before = m_downCalls;
        sendPress(window, 400, 300);
        check(
            "first content press reaches the app",
            m_downCalls == before + 1,
            "");
        checkGeometry(window, "standard", false);
        capture(window, "1_standard");
        {
          evi::TitleBarDesc desc;
          desc.style = evi::TitleBarStyle::Integrated;
          desc.controlsX = kControlsX;
          desc.controlsY = kControlsY;
          window->setTitleBar(desc);
          window->setSize(960, 600);
        }
        break;
      }
      case 40:
        check(
            "integrated style reported back",
            window->titleBar().style == evi::TitleBarStyle::Integrated,
            "");
        checkGeometry(window, "integrated", true);
        checkRouting(window, "integrated");
        capture(window, "2_integrated");
        window->setSize(720, 480);
        break;
      case 60:
        checkGeometry(window, "after resize", true);
        capture(window, "3_resized");
        m_resizeCalls = 0;
        m_transitionDone = false;
        // macOS defers a toggle for a window whose Space is not
        // frontmost, which it will not be if the desk is in use while
        // this runs.
        [NSApp activateIgnoringOtherApps:YES];
        [ns makeKeyAndOrderFront:nil];
        [ns toggleFullScreen:nil];
        m_awaiting = Awaiting::enter;
        m_awaitingSince = stage;
        break;
      default:
        break;
    }
    // The full-screen transitions are AppKit animations whose length
    // varies with load, so the stages after them wait on the did-enter /
    // did-exit notification and then settle, rather than on a frame count.
    bool fullScreen = (ns.styleMask & NSWindowStyleMaskFullScreen) != 0;
    if (m_awaiting == Awaiting::enter && m_transitionDone)
    {
      m_awaiting = Awaiting::none;
      m_fullScreenChecksAt = stage + kSettleFrames;
    }
    else if (m_awaiting == Awaiting::exit && m_transitionDone)
    {
      m_awaiting = Awaiting::none;
      m_afterFullScreenAt = stage + kSettleFrames;
    }
    else if (
        m_awaiting != Awaiting::none &&
        stage - m_awaitingSince > kTransitionTimeoutFrames)
    {
      check(
          m_awaiting == Awaiting::enter ? "full screen entered"
                                        : "full screen exited",
          false,
          fmt("no transition after %d frames", kTransitionTimeoutFrames));
      finish(window);
      return;
    }
    if (stage == m_fullScreenChecksAt)
    {
      check("full screen entered", fullScreen, "");
      check(
          "full screen fired resize",
          m_resizeCalls > 0,
          fmt("%d resize events", m_resizeCalls));
      check(
          "full screen reports no chrome",
          !window->chrome().overlapsContent(),
          fmt("bar %.1f controls %.1f",
              window->chrome().titleBarHeight,
              window->chrome().controlsWidth));
      capture(window, "4_fullscreen");
      m_resizeCalls = 0;
      m_transitionDone = false;
      // macOS defers a toggle for a window whose Space is not frontmost,
      // which it will not be if the desk is in use while this runs.
      [NSApp activateIgnoringOtherApps:YES];
      [ns makeKeyAndOrderFront:nil];
      [ns toggleFullScreen:nil];
      m_awaiting = Awaiting::exit;
      m_awaitingSince = stage;
    }
    else if (stage == m_afterFullScreenAt)
    {
      check("full screen exited", !fullScreen, "");
      check(
          "exit fired resize",
          m_resizeCalls > 0,
          fmt("%d resize events", m_resizeCalls));
      checkGeometry(window, "after full screen", true);
      checkRouting(window, "after full screen");
      capture(window, "5_after_fullscreen");
      evi::TitleBarDesc desc;
      window->setTitleBar(desc);
      m_finalAt = stage + 30;
    }
    else if (stage == m_finalAt)
    {
      checkGeometry(window, "back to standard", false);
      capture(window, "6_back_to_standard");
      finish(window);
    }
#endif
  }

  void finish(evi::Window* window)
  {
    std::printf(
        "RESULT %s (%d failures)\n",
        m_failures == 0 ? "PASS" : "FAIL",
        m_failures);
    fflush(stdout);
    if (m_failures != 0)
    {
      _exit(1);
    }
    windowHost()->closeWindow(window);
  }

  std::string m_outDir;
  int m_frame = 0;
  int m_failures = 0;
  enum class Awaiting
  {
    none,
    enter,
    exit
  };
  static constexpr int kSettleFrames = 60;
  static constexpr int kTransitionTimeoutFrames = 900;
  Awaiting m_awaiting = Awaiting::none;
  bool m_transitionDone = false;
  int m_awaitingSince = 0;
  int m_fullScreenChecksAt = -1;
  int m_afterFullScreenAt = -1;
  int m_finalAt = -1;
  bool m_hookAnswersDrag = false;
  int m_hookCalls = 0;
  int m_downCalls = 0;
  int m_resizeCalls = 0;
  Vec2D m_lastHookPoint;
  Vec2D m_lastDownPoint;
};

EVI_APP(TitleBarSmoke)
