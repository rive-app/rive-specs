#if defined(EVI_PLATFORM_IOS) && !defined(TESTING)

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <UIKit/UIKit.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "evi/app.hpp"
#include "evi/appearance.hpp"
#include "evi/backend.hpp"
#include "evi/clipboard.hpp"
#include "evi/deferred_presenter.hpp"
#include "evi/on_screen_keyboard.hpp"
#include "evi/restart.hpp"
#include "evi/safe_area.hpp"
#include "../../backend/metal/graphics_context_metal.h"

extern bool loadResourcesSync(evi::App* app);

// --------------------------------------------------------------------------
// Globals for event forwarding.
// --------------------------------------------------------------------------
static evi::App* s_app = nullptr;
static evi::Window* s_window = nullptr;
static std::unique_ptr<evi::App> s_appOwner;
static std::unique_ptr<evi::GraphicsContext> s_gcOwner;
static std::unique_ptr<evi::Window> s_windowOwner;
static std::optional<std::vector<std::string>> s_restartArgs;

// --------------------------------------------------------------------------
// Argument parsing — on iOS argv comes through via the usual main(argc,argv)
// which devicectl/simctl populate via --arg flags.
// --------------------------------------------------------------------------
#include "../evi_args.hpp"
#include "../hold_audio.hpp"
#include "../main_thread_tasks.hpp"
using evi::EviArgs;
using evi::parseEviArgs;

// Resolve a bundle resource name (e.g. "dusty.riv") to its full on-device
// path. The evi script bundles whatever `--riv=<host-path>` selected under
// its basename, so host-side `--riv=/Users/.../dusty.riv` becomes
// `--riv=dusty.riv` here, which this routine turns into the full bundle
// path rive_runner's file loader opens.
static std::string resolveBundledRiv(const std::string& name)
{
  NSString* nsName = [NSString stringWithUTF8String:name.c_str()];
  NSString* stem = [nsName stringByDeletingPathExtension];
  NSString* ext = [nsName pathExtension];
  if ([ext length] == 0)
    ext = @"riv";
  NSString* path = [[NSBundle mainBundle] pathForResource:stem ofType:ext];
  return path ? std::string(path.UTF8String) : std::string();
}

// Scan the bundle for any .riv and return the first match. Used as a
// fallback when no --riv= was supplied on the command line.
static std::string firstBundledRivPath()
{
  NSArray<NSString*>* paths = [[NSBundle mainBundle]
      pathsForResourcesOfType:@"riv"
                  inDirectory:nil];
  NSString* first = paths.firstObject;
  return first ? std::string(first.UTF8String) : std::string();
}

// Normalize a `--riv=` appArg into a full bundle path. Basenames get
// resolved against the app bundle; absolute paths pass through. Returns
// empty if the arg is not a `--riv=` or the resource cannot be found.
static std::string resolveRivArg(const char* arg)
{
  if (strncmp(arg, "--riv=", 6) != 0)
    return std::string();
  const char* value = arg + 6;
  if (strchr(value, '/') != nullptr)
    return std::string(value);
  return resolveBundledRiv(value);
}

// Writable path for headless output. NSDocumentDirectory is accessible to
// `xcrun devicectl device copy from`.
static std::string documentsDir()
{
  NSArray* paths = NSSearchPathForDirectoriesInDomains(
      NSDocumentDirectory, NSUserDomainMask, YES);
  NSString* d = paths.firstObject;
  return d ? std::string(d.UTF8String) : std::string();
}

// --------------------------------------------------------------------------
// Metal-backed UIView — CAMetalLayer as its layer class.
// --------------------------------------------------------------------------
@interface EviMetalView : UIView <UIKeyInput>
@property(nonatomic, readonly) CAMetalLayer* metalLayer;
@property(nonatomic) BOOL showsOnScreenKeyboard;
@property(nonatomic) CGFloat keyboardHeight;
- (void)fitDrawable;
@end

static EviMetalView* s_metalView = nil;

// Touches reach the app as pointers in points, like every platform's; each
// finger keeps the lowest free touch index while it is down.
static std::map<const void*, uint32_t> s_touchIndices;

