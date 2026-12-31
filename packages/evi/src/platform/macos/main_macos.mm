#if defined(EVI_PLATFORM_MACOS) && !defined(TESTING)

#import <Cocoa/Cocoa.h>
#include <dlfcn.h>
#include <IOKit/hidsystem/IOLLEvent.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include "evi/app.hpp"
#include "evi/deferred_presenter.hpp"
#include "evi/window_host.hpp"
#include "evi/backend.hpp"
#include "../../backend/metal/graphics_context_metal.h"
#include "gamepad_macos.h"
#include "macos_keys.hpp"
#include "../held_keys.hpp"
#include "../main_thread_tasks.hpp"

extern bool loadResourcesSync(evi::App* app);

static std::string textIgnoringControl(NSEvent* event)
{
  if (!(event.modifierFlags & NSEventModifierFlagControl))
    return {};
  NSString* text = [event
      charactersByApplyingModifiers:event.modifierFlags &
                                    ~NSEventModifierFlagControl];
  if (text.length == 0)
    return {};
  const unichar first = [text characterAtIndex:0];
  if (first < 0x20 || first == 0x7f || (first >= 0xF700 && first <= 0xF8FF))
    return {};
  return text.UTF8String;
}

// --------------------------------------------------------------------------
// Key translation table (NSEvent keyCode → evi::KeyCode).
// Only the most common keys; extend as needed.
// --------------------------------------------------------------------------
static evi::KeyCode translateKeyCode(unsigned short keyCode)
{
  // macOS virtual key codes → evi::KeyCode.
  switch (keyCode)
  {
    case 0x00:
      return evi::KeyCode::A;
    case 0x01:
      return evi::KeyCode::S;
    case 0x02:
      return evi::KeyCode::D;
    case 0x03:
      return evi::KeyCode::F;
    case 0x04:
      return evi::KeyCode::H;
    case 0x05:
      return evi::KeyCode::G;
    case 0x06:
      return evi::KeyCode::Z;
    case 0x07:
      return evi::KeyCode::X;
    case 0x08:
      return evi::KeyCode::C;
    case 0x09:
      return evi::KeyCode::V;
    case 0x0B:
      return evi::KeyCode::B;
    case 0x0C:
      return evi::KeyCode::Q;
    case 0x0D:
      return evi::KeyCode::W;
    case 0x0E:
      return evi::KeyCode::E;
    case 0x0F:
      return evi::KeyCode::R;
    case 0x10:
      return evi::KeyCode::Y;
    case 0x11:
      return evi::KeyCode::T;
    case 0x12:
      return evi::KeyCode::Num1;
    case 0x13:
      return evi::KeyCode::Num2;
    case 0x14:
      return evi::KeyCode::Num3;
    case 0x15:
      return evi::KeyCode::Num4;
    case 0x16:
      return evi::KeyCode::Num6;
    case 0x17:
      return evi::KeyCode::Num5;
    case 0x19:
      return evi::KeyCode::Num9;
    case 0x1A:
      return evi::KeyCode::Num7;
    case 0x1C:
      return evi::KeyCode::Num8;
    case 0x1D:
      return evi::KeyCode::Num0;
    case 0x1F:
      return evi::KeyCode::O;
    case 0x20:
      return evi::KeyCode::U;
    case 0x22:
      return evi::KeyCode::I;
    case 0x23:
      return evi::KeyCode::P;
    case 0x25:
      return evi::KeyCode::L;
    case 0x26:
      return evi::KeyCode::J;
    case 0x28:
      return evi::KeyCode::K;
    case 0x2D:
      return evi::KeyCode::N;
    case 0x2E:
      return evi::KeyCode::M;
    case 0x24:
      return evi::KeyCode::Enter;
    case 0x30:
      return evi::KeyCode::Tab;
    case 0x31:
      return evi::KeyCode::Space;
    case 0x33:
      return evi::KeyCode::Backspace;
    case 0x75:
      return evi::KeyCode::Delete;
    case 0x2C:
      return evi::KeyCode::Slash;
    // The rest of the ANSI punctuation, so shortcuts like Cmd+. and Cmd+=
    // arrive as keys rather than Unknown (typing them already worked: text
    // comes from the event's characters, not this table).
    case 0x2F:
      return evi::KeyCode::Period;
    case 0x2B:
      return evi::KeyCode::Comma;
    case 0x1B:
      return evi::KeyCode::Minus;
    case 0x18:
      return evi::KeyCode::Equal;
    case 0x21:
      return evi::KeyCode::LeftBracket;
    case 0x1E:
      return evi::KeyCode::RightBracket;
    case 0x29:
      return evi::KeyCode::Semicolon;
    case 0x27:
      return evi::KeyCode::Apostrophe;
    case 0x2A:
      return evi::KeyCode::Backslash;
    case 0x32:
      return evi::KeyCode::GraveAccent;
    case 0x35:
      return evi::KeyCode::Escape;
    case 0x73:
      return evi::KeyCode::Home;
    case 0x77:
      return evi::KeyCode::End;
    case 0x7B:
      return evi::KeyCode::Left;
    case 0x7C:
      return evi::KeyCode::Right;
    case 0x7D:
      return evi::KeyCode::Down;
    case 0x7E:
      return evi::KeyCode::Up;
    case 0x7A:
      return evi::KeyCode::F1;
    case 0x78:
      return evi::KeyCode::F2;
    case 0x63:
      return evi::KeyCode::F3;
    case 0x76:
      return evi::KeyCode::F4;
    case 0x60:
      return evi::KeyCode::F5;
    case 0x61:
      return evi::KeyCode::F6;
    case 0x62:
      return evi::KeyCode::F7;
    case 0x64:
      return evi::KeyCode::F8;
    case 0x65:
      return evi::KeyCode::F9;
    case 0x6D:
      return evi::KeyCode::F10;
    case 0x67:
      return evi::KeyCode::F11;
    case 0x6F:
      return evi::KeyCode::F12;
    default:
      return evi::KeyCode::Unknown;
  }
}

static evi::ModifierKeys translateModifiers(NSEventModifierFlags flags)
{
  evi::ModifierKeys m = evi::ModifierKeys::None;
  if (flags & NSEventModifierFlagShift)
    m = m | evi::ModifierKeys::Shift;
  if (flags & NSEventModifierFlagControl)
    m = m | evi::ModifierKeys::Control;
  if (flags & NSEventModifierFlagOption)
    m = m | evi::ModifierKeys::Alt;
  if (flags & NSEventModifierFlagCommand)
    m = m | evi::ModifierKeys::Super;
  return m;
}

static_assert(evi::mac_flags::CapsLock == NSEventModifierFlagCapsLock);
static_assert(evi::mac_flags::Shift == NSEventModifierFlagShift);
static_assert(evi::mac_flags::Control == NSEventModifierFlagControl);
static_assert(evi::mac_flags::Option == NSEventModifierFlagOption);
static_assert(evi::mac_flags::Command == NSEventModifierFlagCommand);
static_assert(evi::mac_flags::LeftControl == NX_DEVICELCTLKEYMASK);
static_assert(evi::mac_flags::LeftShift == NX_DEVICELSHIFTKEYMASK);
static_assert(evi::mac_flags::RightShift == NX_DEVICERSHIFTKEYMASK);
static_assert(evi::mac_flags::LeftCommand == NX_DEVICELCMDKEYMASK);
static_assert(evi::mac_flags::RightCommand == NX_DEVICERCMDKEYMASK);
static_assert(evi::mac_flags::LeftOption == NX_DEVICELALTKEYMASK);
static_assert(evi::mac_flags::RightOption == NX_DEVICERALTKEYMASK);
static_assert(evi::mac_flags::RightControl == NX_DEVICERCTLKEYMASK);

static evi::ScrollPhase translateScrollPhase(NSEvent* event)
{
  // Momentum is AppKit's own, and carries no user phase.
  if (event.momentumPhase != NSEventPhaseNone)
  {
    return evi::ScrollPhase::momentum;
  }
  if ((event.phase & NSEventPhaseMayBegin) != 0)
  {
    // Fingers landed before any delta: stops a fling still coasting.
    return evi::ScrollPhase::inertiaCancel;
  }
  if ((event.phase & NSEventPhaseBegan) != 0)
  {
    return evi::ScrollPhase::begin;
  }
  // A release is deliberately not end: AppKit follows it with its own
  // momentum, so flinging here would double it. A wheel has no phase and
  // lands here too.
  return evi::ScrollPhase::update;
}

