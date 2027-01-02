#ifndef _EVI_APP_HPP_
#define _EVI_APP_HPP_

#include "evi/backend.hpp"
#include "evi/event.hpp"
#include "evi/graphics_context.hpp"
#include "evi/menu.hpp"
#include "evi/window.hpp"
#include "evi/window_host.hpp"
#include "rive/span.hpp"
#include "rive/text/font_hb.hpp"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace evi
{

class Resource;

/// Base class for evi applications. Subclass and override the virtual
/// hooks; the per hook docs below follow the call order.
class App
{
public:
  virtual ~App() = default;

  /// Called before onCreate with any command-line arguments that evi itself
  /// did not consume. Return false to abort startup with an error.
  virtual bool onArgs(rive::Span<const char*> args) { return true; }

  /// An offscreen run the app selects from its own flags, so a command like
  /// a screenshot does not also need --headless. Consulted right after
  /// onArgs; a width or height of zero keeps the --viewport size.
  struct HeadlessRequest
  {
    bool wanted = false;
    uint32_t width = 0;
    uint32_t height = 0;
  };
  virtual HeadlessRequest headlessRequest() const { return {}; }

  /// The backend to draw with, asked after onArgs and before any graphics
  /// exist; a --backend flag wins. It must be one isBackendBuilt allows.
  virtual Backend preferredBackend() const { return Backend::Default; }

  /// Opens the primary window fullscreen, covering its display with no
  /// chrome. Consulted once, before the window opens. Ignored on
  /// platforms that own the whole screen already.
  virtual bool wantsFullscreen() const { return false; }

  /// Encoded PNG bytes for the process icon, shown in the Dock, Cmd-Tab
  /// and the app menu on macOS and the taskbar on Windows and Linux.
  /// Consulted once, before the primary window opens;
  /// WindowHost::setProcessIcon replaces it later. Empty keeps the
  /// platform's default; a bare executable gets the generic "exec" icon on
  /// macOS, so a shipped app should return one.
  virtual rive::Span<const uint8_t> iconPng() const { return {}; }

  /// The primary window's title until the app sets its own.
  virtual const char* windowTitle() const { return "evi"; }

  /// Called once after the graphics context and primary window are ready.
  /// Both stay valid while the app is off screen; Android on GL rebuilds only
  /// the window's surface when it comes back, and onDraw stops until then.
  /// Android on Vulkan still rebuilds the whole app.
  virtual void onCreate(GraphicsContext* gc, Window* primaryWindow)
  {
    m_gc = gc;
    m_primaryWindow = primaryWindow;
  }

  /// Called every frame. Draw into the frame acquired from window.
  virtual void onDraw(Window* window, Frame* frame, double elapsed) {}

  /// Return true to take over frame acquisition: the platform loop stops
  /// calling Window::beginFrame/endFrame and ticks onDraw with a null
  /// Frame; the app calls them itself, from any single thread (e.g. a
  /// render thread replaying deferred frames).
  virtual bool appDrivesFrames() const { return false; }

  /// Frames on demand. Asked on the UI thread before each of the window's
  /// frames; false skips it, so no drawable is acquired, onDraw is not
  /// called and the window keeps what it shows. While no window wants a
  /// frame the loop sleeps until input arrives, postToMainThread wakes it
  /// or idleTimeout passes. Desktop platforms only; the rest draw every
  /// frame.
  virtual bool needsFrame(Window* window) { return true; }

  /// Longest the loop sleeps while no window wants a frame, in seconds, for
  /// work due later such as a blinking caret. Negative sleeps until woken.
  virtual double idleTimeout() const { return -1.0; }

  /// Called before shutdown, while every window the app opened is still
  /// live so it can release anything that names one. Each window is then
  /// destroyed, so onWindowDestroyed for the windows still open at exit
  /// arrives after this.
  virtual void onDestroy() {}

  // --- Input events ---
  /// Modifiers arrive as keys too (KeyCode::LeftShift and so on). An up
  /// reports the KeyCode its down did. Keys still held when the window
  /// loses focus get their up then, with no modifiers, and their late
  /// release is dropped. macOS Caps Lock reports each toggle as a down then
  /// an up.
  virtual void onKeyDown(Window* window, const KeyboardEvent& event) {}
  virtual void onKeyUp(Window* window, const KeyboardEvent& event) {}
  /// Composed text produced by a key press, as a UTF-8 string. Fired after
  /// onKeyDown for keys that yield printable characters.
  virtual void onTextInput(Window* window, const char* utf8) {}
  /// The text an input method is composing, for the app to show at its caret
  /// until it arrives through onTextInput or the composition ends empty.
  /// Keys pressed meanwhile go to the input method, not onKeyDown.
  virtual void onTextComposition(
      Window* window,
      const TextComposition& composition)
  {}
  /// Where typed text goes, so the emoji picker and input method candidates
  /// open beside it. False leaves them where the platform puts them.
  virtual bool textInputRect(Window* window, TextInputRect& rect)
  {
    return false;
  }
  virtual void onPointerDown(Window* window, const PointerEvent& event) {}
  virtual void onPointerUp(Window* window, const PointerEvent& event) {}
  /// Also sent where the pointer enters the window's content area, a
  /// window that opens under it included, so the scene under a
  /// stationary pointer hovers and shows its cursor at once.
  virtual void onPointerMove(Window* window, const PointerEvent& event) {}
  /// The pointer left the window's content area. Not sent while a button
  /// is held: a drag that wanders out keeps delivering onPointerMove and
  /// the exit arrives after the release, so an app that shows a drag
  /// cursor keeps it for the whole drag. Delivered on macOS, Linux (X11 and
  /// Wayland), Windows and the web; touch platforms never send it.
  virtual void onPointerExit(Window* window) {}
  virtual void onScroll(Window* window, const PointerEvent& event) {}
  /// Trackpad pinch. Currently emitted by the macOS backend.
  virtual void onMagnify(Window* window, const MagnifyEvent& event) {}
  // Native file drags are opt-in, on macOS, Linux and Windows. Coordinates are
  // relative to the window's top left.
  virtual bool acceptsFileDrop(Window* window, float x, float y)
  {
    return false;
  }
  virtual void onFileDrop(Window* window, const FileDropEvent& event) {}
  // A file drag acceptsFileDrop was asked about left the window or dropped.
  virtual void onFileDragEnd(Window* window) {}
  virtual void onResize(Window* window, const ResizeEvent& event) {}

  /// Android's back, while evi::android::setHandlesBack(true).
  virtual void onBack(Window* window) {}

  /// A link that opened the app, at launch (after onCreate) or while it
  /// runs: Android's intent data, or an iOS universal link. The app's
  /// manifest or entitlements say which links come here.
  virtual void onOpenLink(const char* url) {}

  // --- Gamepad events (W3C Standard Gamepad layout) ---
  virtual void onGamepadConnected(Window* window, const GamepadInfo& info) {}
  virtual void onGamepadDisconnected(Window* window, int32_t deviceId) {}
  virtual void onGamepadInput(Window* window, const GamepadInputEvent& event) {}
  virtual void onLifecycle(LifecycleEvent event) {}
  /// The system switched between light and dark mode; see
  /// systemAppearance.
  virtual void onAppearanceChanged() {}

  /// Called when a native menu item with a commandId is activated. The
  /// window is the platform's key window at activation time.
  virtual void onMenu(Window* window, uint32_t commandId) {}

  /// macOS application Quit may be refused to preserve local unsaved work.
  virtual bool onQuitRequested() { return true; }

  /// Finder or Dock reopened the running macOS application. Return true
  /// when handled, otherwise AppKit keeps its default reopen behavior.
  virtual bool onReopen() { return false; }

  // --- Multi-window ---
  /// A window's close affordance was used. Return false to keep it open.
  /// The primary window closing quits the app; secondaries just close.
  virtual bool onWindowClose(Window* window) { return true; }
  /// The window is about to be destroyed; drop any pointers to it. Fires
  /// for every window, including the ones still open at exit, which land
  /// after onDestroy.
  virtual void onWindowDestroyed(Window* window) {}
  virtual void onWindowFocus(Window* window, bool focused) {}
  /// The platform took back a lock that setPointerLock had given.
  virtual void onPointerLockLost(Window* window) {}
  /// Asked on a primary-button press before onPointerDown, in the same
  /// coordinates. Return true to hand the press to the OS as a window
  /// drag; the app then sees no down, move or up for it, and a double
  /// click there zooms the way a title bar does. This is how a window with
  /// an Integrated title bar (WindowDesc::titleBar) gets a draggable
  /// header: say yes over the header's empty parts and no over anything
  /// interactive, since a drag swallows the press. Only consulted where
  /// the platform can start a drag (macOS).
  virtual bool onWindowDragHitTest(Window* window, const PointerEvent& event)
  {
    return false;
  }

  /// Replace the native menu bar. Callable any time, including from
  /// onCreate/onDraw; the platform layer applies it between frames on the
  /// UI thread. Ignored on platforms without native menus.
  void setMenu(std::vector<MenuItem> menu)
  {
    m_menu = std::move(menu);
    m_menuDirty = true;
  }
  const std::vector<MenuItem>& menu() const { return m_menu; }

  /// Platform layer only: returns true once after each setMenu().
  bool consumeMenuDirty()
  {
    bool dirty = m_menuDirty;
    m_menuDirty = false;
    return dirty;
  }

  // --- Accessors ---
  GraphicsContext* graphics() const { return m_gc; }
  Window* primaryWindow() const { return m_primaryWindow; }
  /// Null on platforms without window management (single window only).
  WindowHost* windowHost() const { return m_windowHost; }
  /// Platform layer only.
  void setWindowHost(WindowHost* host) { m_windowHost = host; }

protected:
  GraphicsContext* m_gc = nullptr;
  Window* m_primaryWindow = nullptr;
  WindowHost* m_windowHost = nullptr;

private:
  std::vector<MenuItem> m_menu;
  bool m_menuDirty = false;
};

/// Resource base class. Resources register at construction time and are
/// loaded before App::onCreate() is called.
class Resource
{
public:
  Resource(const char* path) : m_path(path)
  {
    pendingResources().push_back(this);
  }
  Resource(std::string path) : m_path(std::move(path))
  {
    pendingResources().push_back(this);
  }
  virtual ~Resource();

  virtual bool loaded(rive::Span<uint8_t> bytes) = 0;

  const std::string& path() const { return m_path; }

  static std::vector<Resource*>& pendingResources()
  {
    static std::vector<Resource*> s_resources;
    return s_resources;
  }

private:
  std::string m_path;
};

/// Font resource — loads an HBFont from a .ttf/.otf file.
class FontResource : public Resource
{
public:
  FontResource(const char* path) : Resource(path) {}
  FontResource(std::string path) : Resource(std::move(path)) {}

  rive::rcp<rive::Font> font() const { return m_font; }

private:
  rive::rcp<rive::Font> m_font;
  bool loaded(rive::Span<uint8_t> bytes) override;
};

/// Macro to define the app factory function.
#define EVI_APP(APP_CLASS)                                                     \
  std::unique_ptr<evi::App> evi_make_app()                                     \
  {                                                                            \
    return std::make_unique<APP_CLASS>();                                      \
  }

} // namespace evi

/// The app factory — defined by the EVI_APP macro in the user's code.
extern std::unique_ptr<evi::App> evi_make_app();

#endif