static evi::PointerEvent pointerForTouch(UITouch* touch, UIView* view)
{
  CGPoint point = [touch locationInView:view];
  evi::PointerEvent event;
  event.x = (float)point.x;
  event.y = (float)point.y;
  event.button = evi::PointerButton::Left;
  // Without UIApplicationSupportsIndirectInputEvents an iPad's trackpad and
  // mouse arrive as fingers too.
  event.kind = touch.type == UITouchTypePencil ? evi::PointerKind::pen
                                               : evi::PointerKind::touch;
  const void* key = (__bridge const void*)touch;
  auto it = s_touchIndices.find(key);
  if (it == s_touchIndices.end())
  {
    auto taken = [](uint32_t index) {
      for (const auto& entry : s_touchIndices)
      {
        if (entry.second == index)
        {
          return true;
        }
      }
      return false;
    };
    uint32_t index = 0;
    while (taken(index))
    {
      index++;
    }
    it = s_touchIndices.emplace(key, index).first;
  }
  event.touchIndex = it->second;
  return event;
}

static evi::KeyCode keyCodeFromHIDUsage(UIKeyboardHIDUsage usage)
{
  auto offsetFrom = [](evi::KeyCode first, long offset) {
    return static_cast<evi::KeyCode>(static_cast<uint32_t>(first) + offset);
  };
  if (usage >= UIKeyboardHIDUsageKeyboardA &&
      usage <= UIKeyboardHIDUsageKeyboardZ)
    return offsetFrom(evi::KeyCode::A, usage - UIKeyboardHIDUsageKeyboardA);
  // HID numbers the digit keys 1 to 9, then 0.
  if (usage >= UIKeyboardHIDUsageKeyboard1 &&
      usage <= UIKeyboardHIDUsageKeyboard9)
    return offsetFrom(evi::KeyCode::Num1, usage - UIKeyboardHIDUsageKeyboard1);
  // evi has no keypad digits, so they read as the number row.
  if (usage >= UIKeyboardHIDUsageKeypad1 && usage <= UIKeyboardHIDUsageKeypad9)
    return offsetFrom(evi::KeyCode::Num1, usage - UIKeyboardHIDUsageKeypad1);
  if (usage >= UIKeyboardHIDUsageKeyboardF1 &&
      usage <= UIKeyboardHIDUsageKeyboardF12)
    return offsetFrom(evi::KeyCode::F1, usage - UIKeyboardHIDUsageKeyboardF1);
  switch (usage)
  {
    case UIKeyboardHIDUsageKeyboard0:
    case UIKeyboardHIDUsageKeypad0:
      return evi::KeyCode::Num0;
    case UIKeyboardHIDUsageKeyboardSpacebar:
      return evi::KeyCode::Space;
    case UIKeyboardHIDUsageKeyboardQuote:
      return evi::KeyCode::Apostrophe;
    case UIKeyboardHIDUsageKeyboardComma:
      return evi::KeyCode::Comma;
    case UIKeyboardHIDUsageKeyboardHyphen:
      return evi::KeyCode::Minus;
    case UIKeyboardHIDUsageKeyboardPeriod:
      return evi::KeyCode::Period;
    case UIKeyboardHIDUsageKeyboardSlash:
      return evi::KeyCode::Slash;
    case UIKeyboardHIDUsageKeyboardSemicolon:
      return evi::KeyCode::Semicolon;
    case UIKeyboardHIDUsageKeyboardEqualSign:
      return evi::KeyCode::Equal;
    case UIKeyboardHIDUsageKeyboardOpenBracket:
      return evi::KeyCode::LeftBracket;
    case UIKeyboardHIDUsageKeyboardBackslash:
      return evi::KeyCode::Backslash;
    case UIKeyboardHIDUsageKeyboardCloseBracket:
      return evi::KeyCode::RightBracket;
    case UIKeyboardHIDUsageKeyboardGraveAccentAndTilde:
      return evi::KeyCode::GraveAccent;
    case UIKeyboardHIDUsageKeyboardEscape:
      return evi::KeyCode::Escape;
    case UIKeyboardHIDUsageKeyboardReturnOrEnter:
    case UIKeyboardHIDUsageKeypadEnter:
      return evi::KeyCode::Enter;
    case UIKeyboardHIDUsageKeyboardTab:
      return evi::KeyCode::Tab;
    case UIKeyboardHIDUsageKeyboardDeleteOrBackspace:
      return evi::KeyCode::Backspace;
    case UIKeyboardHIDUsageKeyboardDeleteForward:
      return evi::KeyCode::Delete;
    case UIKeyboardHIDUsageKeyboardInsert:
      return evi::KeyCode::Insert;
    case UIKeyboardHIDUsageKeyboardRightArrow:
      return evi::KeyCode::Right;
    case UIKeyboardHIDUsageKeyboardLeftArrow:
      return evi::KeyCode::Left;
    case UIKeyboardHIDUsageKeyboardDownArrow:
      return evi::KeyCode::Down;
    case UIKeyboardHIDUsageKeyboardUpArrow:
      return evi::KeyCode::Up;
    case UIKeyboardHIDUsageKeyboardPageUp:
      return evi::KeyCode::PageUp;
    case UIKeyboardHIDUsageKeyboardPageDown:
      return evi::KeyCode::PageDown;
    case UIKeyboardHIDUsageKeyboardHome:
      return evi::KeyCode::Home;
    case UIKeyboardHIDUsageKeyboardEnd:
      return evi::KeyCode::End;
    case UIKeyboardHIDUsageKeyboardCapsLock:
      return evi::KeyCode::CapsLock;
    case UIKeyboardHIDUsageKeyboardScrollLock:
      return evi::KeyCode::ScrollLock;
    case UIKeyboardHIDUsageKeypadNumLock:
      return evi::KeyCode::NumLock;
    case UIKeyboardHIDUsageKeyboardPrintScreen:
      return evi::KeyCode::PrintScreen;
    case UIKeyboardHIDUsageKeyboardLeftShift:
      return evi::KeyCode::LeftShift;
    case UIKeyboardHIDUsageKeyboardRightShift:
      return evi::KeyCode::RightShift;
    case UIKeyboardHIDUsageKeyboardLeftControl:
      return evi::KeyCode::LeftControl;
    case UIKeyboardHIDUsageKeyboardRightControl:
      return evi::KeyCode::RightControl;
    case UIKeyboardHIDUsageKeyboardLeftAlt:
      return evi::KeyCode::LeftAlt;
    case UIKeyboardHIDUsageKeyboardRightAlt:
      return evi::KeyCode::RightAlt;
    case UIKeyboardHIDUsageKeyboardLeftGUI:
      return evi::KeyCode::LeftSuper;
    case UIKeyboardHIDUsageKeyboardRightGUI:
      return evi::KeyCode::RightSuper;
    default:
      return evi::KeyCode::Unknown;
  }
}