static evi::PointerButton translateMouseButton(NSInteger buttonNumber)
{
  switch (buttonNumber)
  {
    case 0:
      return evi::PointerButton::Left;
    case 1:
      return evi::PointerButton::Right;
    case 2:
      return evi::PointerButton::Middle;
    default:
      return evi::PointerButton::None;
  }
}

@class EviView;
@class EviWindowDelegate;

// One OS window and everything hanging off it. The registry owns records;
// the primary is always index 0.
struct EviWindowRecord
{
  NSWindow* nsWindow = nil;
  EviView* view = nil;
  EviWindowDelegate* delegate = nil;
  std::unique_ptr<evi::Window> window;
  bool isPrimary = false;
  bool pendingClose = false;
};

static evi::App* s_app = nullptr;
static std::vector<std::unique_ptr<EviWindowRecord>> s_windows;
static evi::MetalGraphicsContext* s_metalGC = nullptr;
static bool s_quitRequested = false;
static CFAbsoluteTime s_lastFrameTime = 0;
// Set when a deferred tick recorded nothing, so the next event fetch waits a
// beat instead of spinning the UI thread against a busy playback thread.
static bool s_deferredIdle = false;
// Set when no window could be seen to draw into, so nothing waited on a
// drawable; the next event fetch waits about a display frame instead.
static bool s_hiddenIdle = false;
// Set when the app wanted no frame from any window, so the next event fetch
// sleeps until input, a posted task or the app's idle timeout.
static bool s_demandIdle = false;

// Null unless the app opted into deferred rendering at onCreate.
static evi::DeferredPresenter* eviPresenter()
{
  return s_metalGC == nullptr ? nullptr : s_metalGC->deferredPresenter();
}

static evi::Window* primaryEviWindow()
{
  return s_windows.empty() ? nullptr : s_windows.front()->window.get();
}

// What one window's turn in a tick came to.
enum class FrameOutcome
{
  drawn,
  // Nobody can see it, so nothing waited on the display.
  hidden,
  // The app wanted no frame.
  skipped,
};

// One frame for one window: begin, onDraw, end. Called from eviTickFrames.
static FrameOutcome eviDrawFrame(evi::Window* window, double elapsed)
{
  if (s_app == nullptr || window == nullptr)
  {
    return FrameOutcome::drawn;
  }
  // AppKit lays the title bar out on its own schedule and can replace its
  // buttons outright a pass after a style change, which no delegate hook
  // announces. Re-applying is a no-op once the controls are in place, so
  // once a frame is the cheap way to be sure they stay there.
  if (window->titleBar().style == evi::TitleBarStyle::Integrated)
  {
    window->setTitleBar(window->titleBar());
  }
  if (s_app->appDrivesFrames())
  {
    s_app->onDraw(window, nullptr, elapsed);
    return FrameOutcome::drawn;
  }
  if (!s_app->needsFrame(window))
  {
    return FrameOutcome::skipped;
  }
  if (auto* presenter = eviPresenter())
  {
    if (!presenter->canAccept(window))
    {
      // Playback has no drawable for it yet, so the tick still runs but
      // records nothing: the stream is stateful and a recorded frame can
      // never be dropped. A null frame is the same "no target" the app
      // already handles.
      s_app->onDraw(window, nullptr, elapsed);
      s_deferredIdle = true;
      return FrameOutcome::drawn;
    }
    s_app->onDraw(window, presenter->beginRecord(window), elapsed);
    presenter->endRecord(window);
    return FrameOutcome::drawn;
  }
  // A null frame still ticks, matching what the deferred path does when it
  // cannot record: the app advances at the same rate either way. A window
  // nobody can see gets one too, since nextDrawable for it can wait out its
  // one second timeout, holding up every other window's frame.
  if (!window->isVisible())
  {
    s_app->onDraw(window, nullptr, elapsed);
    return FrameOutcome::hidden;
  }
  auto* frame = window->beginFrame();
  s_app->onDraw(window, frame, elapsed);
  if (frame != nullptr)
  {
    window->endFrame(frame);
  }
  return FrameOutcome::drawn;
}

// One tick: every window gets a frame, handed the real time since the last
// tick. The main loop runs it, and so does the nested-loop timer below while
// AppKit holds the main thread.
static bool s_ticking = false;

static void eviTickFrames()
{
  if (s_ticking)
  {
    return;
  }
  s_ticking = true;
  // A tick in one of AppKit's nested loops would leave this set for the main
  // loop's next wait.
  s_deferredIdle = false;
  evi::runMainThreadTasks();
  CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
  double elapsed = s_lastFrameTime == 0 ? 0.0 : now - s_lastFrameTime;
  s_lastFrameTime = now;
  // strictly serial: one full begin/draw/end per window.
  // onDraw can create a window, which reallocates s_windows,
  // so draw off a snapshot; new windows start next tick.
  static std::vector<evi::Window*> drawList;
  drawList.clear();
  for (auto& record : s_windows)
  {
    drawList.push_back(record->window.get());
  }
  // Drawables pace the loop; with every window hidden, nothing would.
  bool paced = false;
  bool hidden = false;
  for (evi::Window* window : drawList)
  {
    switch (eviDrawFrame(window, elapsed))
    {
      case FrameOutcome::drawn:
        paced = true;
        break;
      case FrameOutcome::hidden:
        hidden = true;
        break;
      case FrameOutcome::skipped:
        break;
    }
  }
  s_hiddenIdle = hidden && !paced;
  s_demandIdle = !drawList.empty() && !paced && !hidden;
  s_ticking = false;
}

// Posting an event is the AppKit call documented safe off the main thread,
// and it ends the main loop's event wait.
static void eviWakeMainThread()
{
  @autoreleasepool
  {
    NSEvent* event = [NSEvent otherEventWithType:NSEventTypeApplicationDefined
                                        location:NSZeroPoint
                                   modifierFlags:0
                                       timestamp:0
                                    windowNumber:0
                                         context:nil
                                         subtype:0
                                           data1:0
                                           data2:0];
    [NSApp postEvent:event atStart:NO];
  }
}

// AppKit runs nested run loops of its own while it tracks a resize drag or a
// pressed title bar button, animates a window to or from the Dock, or
// animates a frame change, and the main loop doesn't tick until they return:
// a scene would freeze, and any audio it schedules would starve. This timer
// fires only in those loops' modes, never the default mode the main loop
// waits in, so it ticks exactly while the main loop can't. Two of the modes
// are AppKit's private names; if one changes, that case freezes as before.
static void eviStartNestedLoopTimer()
{
  NSTimer* timer = [NSTimer
      timerWithTimeInterval:1.0 / 120.0
                    repeats:YES
                      block:^(NSTimer*) {
                        // A modal dialog runs from inside an app
                        // callback; ticking into the app there
                        // would re-enter it.
                        if (s_app == nullptr || s_quitRequested ||
                            NSApp.modalWindow != nil)
                        {
                          return;
                        }
                        eviTickFrames();
                      }];
  NSRunLoop* loop = [NSRunLoop mainRunLoop];
  for (NSRunLoopMode mode in @[
         NSEventTrackingRunLoopMode,
         @"dockmsg-mode",            // minimise and restore animations
         @"_NSMoveTimerRunLoopMode", // animated setFrame:
       ])
  {
    [loop addTimer:timer forMode:mode];
  }
}

// --------------------------------------------------------------------------
// EviView — an NSView backed by a CAMetalLayer.
// --------------------------------------------------------------------------
@interface EviView : NSView <NSTextInputClient>
@property(nonatomic, readonly) CAMetalLayer* metalLayer;
@property(nonatomic, assign) evi::Window* eviWindow;
// Set while a press has been claimed for the window (a drag, or a title-bar
// style double click), so the up that ends it is not delivered as a pointer
// up the app never saw the down for.
@property(nonatomic) BOOL draggingWindow;
- (void)releaseHeldKeys;
- (void)clearStaleModifiers;
- (void)recoverKeyUp:(NSEvent*)event;
@end

@implementation EviView
{
  NSTrackingArea* _trackingArea;
  evi::HeldKeys _heldKeys;
  evi::HeldKeys _staleModifiers;
  // What an input method is composing, empty when it is not.
  NSString* _markedText;
}

- (instancetype)initWithFrame:(NSRect)frameRect
{
  self = [super initWithFrame:frameRect];
  if (self)
  {
    // The setter (not just the getter override) is what makes AppKit
    // call makeBackingLayer and actually create the layer.
    self.wantsLayer = YES;
    [self registerForDraggedTypes:@[ NSPasteboardTypeFileURL ]];
  }
  return self;
}

- (NSPoint)dropPoint:(id<NSDraggingInfo>)sender
{
  NSPoint p = [self convertPoint:sender.draggingLocation fromView:nil];
  p.y = self.bounds.size.height - p.y;
  return p;
}

- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)sender
{
  NSPoint p = [self dropPoint:sender];
  return s_app && self.eviWindow &&
                 s_app->acceptsFileDrop(self.eviWindow, p.x, p.y)
             ? NSDragOperationCopy
             : NSDragOperationNone;
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender
{
  return [self draggingUpdated:sender];
}

- (void)draggingExited:(id<NSDraggingInfo>)sender
{
  if (s_app && self.eviWindow)
    s_app->onFileDragEnd(self.eviWindow);
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender
{
  if ([self draggingUpdated:sender] == NSDragOperationNone)
    return NO;
  NSPoint p = [self dropPoint:sender];
  NSArray* urls = [sender.draggingPasteboard
      readObjectsForClasses:@[ [NSURL class] ]
                    options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
  for (NSURL* url in urls)
  {
    evi::FileDropEvent event{};
    event.filename = url.fileSystemRepresentation;
    event.x = p.x;
    event.y = p.y;
    s_app->onFileDrop(self.eviWindow, event);
  }
  s_app->onFileDragEnd(self.eviWindow);
  return urls.count > 0;
}

- (CALayer*)makeBackingLayer
{
  CAMetalLayer* layer = [CAMetalLayer layer];
  // No window yet at backing-layer creation time; start at 1.0 and let
  // viewDidChangeBackingProperties correct it once attached.
  CGFloat scale = self.window != nil ? self.window.backingScaleFactor : 1.0;
  layer.contentsScale = scale;
  // How many frames may be queued for or on the display at once; AppKit's
  // three by default. Two can save a refresh of latency on a light scene,
  // but leaves no room to record the next frame while the GPU draws this
  // one, so a heavy one misses refreshes. EVI_MAX_DRAWABLES=2 asks for it.
  if (const char* drawables = getenv("EVI_MAX_DRAWABLES"))
  {
    long count = strtol(drawables, nullptr, 10);
    if (count == 2 || count == 3)
    {
      layer.maximumDrawableCount = (NSUInteger)count;
    }
  }
  // EVI_DISPLAY_SYNC=0 hands each present to the compositor at once instead
  // of holding it for the next vsync. Windowed, the compositor still never
  // tears; it shows the newest frame it has.
  if (const char* sync = getenv("EVI_DISPLAY_SYNC"))
  {
    layer.displaySyncEnabled = strcmp(sync, "0") != 0;
  }
  return layer;
}

- (void)viewDidMoveToWindow
{
  [super viewDidMoveToWindow];
  [self updateDrawableSize];
}

// Enter/exit tracking for onPointerExit. InVisibleRect keeps the area sized
// to the view without rebuilding it on resize; no EnabledDuringMouseDrag, so
// a drag that leaves the window gets no exit until the button is released,
// which is what lets an app hold a drag cursor across the whole gesture.
- (void)updateTrackingAreas
{
  [super updateTrackingAreas];
  if (_trackingArea != nil)
  {
    [self removeTrackingArea:_trackingArea];
  }
  _trackingArea = [[NSTrackingArea alloc]
      initWithRect:NSZeroRect
           options:(NSTrackingMouseEnteredAndExited |
                    NSTrackingActiveInActiveApp | NSTrackingInVisibleRect)
             owner:self
          userInfo:nil];
  [self addTrackingArea:_trackingArea];
}

- (void)mouseEntered:(NSEvent*)event
{
  [self mouseMoved:event];
}

// A window that opens or grows under a stationary pointer gets no
// mouseEntered, so the containment is checked outright.
- (void)reportPointerIfInside
{
  if (s_app == nullptr || self.eviWindow == nullptr || self.window == nil)
  {
    return;
  }
  NSPoint inWindow = [self.window
      convertPointFromScreen:[NSEvent mouseLocation]];
  NSPoint p = [self convertPoint:inWindow fromView:nil];
  if (!NSPointInRect(p, self.bounds))
  {
    return;
  }
  p.y = self.bounds.size.height - p.y;
  evi::PointerEvent e{
      .x = (float)p.x,
      .y = (float)p.y,
      .modifiers = translateModifiers([NSEvent modifierFlags])};
  s_app->onPointerMove(self.eviWindow, e);
}

- (void)mouseExited:(NSEvent*)event
{
  if (s_app != nullptr && self.eviWindow != nullptr)
  {
    s_app->onPointerExit(self.eviWindow);
  }
}

- (void)viewDidChangeBackingProperties
{
  [super viewDidChangeBackingProperties];
  [self updateDrawableSize];
}

- (void)setFrameSize:(NSSize)newSize
{
  [super setFrameSize:newSize];
  [self updateDrawableSize];
}

// A raw CAMetalLayer's drawableSize is only derived from bounds once at
// creation; it does not track bounds changes (MTKView does this for you).
// Without this, resizing the window keeps rendering at the original
// resolution and scaling up.
- (void)updateDrawableSize
{
  if (self.layer == nil)
  {
    return;
  }
  // Playback acquires drawables and reads this layer's size off thread, so
  // it has to be quiet before the size changes under it.
  if (auto* presenter = eviPresenter())
  {
    presenter->drain();
  }
  CGFloat scale = self.window != nil ? self.window.backingScaleFactor : 1.0;
  CAMetalLayer* layer = (CAMetalLayer*)self.layer;
  layer.contentsScale = scale;
  NSSize size = self.bounds.size;
  layer.drawableSize = CGSizeMake(size.width * scale, size.height * scale);
}

- (BOOL)wantsUpdateLayer
{
  return YES;
}
- (CAMetalLayer*)metalLayer
{
  return (CAMetalLayer*)self.layer;
}
- (BOOL)acceptsFirstResponder
{
  return YES;
}

// Under an integrated title bar the content sits where AppKit would start a
// window drag on its own; the app decides instead, per press, through
// onWindowDragHitTest, so a Rive button in the header keeps its click.
- (BOOL)mouseDownCanMoveWindow
{
  return NO;
}

// A press the app designates as a window drag goes to AppKit and never
// reaches the scene. A double click there does what a title bar double
// click does on this Mac.
- (BOOL)beginWindowDragIfWanted:(NSEvent*)event
                        pointer:(const evi::PointerEvent&)pointer
{
  if (s_app == nullptr || self.window == nil ||
      !s_app->onWindowDragHitTest(self.eviWindow, pointer))
  {
    return NO;
  }
  // Claimed either way: the matching up is swallowed in mouseUp:.
  self.draggingWindow = YES;
  if (event.clickCount == 2)
  {
    NSString* action = [[NSUserDefaults standardUserDefaults]
        stringForKey:@"AppleActionOnDoubleClick"];
    if ([action isEqualToString:@"Minimize"])
    {
      [self.window miniaturize:nil];
    }
    else if (![action isEqualToString:@"None"])
    {
      [self.window zoom:nil];
    }
    return YES;
  }
  [self.window performWindowDragWithEvent:event];
  return YES;
}

// --- Mouse events ---
- (NSPoint)eviPoint:(NSEvent*)event
{
  NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
  // Flip Y: NSView origin is bottom-left, evi is top-left.
  p.y = self.bounds.size.height - p.y;
  return p;
}

- (void)mouseDown:(NSEvent*)event
{
  NSPoint p = [self eviPoint:event];
  evi::PointerEvent e{
      .x = (float)p.x,
      .y = (float)p.y,
      .button = evi::PointerButton::Left,
      .modifiers = translateModifiers(event.modifierFlags)};
  if ([self beginWindowDragIfWanted:event pointer:e])
  {
    return;
  }
  s_app->onPointerDown(self.eviWindow, e);
}

- (void)mouseUp:(NSEvent*)event
{
  if (self.draggingWindow)
  {
    self.draggingWindow = NO;
    return;
  }
  NSPoint p = [self eviPoint:event];
  evi::PointerEvent e{
      .x = (float)p.x,
      .y = (float)p.y,
      .button = evi::PointerButton::Left,
      .modifiers = translateModifiers(event.modifierFlags)};
  s_app->onPointerUp(self.eviWindow, e);
}

- (void)mouseDragged:(NSEvent*)event
{
  if (self.draggingWindow)
  {
    return;
  }
  [self mouseMoved:event];
}

- (void)mouseMoved:(NSEvent*)event
{
  NSPoint p = [self eviPoint:event];
  // AppKit sends the key window every mouseMoved, including ones for a
  // pointer nowhere near it (another window, another display). Every other
  // platform only reports moves inside the window; match them, so a scene
  // that hovers by position does not chase a pointer that already left.
  // Drags come through here too and keep going wherever the pointer is.
  if (event.type == NSEventTypeMouseMoved &&
      !NSPointInRect(
          p, NSMakeRect(0, 0, self.bounds.size.width, self.bounds.size.height)))
  {
    return;
  }
  evi::PointerEvent e{
      .x = (float)p.x,
      .y = (float)p.y,
      .modifiers = translateModifiers(event.modifierFlags),
      .timestamp = event.timestamp,
      .movementX = (float)event.deltaX,
      .movementY = (float)event.deltaY};
  s_app->onPointerMove(self.eviWindow, e);
}

- (void)rightMouseDown:(NSEvent*)event
{
  NSPoint p = [self eviPoint:event];
  evi::PointerEvent e{
      .x = (float)p.x,
      .y = (float)p.y,
      .button = evi::PointerButton::Right,
      .modifiers = translateModifiers(event.modifierFlags)};
  s_app->onPointerDown(self.eviWindow, e);
}

- (void)rightMouseUp:(NSEvent*)event
{
  NSPoint p = [self eviPoint:event];
  evi::PointerEvent e{
      .x = (float)p.x,
      .y = (float)p.y,
      .button = evi::PointerButton::Right,
      .modifiers = translateModifiers(event.modifierFlags)};
  s_app->onPointerUp(self.eviWindow, e);
}

// AppKit routes non-left drags to their own selectors; without these a
// right or middle drag delivers no moves at all.
- (void)rightMouseDragged:(NSEvent*)event
{
  [self mouseMoved:event];
}

- (void)otherMouseDown:(NSEvent*)event
{
  NSPoint p = [self eviPoint:event];
  evi::PointerEvent e{
      .x = (float)p.x,
      .y = (float)p.y,
      .button = translateMouseButton(event.buttonNumber),
      .modifiers = translateModifiers(event.modifierFlags)};
  s_app->onPointerDown(self.eviWindow, e);
}

- (void)otherMouseUp:(NSEvent*)event
{
  NSPoint p = [self eviPoint:event];
  evi::PointerEvent e{
      .x = (float)p.x,
      .y = (float)p.y,
      .button = translateMouseButton(event.buttonNumber),
      .modifiers = translateModifiers(event.modifierFlags)};
  s_app->onPointerUp(self.eviWindow, e);
}

- (void)otherMouseDragged:(NSEvent*)event
{
  [self mouseMoved:event];
}

- (void)scrollWheel:(NSEvent*)event
{
  NSPoint p = [self eviPoint:event];
  evi::PointerEvent e{
      .x = (float)p.x,
      .y = (float)p.y,
      .scrollX = (float)event.scrollingDeltaX,
      .scrollY = (float)event.scrollingDeltaY,
      .modifiers = translateModifiers(event.modifierFlags),
      .scrollPhase = translateScrollPhase(event),
      .preciseScroll = (bool)event.hasPreciseScrollingDeltas};
  s_app->onScroll(self.eviWindow, e);
}

- (void)magnifyWithEvent:(NSEvent*)event
{
  NSPoint p = [self eviPoint:event];
  // AppKit reports the incremental magnification since the previous event.
  // Preserve it as a scale ratio rather than synthesizing wheel movement.
  evi::MagnifyEvent e{
      .x = (float)p.x,
      .y = (float)p.y,
      .scaleFactor = 1.0f + (float)event.magnification};
  s_app->onMagnify(self.eviWindow, e);
}

// --- Keyboard events ---

// Cmd+. is AppKit's cancel shortcut: left alone it becomes cancelOperation:
// and a system beep, and keyDown: never sees it. Hand it over as an ordinary
// key press instead. Other Cmd combinations stay with the menus.
- (BOOL)performKeyEquivalent:(NSEvent*)event
{
  if (event.type == NSEventTypeKeyDown && event.keyCode == 0x2F &&
      (event.modifierFlags & NSEventModifierFlagCommand) &&
      self.window.firstResponder == self)
  {
    [self keyDown:event];
    return YES;
  }
  return [super performKeyEquivalent:event];
}

- (void)keyDown:(NSEvent*)event
{
  // While an input method composes, keys edit its text rather than the app's.
  if (_markedText.length > 0)
  {
    [self interpretKeyEvents:@[ event ]];
    return;
  }
  // A key still down when focus returns resumes as a repeat the app never
  // saw the down for, so held tracking, not AppKit, says what repeats.
  evi::KeyCode key = translateKeyCode(event.keyCode);
  evi::KeyboardEvent e{
      .key = key,
      .modifiers = translateModifiers(event.modifierFlags),
      .isRepeat = !_heldKeys.press(event.keyCode, key),
      .textIgnoringControl = textIgnoringControl(event)};
  s_app->onKeyDown(self.eviWindow, e);

  // Shortcuts never type. Other keys go through the input context, which
  // types them, composes them, or names a command the app already had as
  // the key down.
  NSEventModifierFlags flags = event.modifierFlags;
  if ((flags & (NSEventModifierFlagCommand | NSEventModifierFlagControl)) == 0)
  {
    [self interpretKeyEvents:@[ event ]];
  }
}

// --- Text input (NSTextInputClient) ---
static NSString* plainString(id string)
{
  return [string isKindOfClass:[NSAttributedString class]]
             ? [(NSAttributedString*)string string]
             : (NSString*)string;
}

static uint32_t utf8Bytes(NSString* text, NSUInteger utf16Length)
{
  NSString* prefix = [text substringToIndex:MIN(utf16Length, text.length)];
  return (uint32_t)[prefix lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
}

- (void)endComposition
{
  if (_markedText.length == 0)
  {
    return;
  }
  _markedText = nil;
  if (s_app != nullptr)
  {
    s_app->onTextComposition(self.eviWindow, evi::TextComposition{});
  }
}

- (void)insertText:(id)string replacementRange:(NSRange)replacementRange
{
  NSString* text = plainString(string);
  [self endComposition];
  if (s_app == nullptr || text.length == 0)
  {
    return;
  }
  // Control characters and the 0xF700-0xF8FF range macOS uses for function
  // and arrow keys arrive as keys instead.
  unichar first = [text characterAtIndex:0];
  if (first < 0x20 || first == 0x7f || (first >= 0xF700 && first <= 0xF8FF))
  {
    return;
  }
  s_app->onTextInput(self.eviWindow, text.UTF8String);
}

- (void)setMarkedText:(id)string
        selectedRange:(NSRange)selectedRange
     replacementRange:(NSRange)replacementRange
{
  NSString* text = plainString(string);
  if (text.length == 0)
  {
    [self endComposition];
    return;
  }
  _markedText = [text copy];
  if (s_app == nullptr)
  {
    return;
  }
  uint32_t start = utf8Bytes(text, selectedRange.location);
  evi::TextComposition composition{
      .utf8 = text.UTF8String,
      .selectionStart = start,
      .selectionLength = utf8Bytes(text, NSMaxRange(selectedRange)) - start};
  s_app->onTextComposition(self.eviWindow, composition);
}

// Accepts what was composed as typed.
- (void)unmarkText
{
  NSString* text = _markedText;
  [self endComposition];
  if (s_app != nullptr && text.length > 0)
  {
    s_app->onTextInput(self.eviWindow, text.UTF8String);
  }
}

- (BOOL)hasMarkedText
{
  return _markedText.length > 0;
}

- (NSRange)markedRange
{
  return _markedText.length > 0 ? NSMakeRange(0, _markedText.length)
                                : NSMakeRange(NSNotFound, 0);
}

- (NSRange)selectedRange
{
  return NSMakeRange(NSNotFound, 0);
}

- (NSArray<NSAttributedStringKey>*)validAttributesForMarkedText
{
  return @[];
}

- (NSAttributedString*)attributedSubstringForProposedRange:(NSRange)range
                                               actualRange:
                                                   (NSRangePointer)actualRange
{
  return nil;
}

- (NSUInteger)characterIndexForPoint:(NSPoint)point
{
  return NSNotFound;
}

// Where the emoji picker and candidate windows open: beside the app's caret.
- (NSRect)firstRectForCharacterRange:(NSRange)range
                         actualRange:(NSRangePointer)actualRange
{
  NSRect local = NSZeroRect;
  evi::TextInputRect rect;
  if (s_app != nullptr && s_app->textInputRect(self.eviWindow, rect))
  {
    // evi measures from the top left, AppKit from the bottom left.
    local = NSMakeRect(
        rect.x,
        self.bounds.size.height - rect.y - rect.height,
        rect.width,
        rect.height);
  }
  return [self.window convertRectToScreen:[self convertRect:local toView:nil]];
}

// The app had these keys as key downs, so they need nothing more, not even
// AppKit's beep.
- (void)doCommandBySelector:(SEL)selector
{}

- (void)keyUp:(NSEvent*)event
{
  std::optional<evi::KeyCode> key = _heldKeys.release(event.keyCode);
  if (key)
  {
    evi::KeyboardEvent e{
        .key = *key,
        .modifiers = translateModifiers(event.modifierFlags),
        .textIgnoringControl = textIgnoringControl(event)};
    s_app->onKeyUp(self.eviWindow, e);
  }
}

// AppKit keeps a key-up from the window while Command is held, which would
// leave the key down; the event loop hands such ups here.
- (void)recoverKeyUp:(NSEvent*)event
{
  if (_heldKeys.isHeld(event.keyCode))
  {
    [self keyUp:event];
  }
}

- (void)releaseHeldKeys
{
  evi::macModifiersFocusLost(_heldKeys, _staleModifiers);
  _heldKeys.releaseAll(s_app, self.eviWindow);
}

// Modifiers let go while the window was away are no longer awaiting release.
- (void)clearStaleModifiers
{
  evi::macModifiersClear([NSEvent modifierFlags], _staleModifiers);
}

- (void)flagsChanged:(NSEvent*)event
{
  evi::MacKeyChange change = evi::macFlagsChanged(
      event.keyCode, event.modifierFlags, _heldKeys, _staleModifiers);
  evi::KeyboardEvent e{
      .key = change.key, .modifiers = translateModifiers(event.modifierFlags)};
  if (change.down)
  {
    s_app->onKeyDown(self.eviWindow, e);
  }
  if (change.up)
  {
    s_app->onKeyUp(self.eviWindow, e);
  }
}

@end

// --------------------------------------------------------------------------
// EviWindowDelegate
// --------------------------------------------------------------------------
@interface EviWindowDelegate : NSObject <NSWindowDelegate>
@property(nonatomic) BOOL shouldClose;
@property(nonatomic, assign) evi::Window* eviWindow;
@end

@implementation EviWindowDelegate

- (BOOL)windowShouldClose:(id)sender
{
  _shouldClose = YES;
  return NO; // We'll close from the run loop.
}

// AppKit re-lays out the title bar controls whenever it lays out the frame,
// dropping any placement evi gave them; re-applying the desc is idempotent
// and cheap when the style is Standard.
- (void)reapplyTitleBar
{
  evi::Window* window = self.eviWindow;
  if (window != nullptr &&
      window->titleBar().style == evi::TitleBarStyle::Integrated)
  {
    window->setTitleBar(window->titleBar());
  }
}

- (void)windowDidResize:(NSNotification*)notification
{
  [self reapplyTitleBar];
  evi::Window* window = self.eviWindow;
  if (s_app && window)
  {
    evi::ResizeEvent e{
        .width = window->width(),
        .height = window->height(),
        .dpiScale = window->dpiScale()};
    s_app->onResize(window, e);
    // Draw the new size straight away; the nested-loop timer keeps ticking
    // while the drag holds still.
    eviTickFrames();
  }
}

- (void)windowDidBecomeKey:(NSNotification*)notification
{
  [self reapplyTitleBar];
  NSWindow* window = notification.object;
  [(EviView*)window.contentView clearStaleModifiers];
  if (s_app && self.eviWindow)
  {
    s_app->onWindowFocus(self.eviWindow, true);
  }
  [self reportPointerIfInside:notification];
}

- (void)reportPointerIfInside:(NSNotification*)notification
{
  NSWindow* window = notification.object;
  [(EviView*)window.contentView reportPointerIfInside];
}

- (void)windowDidResignKey:(NSNotification*)notification
{
  [self reapplyTitleBar];
  if (s_app && self.eviWindow)
  {
    NSWindow* window = notification.object;
    [(EviView*)window.contentView releaseHeldKeys];
    s_app->onWindowFocus(self.eviWindow, false);
  }
}

// Full screen hides the title bar and its controls, so the chrome the app
// lays out around changes even where the size does not; a resize event is
// how it hears that, the same way it hears a resize.
- (void)notifyChromeChanged
{
  [self reapplyTitleBar];
  evi::Window* window = self.eviWindow;
  if (s_app && window)
  {
    evi::ResizeEvent e{
        .width = window->width(),
        .height = window->height(),
        .dpiScale = window->dpiScale()};
    s_app->onResize(window, e);
  }
}

- (void)windowDidEnterFullScreen:(NSNotification*)notification
{
  [self notifyChromeChanged];
  [self reportPointerIfInside:notification];
}

- (void)windowDidExitFullScreen:(NSNotification*)notification
{
  [self notifyChromeChanged];
}

@end

// --------------------------------------------------------------------------
// Native menu bar (evi::MenuItem → NSMenu).
// --------------------------------------------------------------------------
@interface EviMenuTarget : NSObject
- (void)menuAction:(NSMenuItem*)sender;
- (void)quitAction:(NSMenuItem*)sender;
@end

@implementation EviMenuTarget

- (void)menuAction:(NSMenuItem*)sender
{
  if (s_app == nullptr)
  {
    return;
  }
  // menu commands act on the key window, falling back to the primary
  evi::Window* target = primaryEviWindow();
  NSWindow* key = [NSApp keyWindow];
  for (auto& record : s_windows)
  {
    if (record->nsWindow == key)
    {
      target = record->window.get();
      break;
    }
  }
  s_app->onMenu(target, (uint32_t)sender.tag);
}

- (void)quitAction:(NSMenuItem*)sender
{
  if (s_app != nullptr && !s_app->onQuitRequested())
  {
    return;
  }
  s_quitRequested = true;
}

@end

static EviMenuTarget* s_menuTarget = nil;

// Teardown, once, from whichever quit path gets there first.
static void eviShutdown();

// --------------------------------------------------------------------------
// EviAppDelegate
//
// Quit from the Dock menu arrives as a kAEQuitApplication Apple event, and
// its handler is one of the ones -[NSApplication finishLaunching] installs.
// evi drives its own loop instead of -run, so nothing had called
// finishLaunching and the event came back errAEEventNotHandled: the window
// stayed up. main calls finishLaunching now, and this delegate handles the
// -terminate: that the handler ends in.
//
// It cannot just raise s_quitRequested and let the loop quit on its own
// terms: AppKit either exits the process from under us before onDestroy
// runs, or, told to wait, waits in a nested run loop the loop below can
// never get back to. So the teardown runs here, from the mode AppKit waits
// in, and only then is the reply sent. Answering yes rather than refusing
// with NSTerminateCancel is what keeps a logout or a restart going: a
// refusal reads as "this app would not quit" and cancels it, even though
// we are about to exit anyway. Only an app that asks to stay, through
// onQuitRequested, refuses.
// --------------------------------------------------------------------------
@interface EviAppDelegate : NSObject <NSApplicationDelegate>
@end

@implementation EviAppDelegate

- (BOOL)applicationShouldHandleReopen:(NSApplication*)sender
                    hasVisibleWindows:(BOOL)hasVisibleWindows
{
  return s_app == nullptr || !s_app->onReopen();
}

- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication*)sender
{
  if (s_app != nullptr && !s_quitRequested && !s_app->onQuitRequested())
  {
    return NSTerminateCancel;
  }
  s_quitRequested = true;
  if (s_app == nullptr)
  {
    // Already shut down: the loop beat us to it, or a second Quit landed.
    return NSTerminateNow;
  }
  [self performSelector:@selector(shutDownThenReply)
             withObject:nil
             afterDelay:0
                inModes:@[ NSModalPanelRunLoopMode, NSDefaultRunLoopMode ]];
  return NSTerminateLater;
}

- (void)shutDownThenReply
{
  eviShutdown();
  [NSApp replyToApplicationShouldTerminate:YES];
}

@end

static EviAppDelegate* s_appDelegate = nil;

// AppKit keeps Ctrl+Tab for moving focus between its controls, so keyDown:
// never sees it. Our views have none of those, so hand it over directly.
static bool deliverControlTab(NSEvent* event)
{
  if ((event.type != NSEventTypeKeyDown && event.type != NSEventTypeKeyUp) ||
      event.keyCode != 0x30 ||
      (event.modifierFlags & NSEventModifierFlagControl) == 0)
  {
    return false;
  }
  NSResponder* responder = event.window.firstResponder;
  if (![responder isKindOfClass:[EviView class]])
  {
    return false;
  }
  if (event.type == NSEventTypeKeyDown)
  {
    [responder keyDown:event];
  }
  else
  {
    [responder keyUp:event];
  }
  return true;
}

// Parse a platform-neutral shortcut ("Cmd+Shift+E", "Space") into an NSMenu
// key equivalent + modifier mask.
static NSString* parseShortcut(
    const std::string& shortcut, NSEventModifierFlags* outFlags)
{
  *outFlags = 0;
  if (shortcut.empty())
  {
    return @"";
  }
  std::string key;
  size_t start = 0;
  while (start <= shortcut.size())
  {
    size_t plus = shortcut.find('+', start);
    std::string token = shortcut.substr(
        start, plus == std::string::npos ? plus : plus - start);
    if (token == "Cmd" || token == "Super")
    {
      *outFlags |= NSEventModifierFlagCommand;
    }
    else if (token == "Shift")
    {
      *outFlags |= NSEventModifierFlagShift;
    }
    else if (token == "Alt" || token == "Option")
    {
      *outFlags |= NSEventModifierFlagOption;
    }
    else if (token == "Ctrl" || token == "Control")
    {
      *outFlags |= NSEventModifierFlagControl;
    }
    else
    {
      key = token;
    }
    if (plus == std::string::npos)
    {
      break;
    }
    start = plus + 1;
  }
  if (key == "Space")
  {
    return @" ";
  }
  if (key == "Enter")
  {
    return @"\r";
  }
  if (key == "Tab")
  {
    return @"\t";
  }
  if (key == "Escape")
  {
    return [NSString stringWithFormat:@"%C", (unichar)0x1B];
  }
  if (key == "Left")
  {
    return [NSString stringWithFormat:@"%C", (unichar)NSLeftArrowFunctionKey];
  }
  if (key == "Right")
  {
    return [NSString stringWithFormat:@"%C", (unichar)NSRightArrowFunctionKey];
  }
  if (key == "Up")
  {
    return [NSString stringWithFormat:@"%C", (unichar)NSUpArrowFunctionKey];
  }
  if (key == "Down")
  {
    return [NSString stringWithFormat:@"%C", (unichar)NSDownArrowFunctionKey];
  }
  if (key.size() == 1)
  {
    return [[NSString stringWithUTF8String:key.c_str()] lowercaseString];
  }
  return @"";
}

static void addMenuItems(NSMenu* menu, const std::vector<evi::MenuItem>& items)
{
  menu.autoenablesItems = NO;
  for (const evi::MenuItem& item : items)
  {
    NSString* label = [NSString stringWithUTF8String:item.label.c_str()];
    if (!item.submenu.empty())
    {
      NSMenuItem* holder = [[NSMenuItem alloc] initWithTitle:label
                                                      action:nil
                                               keyEquivalent:@""];
      NSMenu* sub = [[NSMenu alloc] initWithTitle:label];
      addMenuItems(sub, item.submenu);
      holder.submenu = sub;
      [menu addItem:holder];
      if (item.windowMenu)
      {
        [sub addItem:[NSMenuItem separatorItem]];
        NSMenuItem* minimize = [[NSMenuItem alloc]
            initWithTitle:@"Minimize"
                   action:@selector(performMiniaturize:)
            keyEquivalent:@"m"];
        minimize.keyEquivalentModifierMask = NSEventModifierFlagCommand;
        [sub addItem:minimize];
        [sub addItem:[[NSMenuItem alloc] initWithTitle:@"Zoom"
                                                action:@selector(performZoom:)
                                         keyEquivalent:@""]];
        [sub addItem:[NSMenuItem separatorItem]];
        NSMenuItem* front = [[NSMenuItem alloc]
            initWithTitle:@"Bring All to Front"
                   action:@selector(arrangeInFront:)
            keyEquivalent:@""];
        front.target = NSApp;
        [sub addItem:front];
        [NSApp setWindowsMenu:sub];
        for (const auto& record : s_windows)
          [NSApp addWindowsItem:record->nsWindow
                          title:record->nsWindow.title
                       filename:NO];
      }
    }
    else
    {
      NSEventModifierFlags flags = 0;
      NSString* keyEquivalent = parseShortcut(item.shortcut, &flags);
      NSMenuItem* nsItem = [[NSMenuItem alloc]
          initWithTitle:label
                 action:@selector(menuAction:)
          keyEquivalent:keyEquivalent];
      nsItem.keyEquivalentModifierMask = flags;
      nsItem.target = s_menuTarget;
      nsItem.tag = (NSInteger)item.commandId;
      nsItem.state = item.checked ? NSControlStateValueOn
                                  : NSControlStateValueOff;
      nsItem.enabled = item.enabled;
      [menu addItem:nsItem];
    }
    if (item.separatorAfter)
    {
      [menu addItem:[NSMenuItem separatorItem]];
    }
  }
}

static void applyMenu(const std::vector<evi::MenuItem>& items)
{
  if (s_menuTarget == nil)
  {
    s_menuTarget = [[EviMenuTarget alloc] init];
  }

  NSMenu* menubar = [[NSMenu alloc] init];

  // Standard application menu with Quit.
  NSMenuItem* appHolder = [[NSMenuItem alloc] init];
  NSMenu* appMenu = [[NSMenu alloc] init];
  // An embedded Info.plist names a bare executable the way a bundle's
  // would; without one fall back to the process name.
  NSString* appName = [NSBundle mainBundle].infoDictionary[@"CFBundleName"]
                          ?: [[NSProcessInfo processInfo] processName];
  std::vector<evi::MenuItem> otherMenus;
  for (const auto& item : items)
  {
    if (item.applicationMenu)
      addMenuItems(appMenu, item.submenu);
    else
      otherMenus.push_back(item);
  }
  if (appMenu.numberOfItems > 0)
    [appMenu addItem:[NSMenuItem separatorItem]];
  NSMenuItem* quit = [[NSMenuItem alloc]
      initWithTitle:[@"Quit " stringByAppendingString:appName]
             action:@selector(quitAction:)
      keyEquivalent:@"q"];
  quit.keyEquivalentModifierMask = NSEventModifierFlagCommand;
  quit.target = s_menuTarget;
  [appMenu addItem:quit];
  appHolder.submenu = appMenu;
  [menubar addItem:appHolder];

  addMenuItems(menubar, otherMenus);
  [NSApp setMainMenu:menubar];
}

// --------------------------------------------------------------------------
// Argument parsing — partition argv into evi args and app args.
// --------------------------------------------------------------------------
#include "../evi_args.hpp"
using evi::EviArgs;
using evi::parseEviArgs;

// --------------------------------------------------------------------------
// Window factory + host
// --------------------------------------------------------------------------
static EviWindowRecord* createNativeWindow(
    const evi::WindowDesc& desc, bool isPrimary)
{
  NSRect frame = NSMakeRect(
      100,
      100,
      desc.width > 0 ? desc.width : 640,
      desc.height > 0 ? desc.height : 480);
  // Every process opens its first window on the same spot. This lets a tool
  // that starts several lay them side by side.
  if (const char* origin = isPrimary ? getenv("EVI_WINDOW_ORIGIN") : nullptr)
  {
    float x = 0, y = 0;
    if (sscanf(origin, "%f,%f", &x, &y) == 2)
    {
      frame.origin = NSMakePoint(x, y);
    }
  }
  NSUInteger style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                     NSWindowStyleMaskMiniaturizable;
  if (desc.resizable)
  {
    style |= NSWindowStyleMaskResizable;
  }
  NSWindow* nsWindow = [[NSWindow alloc]
      initWithContentRect:frame
                styleMask:style
                  backing:NSBackingStoreBuffered
                    defer:NO];
  // ARC owns the window through the record; the default yes would make
  // close release it a second time
  nsWindow.releasedWhenClosed = NO;
  [nsWindow setTitle:[NSString stringWithUTF8String:desc.title.empty()
                                                        ? "evi"
                                                        : desc.title.c_str()]];
  if (!isPrimary)
  {
    // secondary windows cascade instead of stacking on the primary
    static NSPoint cascade = NSZeroPoint;
    cascade = [nsWindow cascadeTopLeftFromPoint:cascade];
  }

  EviWindowDelegate* delegate = [[EviWindowDelegate alloc] init];
  nsWindow.delegate = delegate;

  EviView* view = [[EviView alloc] initWithFrame:frame];
  view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  nsWindow.contentView = view;

  auto window = s_metalGC->createWindowWithLayer(
      view.metalLayer, (__bridge void*)nsWindow);
  if (window == nullptr)
  {
    nsWindow.delegate = nil;
    [nsWindow close];
    return nullptr;
  }
  view.eviWindow = window.get();
  delegate.eviWindow = window.get();
  if (desc.titleBar.style != evi::TitleBarStyle::Standard)
  {
    window->setTitleBar(desc.titleBar);
  }

  auto record = std::make_unique<EviWindowRecord>();
  record->nsWindow = nsWindow;
  record->view = view;
  record->delegate = delegate;
  record->window = std::move(window);
  record->isPrimary = isPrimary;

  [nsWindow setAcceptsMouseMovedEvents:YES];
  if (!isPrimary)
  {
    // main orders the primary in after onCreate; anything created later
    // is already past it.
    [nsWindow makeKeyAndOrderFront:nil];
  }

  s_windows.push_back(std::move(record));
  return s_windows.back().get();
}

static void destroyWindowRecord(size_t index)
{
  // Raw pointer, not the vector slot: an app callback below can create a
  // window and reallocate s_windows.
  EviWindowRecord* record = s_windows[index].get();
  if (s_app != nullptr)
  {
    s_app->onWindowDestroyed(record->window.get());
  }
  // Playback may still hold this surface; the presenter waits it out before
  // the layer goes away.
  if (auto* presenter = eviPresenter())
  {
    presenter->removeWindow(record->window.get());
  }
  record->nsWindow.delegate = nil;
  [record->nsWindow orderOut:nil];
  [record->nsWindow close];
  s_windows.erase(s_windows.begin() + index);
}

// The way out, shared by the loop's own exit and by a -terminate: that
// cannot wait for it. AppKit may exit the process the moment this returns,
// so anything that has to happen on the way out happens here.
static void eviShutdown()
{
  if (s_app == nullptr)
  {
    return;
  }
  // onDestroy runs while every window is still live, as it did before
  // multi window; onWindowDestroyed then closes the books on each.
  s_app->onDestroy();
  s_app->setWindowHost(nullptr);
  while (!s_windows.empty())
  {
    destroyWindowRecord(s_windows.size() - 1);
  }
  s_app = nullptr;
  s_metalGC = nullptr;
  NSApp.delegate = nil;
}

// AppKit can leave no window key once the key one closes, and keys then
// reach nothing until a click.
static void restoreKeyWindow()
{
  if (NSApp.keyWindow != nil)
  {
    return;
  }
  for (NSWindow* window in NSApp.orderedWindows)
  {
    for (const auto& record : s_windows)
    {
      if (record->nsWindow == window && window.visible && !record->pendingClose)
      {
        [window makeKeyWindow];
        return;
      }
    }
  }
}

// Close requests settle between frames: shouldClose flags from AppKit and
// closeWindow calls from the app both land here.
static void processPendingCloses()
{
  bool closedKey = false;
  for (size_t i = s_windows.size(); i-- > 0;)
  {
    EviWindowRecord* record = s_windows[i].get();
    bool wantsClose = record->delegate.shouldClose || record->pendingClose;
    if (!wantsClose)
    {
      continue;
    }
    record->delegate.shouldClose = NO;
    record->pendingClose = false;
    if (s_app != nullptr && !s_app->onWindowClose(record->window.get()))
    {
      continue;
    }
    if (record->isPrimary)
    {
      s_quitRequested = true;
      continue;
    }
    closedKey = closedKey || record->nsWindow.keyWindow;
    destroyWindowRecord(i);
  }
  if (closedKey && !s_quitRequested)
  {
    restoreKeyWindow();
  }
}

namespace
{
// AppKit state, so every caller lands on the main thread first.
static void onMainThread(void (^block)(void))
{
  if ([NSThread isMainThread])
  {
    block();
  }
  else
  {
    dispatch_async(dispatch_get_main_queue(), block);
  }
}

class MacWindowHost : public evi::WindowHost
{
public:
  evi::WindowCapabilities capabilities() const override
  {
    return {.multiWindow = true};
  }

  evi::Window* dragTarget(evi::Window* source, float& x, float& y) override
  {
    EviWindowRecord* origin = nullptr;
    for (const auto& record : s_windows)
      if (record->window.get() == source)
        origin = record.get();
    if (!origin)
      return nullptr;
    NSPoint local = NSMakePoint(x, origin->view.bounds.size.height - y);
    NSPoint screen = [origin->nsWindow
        convertPointToScreen:[origin->view convertPoint:local toView:nil]];
    NSInteger number = [NSWindow windowNumberAtPoint:screen
                         belowWindowWithWindowNumber:0];
    for (const auto& record : s_windows)
    {
      if (record->pendingClose || record->nsWindow.windowNumber != number)
        continue;
      NSPoint point = [record->view
          convertPoint:[record->nsWindow convertPointFromScreen:screen]
              fromView:nil];
      if (!NSPointInRect(point, record->view.bounds))
        return nullptr;
      x = point.x;
      y = record->view.bounds.size.height - point.y;
      return record->window.get();
    }
    return nullptr;
  }

  void activateWindow(evi::Window* window) override
  {
    for (const auto& record : s_windows)
      if (record->window.get() == window && !record->pendingClose)
      {
        if (record->nsWindow.miniaturized)
          [record->nsWindow deminiaturize:nil];
        [record->nsWindow makeKeyAndOrderFront:nil];
        return;
      }
  }

  void setProcessIcon(
      const uint8_t* rgba, uint32_t width, uint32_t height) override
  {
    if (rgba == nullptr || width == 0 || height == 0)
    {
      return;
    }
    NSBitmapImageRep* rep = [[NSBitmapImageRep alloc]
        initWithBitmapDataPlanes:nullptr
                      pixelsWide:width
                      pixelsHigh:height
                   bitsPerSample:8
                 samplesPerPixel:4
                        hasAlpha:YES
                        isPlanar:NO
                  colorSpaceName:NSDeviceRGBColorSpace
                    bitmapFormat:NSBitmapFormatAlphaNonpremultiplied
                     bytesPerRow:width * 4
                    bitsPerPixel:32];
    if (rep == nil)
    {
      return;
    }
    memcpy(rep.bitmapData, rgba, (size_t)width * height * 4);
    NSImage* icon = [[NSImage alloc] initWithSize:NSMakeSize(width, height)];
    [icon addRepresentation:rep];
    onMainThread(^{
      NSApp.applicationIconImage = icon;
    });
  }

  evi::Window* createWindow(const evi::WindowDesc& desc) override
  {
    EviWindowRecord* record = createNativeWindow(desc, false);
    return record != nullptr ? record->window.get() : nullptr;
  }

  void closeWindow(evi::Window* window) override
  {
    for (auto& record : s_windows)
    {
      if (record->window.get() == window)
      {
        record->pendingClose = true;
        return;
      }
    }
  }
};
} // namespace

// --------------------------------------------------------------------------
// main
// --------------------------------------------------------------------------
int main(int argc, const char* argv[])
{
  @autoreleasepool
  {
    EviArgs eviArgs = parseEviArgs(argc, argv);

    // Create the app instance (user code).
    auto app = evi_make_app();
    if (!app->onArgs(rive::Span<const char*>(
            eviArgs.appArgs.data(), eviArgs.appArgs.size())))
    {
      return 1;
    }
    evi::applyHeadlessRequest(eviArgs, *app);
    evi::applyPreferredBackend(eviArgs, *app);

    // On macOS, only Metal is supported.
    if (eviArgs.backend == evi::Backend::Default)
      eviArgs.backend = evi::Backend::Metal;
    if (eviArgs.backend != evi::Backend::Metal)
    {
      fprintf(
          stderr,
          "macOS only supports the Metal backend (got '%s').\n",
          evi::backendName(eviArgs.backend));
      return 1;
    }

    // Create graphics context.
    auto gc = evi::GraphicsContext::make(eviArgs.backend);
    if (!gc)
    {
      fprintf(stderr, "Failed to create graphics context.\n");
      return 1;
    }

    auto* metalGC = static_cast<evi::MetalGraphicsContext*>(gc.get());

    // Load resources synchronously.
    if (!loadResourcesSync(app.get()))
    {
      fprintf(stderr, "Failed to load resources.\n");
      return 1;
    }

    if (eviArgs.headless)
    {
      // ---- Headless mode: offscreen window, run onDraw, exit ----
      evi::OffscreenWindowDesc desc;
      desc.width = eviArgs.headlessWidth;
      desc.height = eviArgs.headlessHeight;
      auto window = gc->createOffscreenWindow(desc);
      if (!window)
      {
        fprintf(stderr, "Failed to create offscreen window.\n");
        return 1;
      }

      app->onCreate(gc.get(), window.get());

      // In headless mode the app drives its own beginFrame/endFrame
      // loop (e.g. rive_runner renders N frames and writes PNGs).
      // We call onDraw once with a null Frame to signal "go."
      app->onDraw(window.get(), nullptr, 0.0);

      app->onDestroy();
      return 0;
    }

    // ---- Windowed mode ----
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];

    s_appDelegate = [[EviAppDelegate alloc] init];
    NSApp.delegate = s_appDelegate;
    // -run would have done this; it is what registers the Apple event
    // handlers, so the quit event the Dock sends reaches the delegate.
    [NSApp finishLaunching];

    // Launch Services registers a bare executable from its path and
    // process name alone and never opens an embedded Info.plist, so the
    // Dock and Cmd-Tab would show the file name. Push the plist's name
    // to it the way Java's -Xdock:name does. Private API, so resolved at
    // runtime and skipped if it ever goes away.
    if (NSString* name = [NSBundle mainBundle].infoDictionary[@"CFBundleName"])
    {
      typedef CFTypeRef (*GetASN)(void);
      typedef OSStatus (*SetItem)(
          int, CFTypeRef, CFStringRef, CFTypeRef, CFDictionaryRef*);
      auto getASN = (GetASN)dlsym(RTLD_DEFAULT, "_LSGetCurrentApplicationASN");
      auto setItem = (SetItem)dlsym(
          RTLD_DEFAULT, "_LSSetApplicationInformationItem");
      if (getASN != nullptr && setItem != nullptr)
      {
        setItem(
            -2,
            getASN(),
            CFSTR("LSDisplayName"),
            (__bridge CFTypeRef)name,
            nullptr);
      }
    }

    // Without a bundle there is no Info.plist for AppKit to read an icon
    // from, so the Dock would show the generic "exec" badge. The app can
    // hand one over instead.
    rive::Span<const uint8_t> iconPng = app->iconPng();
    if (!iconPng.empty())
    {
      NSData* iconData = [NSData dataWithBytesNoCopy:(void*)iconPng.data()
                                              length:iconPng.size()
                                        freeWhenDone:NO];
      NSImage* icon = [[NSImage alloc] initWithData:iconData];
      if (icon != nil)
      {
        NSApp.applicationIconImage = icon;
      }
    }

    s_metalGC = metalGC;

    evi::WindowDesc primaryDesc;
    primaryDesc.title = app->windowTitle();
    EviWindowRecord* primary = createNativeWindow(primaryDesc, true);
    if (primary == nullptr)
    {
      fprintf(stderr, "Failed to create Metal window.\n");
      return 1;
    }

    MacWindowHost windowHost;
    app->setWindowHost(&windowHost);
    app->onCreate(gc.get(), primary->window.get());
    // Every AppKit callback goes through s_app, so publishing it here is
    // what keeps one from landing on an app that has not been created.
    s_app = app.get();

    [[NSDistributedNotificationCenter defaultCenter]
        addObserverForName:@"AppleInterfaceThemeChangedNotification"
                    object:nil
                     queue:[NSOperationQueue mainQueue]
                usingBlock:^(NSNotification*) {
                  if (s_app != nullptr)
                  {
                    s_app->onAppearanceChanged();
                    // The block runs inside the wait for events, which a
                    // redraw alone would not end.
                    eviWakeMainThread();
                  }
                }];

    // The app menu (with Quit) is always present, even before the app
    // sets a menu of its own.
    applyMenu(app->menu());
    app->consumeMenuDirty();

    // A Terminal launch promotes a command-line process to a regular app.
    // Let AppKit pump events before requesting activation, then make the
    // primary window key so its first click reaches the content view.
    NSWindow* window = primary->nsWindow;
    const bool fullscreen = app->wantsFullscreen();
    dispatch_async(dispatch_get_main_queue(), ^{
      if (s_quitRequested || s_app == nullptr)
      {
        return;
      }
      [NSApp activateIgnoringOtherApps:YES];
      [window makeKeyAndOrderFront:nil];
      if (fullscreen)
      {
        window
            .collectionBehavior |= NSWindowCollectionBehaviorFullScreenPrimary;
        [window toggleFullScreen:nil];
      }
    });

    s_lastFrameTime = CFAbsoluteTimeGetCurrent();
    eviStartNestedLoopTimer();
    evi::setMainThreadWaker(eviWakeMainThread);
    if (auto* presenter = eviPresenter())
    {
      presenter->setWake(eviWakeMainThread);
    }

    uint32_t framesDrawn = 0;
    while (!s_quitRequested)
    {
      @autoreleasepool
      {
        // A deferred tick that recorded nothing, or one where every
        // window was hidden, would otherwise spin; the wait ends the
        // instant an event arrives, so input keeps its latency. Playback
        // posts one once it can take a frame again.
        NSDate* until = nil;
        if (s_deferredIdle)
        {
          until = [NSDate distantFuture];
        }
        else if (s_hiddenIdle)
        {
          until = [NSDate dateWithTimeIntervalSinceNow:1.0 / 60.0];
        }
        else if (s_demandIdle)
        {
          double timeout = app->idleTimeout();
          until = timeout < 0 ? [NSDate distantFuture]
                              : [NSDate dateWithTimeIntervalSinceNow:timeout];
        }
        s_deferredIdle = false;
        s_hiddenIdle = false;
        s_demandIdle = false;
        while (true)
        {
          NSEvent* event = [NSApp nextEventMatchingMask:NSEventMaskAny
                                              untilDate:until
                                                 inMode:NSDefaultRunLoopMode
                                                dequeue:YES];
          until = nil;
          if (event == nil)
            break;
          if (!deliverControlTab(event))
          {
            [NSApp sendEvent:event];
          }
          if (event.type == NSEventTypeKeyUp &&
              (event.modifierFlags & NSEventModifierFlagCommand))
          {
            NSView* view = NSApp.keyWindow.contentView;
            if ([view isKindOfClass:[EviView class]])
            {
              [(EviView*)view recoverKeyUp:event];
            }
          }
        }

        if (app->consumeMenuDirty())
        {
          applyMenu(app->menu());
        }

        processPendingCloses();
        if (s_quitRequested)
        {
          break;
        }

        evi::pollGamepads(s_app, primaryEviWindow());

        eviTickFrames();
        if (eviArgs.frames != 0 && ++framesDrawn >= eviArgs.frames)
        {
          s_quitRequested = true;
        }
      }
    }

    evi::setMainThreadWaker(nullptr);
    eviShutdown();
  }
  return 0;
}

#endif // EVI_PLATFORM_MACOS && !TESTING