static evi::ModifierKeys modifiersFromUIKeyFlags(UIKeyModifierFlags flags)
{
  evi::ModifierKeys modifiers = evi::ModifierKeys::None;
  if (flags & UIKeyModifierShift)
    modifiers = modifiers | evi::ModifierKeys::Shift;
  if (flags & UIKeyModifierControl)
    modifiers = modifiers | evi::ModifierKeys::Control;
  if (flags & UIKeyModifierAlternate)
    modifiers = modifiers | evi::ModifierKeys::Alt;
  if (flags & UIKeyModifierCommand)
    modifiers = modifiers | evi::ModifierKeys::Super;
  return modifiers;
}

// Keys that type nothing report control characters (Enter, Tab, Delete) or,
// for arrows, Escape and the function keys, the name of a UIKeyInput constant
// such as "UIKeyInputLeftArrow".
static bool isTypedText(NSString* characters)
{
  if (characters.length == 0 || [characters hasPrefix:@"UIKeyInput"])
  {
    return false;
  }
  unichar first = [characters characterAtIndex:0];
  return first >= 0x20 && first != 0x7f;
}

static void sendKey(UIKey* key, bool isDown)
{
  evi::KeyboardEvent event{
      .key = keyCodeFromHIDUsage(key.keyCode),
      .modifiers = modifiersFromUIKeyFlags(key.modifierFlags)};
  if (!isDown)
  {
    s_app->onKeyUp(s_window, event);
    return;
  }
  s_app->onKeyDown(s_window, event);

  // As on macOS, a key pressed with Control or Command is a shortcut, not
  // text.
  bool isShortcut = key.modifierFlags &
                    (UIKeyModifierControl | UIKeyModifierCommand);
  if (!isShortcut && isTypedText(key.characters))
  {
    s_app->onTextInput(s_window, key.characters.UTF8String);
  }
}

static void pressAndReleaseKey(evi::KeyCode key)
{
  s_app->onKeyDown(s_window, evi::KeyboardEvent{.key = key});
  s_app->onKeyUp(s_window, evi::KeyboardEvent{.key = key});
}

// The iPad's hide-keyboard key takes first responder away from the view, so
// it takes it back before the keyboard can show again.
void evi::setOnScreenKeyboardVisible(bool visible)
{
  s_metalView.showsOnScreenKeyboard = visible;
  [s_metalView becomeFirstResponder];
  [s_metalView reloadInputViews];
}

evi::SafeArea evi::safeArea()
{
  UIEdgeInsets insets = s_metalView.safeAreaInsets;
  CGFloat keyboard = s_metalView.keyboardHeight;
  return {
      .top = (float)insets.top,
      .left = (float)insets.left,
      .bottom = (float)MAX(insets.bottom, keyboard),
      .right = (float)insets.right,
      .keyboard = keyboard > insets.bottom};
}

std::string evi::clipboardText()
{
  NSString* text = UIPasteboard.generalPasteboard.string;
  return text != nil ? std::string(text.UTF8String) : std::string();
}

void evi::setClipboardText(const std::string& text)
{
  UIPasteboard.generalPasteboard.string = @(text.c_str());
}

// The scene's, since the app may have set its window's.
evi::Appearance evi::systemAppearance()
{
  return s_metalView.window.windowScene.traitCollection.userInterfaceStyle ==
                 UIUserInterfaceStyleLight
             ? evi::Appearance::light
             : evi::Appearance::dark;
}

void evi::setAppAppearance(std::optional<evi::Appearance> appearance)
{
  s_metalView.window
      .overrideUserInterfaceStyle = !appearance.has_value()
                                        ? UIUserInterfaceStyleUnspecified
                                    : *appearance == evi::Appearance::dark
                                        ? UIUserInterfaceStyleDark
                                        : UIUserInterfaceStyleLight;
}

void evi::restartApp(std::vector<std::string> args)
{
  s_restartArgs = std::move(args);
}

static void drainFrames()
{
  if (evi::DeferredPresenter* presenter = s_gcOwner != nullptr
                                              ? s_gcOwner->deferredPresenter()
                                              : nullptr)
  {
    presenter->drain();
  }
}

static void sendResize()
{
  if (s_app == nullptr || s_window == nullptr)
  {
    return;
  }
  s_app->onResize(
      s_window,
      {.width = s_window->width(),
       .height = s_window->height(),
       .dpiScale = s_window->dpiScale()});
}

@implementation EviMetalView

+ (Class)layerClass
{
  return [CAMetalLayer class];
}
- (CAMetalLayer*)metalLayer
{
  return (CAMetalLayer*)self.layer;
}

// UIKit resizes the view on rotation but never its drawable.
- (void)fitDrawable
{
  CAMetalLayer* layer = self.metalLayer;
  CGSize size = CGSizeMake(
      self.bounds.size.width * layer.contentsScale,
      self.bounds.size.height * layer.contentsScale);
  if (CGSizeEqualToSize(size, layer.drawableSize))
  {
    return;
  }
  drainFrames();
  layer.drawableSize = size;
  sendResize();
}

- (void)safeAreaInsetsDidChange
{
  [super safeAreaInsetsDidChange];
  sendResize();
}

- (void)keyboardWillChangeFrame:(NSNotification*)notification
{
  CGRect frame = [notification.userInfo[UIKeyboardFrameEndUserInfoKey]
      CGRectValue];
  frame = [self convertRect:frame
        fromCoordinateSpace:self.window.screen.coordinateSpace];
  // An iPad's floating keyboard lies over the app instead.
  bool docked = CGRectGetMaxY(frame) >= CGRectGetMaxY(self.bounds) &&
                CGRectGetWidth(frame) >= CGRectGetWidth(self.bounds);
  self.keyboardHeight = docked ? MAX(0,
                                     CGRectGetMaxY(self.bounds) -
                                         CGRectGetMinY(frame))
                               : 0;
  sendResize();
}

- (void)keyboardWillHide:(NSNotification*)notification
{
  self.keyboardHeight = 0;
  sendResize();
}

- (void)layoutSubviews
{
  [super layoutSubviews];
  [self fitDrawable];
}

- (void)touchesBegan:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event
{
  for (UITouch* touch in touches)
  {
    if (s_app != nullptr && s_window != nullptr)
    {
      // A finger lands with no hover first, which a mouse always has;
      // a still tap would otherwise never move the pointer at all.
      evi::PointerEvent pointer = pointerForTouch(touch, self);
      s_app->onPointerMove(s_window, pointer);
      s_app->onPointerDown(s_window, pointer);
    }
  }
}

- (void)touchesMoved:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event
{
  for (UITouch* touch in touches)
  {
    if (s_app != nullptr && s_window != nullptr)
    {
      s_app->onPointerMove(s_window, pointerForTouch(touch, self));
    }
  }
}

- (void)endTouches:(NSSet<UITouch*>*)touches cancelled:(BOOL)cancelled
{
  for (UITouch* touch in touches)
  {
    if (s_app != nullptr && s_window != nullptr)
    {
      evi::PointerEvent pointer = pointerForTouch(touch, self);
      pointer.cancelled = cancelled;
      s_app->onPointerUp(s_window, pointer);
    }
    s_touchIndices.erase((__bridge const void*)touch);
  }
}

- (void)touchesEnded:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event
{
  [self endTouches:touches cancelled:NO];
}

- (void)touchesCancelled:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event
{
  [self endTouches:touches cancelled:YES];
}

// UIKit sends hardware key presses to the first responder only.
- (BOOL)canBecomeFirstResponder
{
  return YES;
}

- (void)didMoveToWindow
{
  [super didMoveToWindow];
  [self becomeFirstResponder];
}

// The view stays first responder, so as a UIKeyInput it would always have the
// on-screen keyboard up; an empty input view stands in until the app asks.
- (UIView*)inputView
{
  static UIView* noKeyboard = [[UIView alloc] initWithFrame:CGRectZero];
  return self.showsOnScreenKeyboard ? nil : noKeyboard;
}

- (UITextAutocapitalizationType)autocapitalizationType
{
  return UITextAutocapitalizationTypeNone;
}

- (UITextAutocorrectionType)autocorrectionType
{
  return UITextAutocorrectionTypeNo;
}

- (UITextSpellCheckingType)spellCheckingType
{
  return UITextSpellCheckingTypeNo;
}

- (UITextSmartQuotesType)smartQuotesType
{
  return UITextSmartQuotesTypeNo;
}

- (UITextSmartDashesType)smartDashesType
{
  return UITextSmartDashesTypeNo;
}

- (UITextSmartInsertDeleteType)smartInsertDeleteType
{
  return UITextSmartInsertDeleteTypeNo;
}

// The on-screen keyboard types through these three. Hardware keys don't: they
// stop at pressesBegan.
- (void)insertText:(NSString*)text
{
  if ([text isEqualToString:@"\n"])
  {
    pressAndReleaseKey(evi::KeyCode::Enter);
    return;
  }
  s_app->onTextInput(s_window, text.UTF8String);
}

- (void)deleteBackward
{
  pressAndReleaseKey(evi::KeyCode::Backspace);
}

// The app holds the text, so the keyboard is told there is always some to
// delete.
- (BOOL)hasText
{
  return YES;
}

- (void)pressesBegan:(NSSet<UIPress*>*)presses withEvent:(UIPressesEvent*)event
{
  for (UIPress* press in presses)
  {
    sendKey(press.key, true);
  }
}

- (void)pressesEnded:(NSSet<UIPress*>*)presses withEvent:(UIPressesEvent*)event
{
  for (UIPress* press in presses)
  {
    sendKey(press.key, false);
  }
}

// UIKit cancels the presses still held when the app leaves the screen.
- (void)pressesCancelled:(NSSet<UIPress*>*)presses
               withEvent:(UIPressesEvent*)event
{
  [self pressesEnded:presses withEvent:event];
}

@end

static void remakeApp(const std::vector<std::string>& args)
{
  s_app->onDestroy();
  s_app = nullptr;
  s_appOwner.reset();
  evi::dropMainThreadTasks();
  evi::setOnScreenKeyboardVisible(false);
  s_appOwner = evi_make_app();
  std::vector<const char*> argv;
  for (const std::string& arg : args)
  {
    argv.push_back(arg.c_str());
  }
  if (!s_appOwner->onArgs({argv.data(), argv.size()}) ||
      !loadResourcesSync(s_appOwner.get()))
  {
    NSLog(@"evi: the app did not start again");
    exit(1);
  }
  s_app = s_appOwner.get();
  s_app->onCreate(s_gcOwner.get(), s_window);
}

// --------------------------------------------------------------------------
// View controller with the Metal view.
// --------------------------------------------------------------------------
@interface EviViewController : UIViewController
@property(nonatomic) EviMetalView* metalView;
@property(nonatomic) CADisplayLink* displayLink;
@property(nonatomic) CFAbsoluteTime lastTime;
@end

@implementation EviViewController

- (void)loadView
{
  self.view = [[EviMetalView alloc] initWithFrame:CGRectZero];
  self.view.multipleTouchEnabled = YES;
  self.view.backgroundColor = [UIColor blackColor];
  self.metalView = (EviMetalView*)self.view;
  s_metalView = self.metalView;
  NSNotificationCenter* center = NSNotificationCenter.defaultCenter;
  [center addObserver:self.metalView
             selector:@selector(keyboardWillChangeFrame:)
                 name:UIKeyboardWillChangeFrameNotification
               object:nil];
  [center addObserver:self.metalView
             selector:@selector(keyboardWillHide:)
                 name:UIKeyboardWillHideNotification
               object:nil];
}

- (void)displayTick
{
  CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
  double elapsed = self.lastTime > 0 ? (now - self.lastTime) : 1.0 / 60.0;
  self.lastTime = now;
  evi::runMainThreadTasks();
  if (s_restartArgs.has_value())
  {
    remakeApp(*std::exchange(s_restartArgs, std::nullopt));
  }
  if (s_window && s_app)
  {
    if (s_app->appDrivesFrames())
    {
      s_app->onDraw(s_window, nullptr, elapsed);
      return;
    }
    if (!s_app->needsFrame(s_window))
    {
      return;
    }
    if (evi::DeferredPresenter* presenter = s_gcOwner->deferredPresenter())
    {
      if (presenter->canAccept(s_window))
      {
        s_app->onDraw(s_window, presenter->beginRecord(s_window), elapsed);
        presenter->endRecord(s_window);
      }
      return;
    }
    auto* frame = s_window->beginFrame();
    if (frame != nullptr)
    {
      s_app->onDraw(s_window, frame, elapsed);
      s_window->endFrame(frame);
    }
  }
}

- (void)startRendering
{
  self.displayLink = [CADisplayLink
      displayLinkWithTarget:self
                   selector:@selector(displayTick)];
  // Past 60 only where the app's Info.plist allows it.
  self.displayLink.preferredFrameRateRange = CAFrameRateRangeMake(60, 120, 120);
  [self.displayLink addToRunLoop:NSRunLoop.mainRunLoop
                         forMode:NSDefaultRunLoopMode];
}

@end

// --------------------------------------------------------------------------
// App and scene delegates. Apps built with the iOS 27 SDK must use scenes, so
// the window is made when the scene connects.
// --------------------------------------------------------------------------
@interface EviSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(nonatomic) UIWindow* window;
@property(nonatomic) EviViewController* vc;
@end

@implementation EviSceneDelegate

- (void)scene:(UIScene*)scene
    willConnectToSession:(UISceneSession*)session
                 options:(UISceneConnectionOptions*)connectionOptions
{
  if (![scene isKindOfClass:[UIWindowScene class]])
    return;
  UIWindowScene* windowScene = (UIWindowScene*)scene;
  self.window = [[UIWindow alloc] initWithWindowScene:windowScene];
  self.vc = [[EviViewController alloc] init];
  self.window.rootViewController = self.vc;
  [self.window makeKeyAndVisible];

  // The Metal layer exists now; wire it to the graphics context.
  CAMetalLayer* layer = self.vc.metalView.metalLayer;
  layer.contentsScale = windowScene.screen.nativeScale;
  [self.vc.metalView fitDrawable];

  auto* metalGC = static_cast<evi::MetalGraphicsContext*>(s_gcOwner.get());
  s_windowOwner = metalGC->createWindowWithLayer(layer);
  if (!s_windowOwner)
  {
    NSLog(@"evi: failed to create Metal window");
    return;
  }
  s_window = s_windowOwner.get();

  s_app->onCreate(s_gcOwner.get(), s_window);
  for (NSUserActivity* activity in connectionOptions.userActivities)
  {
    [self scene:scene continueUserActivity:activity];
  }
  [self.vc startRendering];
}

// A universal link, at launch or while the app runs.
- (void)scene:(UIScene*)scene continueUserActivity:(NSUserActivity*)activity
{
  if (activity.webpageURL != nil)
    s_app->onOpenLink(activity.webpageURL.absoluteString.UTF8String);
}

// Suspend when the app stops being active (a call, the app switcher, going
// home) and Resume when it's back, as on Android.
- (void)sceneWillResignActive:(UIScene*)scene
{
  evi::holdAudio(true);
  if (s_app)
    s_app->onLifecycle(evi::LifecycleEvent::Suspend);
}

// Pause frames ourselves in the background, so none can run on return before
// the clock is reset and get the whole time away as its elapsed time.
- (void)sceneDidEnterBackground:(UIScene*)scene
{
  self.vc.displayLink.paused = YES;
  drainFrames();
}

- (void)sceneWillEnterForeground:(UIScene*)scene
{
  self.vc.lastTime = 0;
  self.vc.displayLink.paused = NO;
}

- (void)windowScene:(UIWindowScene*)windowScene
    didUpdateCoordinateSpace:(id<UICoordinateSpace>)previousCoordinateSpace
        interfaceOrientation:(UIInterfaceOrientation)previousOrientation
             traitCollection:(UITraitCollection*)previousTraits
{
  if (s_app && previousTraits.userInterfaceStyle !=
                   windowScene.traitCollection.userInterfaceStyle)
  {
    s_app->onAppearanceChanged();
  }
}

- (void)sceneDidBecomeActive:(UIScene*)scene
{
  evi::holdAudio(false);
  if (s_app)
    s_app->onLifecycle(evi::LifecycleEvent::Resume);
}

@end

@interface EviAppDelegate : NSObject <UIApplicationDelegate>
@end

@implementation EviAppDelegate

- (BOOL)application:(UIApplication*)application
    didFinishLaunchingWithOptions:(NSDictionary*)launchOptions
{
  return YES;
}

- (UISceneConfiguration*)application:(UIApplication*)application
    configurationForConnectingSceneSession:(UISceneSession*)session
                                   options:(UISceneConnectionOptions*)options
{
  UISceneConfiguration* configuration = [[UISceneConfiguration alloc]
      initWithName:@"Default"
       sessionRole:session.role];
  configuration.delegateClass = [EviSceneDelegate class];
  return configuration;
}

- (void)applicationWillTerminate:(UIApplication*)application
{
  drainFrames();
  if (s_app)
    s_app->onDestroy();
  s_windowOwner.reset();
  s_gcOwner.reset();
  s_appOwner.reset();
  s_app = nullptr;
  s_window = nullptr;
}

@end

// --------------------------------------------------------------------------
// Headless mode entry — runs the offscreen Metal path in the main thread,
// then exits the process. The UIApplication run loop is never started.
// --------------------------------------------------------------------------
static int runHeadless(const EviArgs& eviArgs)
{
  auto gc = evi::GraphicsContext::make(evi::Backend::Metal);
  if (!gc)
  {
    NSLog(@"evi: failed to create Metal graphics context");
    return 1;
  }

  auto app = evi_make_app();

  // Pre-populate argv with --riv=, --headless, --out-dir=Documents, etc.
  std::vector<std::string> argStrings;
  std::vector<const char*> argv;
  std::string riv;
  for (const char* a : eviArgs.appArgs)
  {
    std::string resolved = resolveRivArg(a);
    if (!resolved.empty())
    {
      riv = resolved;
      break;
    }
  }
  if (riv.empty())
    riv = firstBundledRivPath();
  if (!riv.empty())
    argStrings.emplace_back("--riv=" + riv);
  argStrings.emplace_back("--headless");
  std::string docs = documentsDir();
  if (!docs.empty())
  {
    argStrings.emplace_back("--out-dir=" + docs);
  }
  char vp[32];
  snprintf(
      vp,
      sizeof(vp),
      "--viewport=%ux%u",
      eviArgs.headlessWidth,
      eviArgs.headlessHeight);
  argStrings.emplace_back(vp);
  // Pass through anything the user gave us too (e.g. --frames).
  for (const char* a : eviArgs.appArgs)
  {
    // Skip items we've already synthesized.
    if (strncmp(a, "--riv=", 6) == 0 || strcmp(a, "--headless") == 0 ||
        strncmp(a, "--viewport=", 11) == 0 || strncmp(a, "--out-dir=", 10) == 0)
    {
      continue;
    }
    argStrings.emplace_back(a);
  }
  for (auto& s : argStrings)
    argv.push_back(s.c_str());
  if (!app->onArgs(rive::Span<const char*>(argv.data(), argv.size())))
  {
    NSLog(@"evi: app rejected args");
    return 1;
  }

  if (!loadResourcesSync(app.get()))
  {
    NSLog(@"evi: resource load failed");
    return 1;
  }

  evi::OffscreenWindowDesc desc;
  desc.width = eviArgs.headlessWidth;
  desc.height = eviArgs.headlessHeight;
  auto window = gc->createOffscreenWindow(desc);
  if (!window)
  {
    NSLog(@"evi: failed to create offscreen window");
    return 1;
  }

  app->onCreate(gc.get(), window.get());
  app->onDraw(window.get(), nullptr, 0.0);
  app->onDestroy();
  NSLog(@"evi: headless render complete; PNGs at %s", docs.c_str());
  return 0;
}

// --------------------------------------------------------------------------
// main
// --------------------------------------------------------------------------
int main(int argc, const char* argv[])
{
  @autoreleasepool
  {
    EviArgs eviArgs = parseEviArgs(argc, argv);
    if (eviArgs.backend == evi::Backend::Default)
      eviArgs.backend = evi::Backend::Metal;
    if (eviArgs.backend != evi::Backend::Metal)
    {
      NSLog(
          @"iOS only supports Metal (got %s)",
          evi::backendName(eviArgs.backend));
      return 1;
    }

    if (eviArgs.headless)
    {
      return runHeadless(eviArgs);
    }

    // Windowed path: construct the graphics context + app here so the
    // AppDelegate can wire them in didFinishLaunchingWithOptions.
    s_gcOwner = evi::GraphicsContext::make(evi::Backend::Metal);
    if (!s_gcOwner)
    {
      NSLog(@"evi: Metal context creation failed");
      return 1;
    }
    s_appOwner = evi_make_app();

    // Build argv for the app. Resolve any --riv=<basename> in user args
    // against the bundle; fall back to the first bundled .riv otherwise.
    std::vector<std::string> argStrings;
    std::vector<const char*> appArgv;
    std::string riv;
    for (const char* a : eviArgs.appArgs)
    {
      std::string resolved = resolveRivArg(a);
      if (!resolved.empty())
      {
        riv = resolved;
        break;
      }
    }
    if (riv.empty())
      riv = firstBundledRivPath();
    if (!riv.empty())
      argStrings.emplace_back("--riv=" + riv);
    for (const char* a : eviArgs.appArgs)
    {
      if (strncmp(a, "--riv=", 6) == 0)
        continue;
      argStrings.emplace_back(a);
    }
    for (auto& s : argStrings)
      appArgv.push_back(s.c_str());
    if (!s_appOwner->onArgs(
            rive::Span<const char*>(appArgv.data(), appArgv.size())))
    {
      NSLog(@"evi: app rejected args");
      return 1;
    }

    if (!loadResourcesSync(s_appOwner.get()))
    {
      NSLog(@"evi: resource load failed");
      return 1;
    }

    s_app = s_appOwner.get();

    return UIApplicationMain(
        argc, (char**)argv, nil, NSStringFromClass([EviAppDelegate class]));
  }
}

#endif // EVI_PLATFORM_IOS && !TESTING
