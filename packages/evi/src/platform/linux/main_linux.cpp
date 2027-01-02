#if defined(EVI_PLATFORM_LINUX) && !defined(TESTING)

// evi headers FIRST — X11 pollutes the namespace with #defines for None,
// True, False, Button1-5, etc. that collide with evi::KeyCode::None etc.
#include "evi/app.hpp"
#include "evi/backend.hpp"
#include "evi/window_host.hpp"
#include "../../backend/gl/graphics_context_gl.h"
#if defined(EVI_BACKEND_VK)
#include "../../backend/vulkan/graphics_context_vulkan.h"
#include "rive_vk_bootstrap/vulkan_instance.hpp"
#endif
#include "../held_keys.hpp"
#include "../icon_resample.hpp"
#include "../main_thread_tasks.hpp"

#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#ifdef RIVE_DESKTOP_GL
#include "glad_custom.h"
#else
#include <GLES3/gl3.h>
#endif

// Undef X11 macros that collide with evi enum names, then include X11.
// We refer to the original values through these typedefs/aliases in a
// local namespace below.
#include <X11/XKBlib.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xresource.h>
#include <X11/Xutil.h>
#if defined(EVI_BACKEND_VK)
// The Vulkan core headers arrive through the bootstrap includes above, so
// the Xlib surface types come from their own header rather than the
// platform macro.
#include <vulkan/vulkan_xlib.h>
#endif
#include <X11/keysym.h>

// X11 defines a pile of short preprocessor names that collide with evi
// enum members. Undef them after X11 is included — anywhere that needs
// the X11 macro semantics reads the literal values directly (e.g. 0L for
// what used to be `None`, Button1 = 1, etc.).
#ifdef None
#undef None
#endif
#ifdef True
#undef True
#endif
#ifdef False
#undef False
#endif
#ifdef Success
#undef Success
#endif
#ifdef Status
#undef Status
#endif
#ifdef Button1
static constexpr unsigned kX11Button1 = Button1;
static constexpr unsigned kX11Button2 = Button2;
static constexpr unsigned kX11Button3 = Button3;
static constexpr unsigned kX11Button4 = Button4;
static constexpr unsigned kX11Button5 = Button5;
// X11 reports the horizontal wheel as the two buttons past the vertical pair.
static constexpr unsigned kX11Button6 = Button5 + 1;
static constexpr unsigned kX11Button7 = Button5 + 2;
#undef Button1
#undef Button2
#undef Button3
#undef Button4
#undef Button5
#endif

#include "gamepad_linux.h"
#include "icon_linux.hpp"
#include "linux_egl.hpp"
#include "linux_keys.hpp"
#include "wake_linux.hpp"
#include "wayland_linux.hpp"
#include "x11_context.hpp"

extern bool loadResourcesSync(evi::App* app);

// Logical points, matching the default the other platforms open at.
static constexpr uint32_t kDefaultWindowWidth = 640;
static constexpr uint32_t kDefaultWindowHeight = 480;

// --------------------------------------------------------------------------
// Globals for X11 WndProc-style event forwarding.
// --------------------------------------------------------------------------
static evi::App* s_app = nullptr;
static evi::Window* s_window = nullptr;

static evi::ModifierKeys translateModifiers(unsigned state)
{
  evi::ModifierKeys m = evi::ModifierKeys::None;
  if (state & ShiftMask)
    m = m | evi::ModifierKeys::Shift;
  if (state & ControlMask)
    m = m | evi::ModifierKeys::Control;
  if (state & Mod1Mask)
    m = m | evi::ModifierKeys::Alt;
  if (state & Mod4Mask)
    m = m | evi::ModifierKeys::Super;
  return m;
}

static evi::PointerButton translateButton(unsigned button)
{
  if (button == kX11Button1)
    return evi::PointerButton::Left;
  if (button == kX11Button2)
    return evi::PointerButton::Middle;
  if (button == kX11Button3)
    return evi::PointerButton::Right;
  return evi::PointerButton::None;
}

// X11 reports the wheel as button presses, not as an axis.
static bool wheelDelta(unsigned button, float& x, float& y)
{
  if (button == kX11Button4)
    y = 1.f;
  else if (button == kX11Button5)
    y = -1.f;
  else if (button == kX11Button6)
    x = 1.f;
  else if (button == kX11Button7)
    x = -1.f;
  else
    return false;
  return true;
}

// --------------------------------------------------------------------------
// HiDPI. X11 has no per-window scale, so the window is sized in pixels from
// the same Xft.dpi every toolkit reads.
// --------------------------------------------------------------------------
static float queryDpiScale(Display* display)
{
  if (const char* override = getenv("EVI_SCALE"))
  {
    float scale = (float)atof(override);
    if (scale > 0.f)
      return scale;
  }
  char* resourceString = XResourceManagerString(display);
  if (resourceString == nullptr)
    return 1.f;
  XrmDatabase db = XrmGetStringDatabase(resourceString);
  if (db == nullptr)
    return 1.f;
  float scale = 1.f;
  char* type = nullptr;
  XrmValue value;
  if (XrmGetResource(db, "Xft.dpi", "Xft.Dpi", &type, &value) &&
      value.addr != nullptr)
  {
    float dpi = (float)atof(value.addr);
    if (dpi > 0.f)
      scale = dpi / 96.f;
  }
  XrmDestroyDatabase(db);
  return scale;
}

class X11WindowOps : public evi::NativeWindowOps
{
public:
  X11WindowOps(Display* display, ::Window window, float scale)
      : m_display(display)
      , m_window(window)
      , m_scale(scale)
  {}

  float dpiScale() const override { return m_scale; }

  void setTitle(const char* title) override
  {
    if (title == nullptr)
      return;
    // Modern window managers read the UTF-8 _NET_WM_NAME and older ones
    // the Latin-1 WM_NAME.
    size_t length = strlen(title);
    XChangeProperty(
        m_display,
        m_window,
        XInternAtom(m_display, "_NET_WM_NAME", 0),
        XInternAtom(m_display, "UTF8_STRING", 0),
        8,
        PropModeReplace,
        reinterpret_cast<const unsigned char*>(title),
        (int)length);
    XStoreName(m_display, m_window, title);
    XFlush(m_display);
  }

  void setSize(uint32_t width, uint32_t height) override
  {
    if (width == 0 || height == 0)
    {
      return;
    }
    // Points, and X11 sizes in pixels, so scale up -- then clamp to the
    // screen, which is all a window manager would let us have anyway.
    int screen = DefaultScreen(m_display);
    unsigned int pixelWidth = (unsigned int)(width * m_scale);
    unsigned int pixelHeight = (unsigned int)(height * m_scale);
    unsigned int maxWidth = (unsigned int)DisplayWidth(m_display, screen);
    unsigned int maxHeight = (unsigned int)DisplayHeight(m_display, screen);
    XResizeWindow(
        m_display,
        m_window,
        pixelWidth < maxWidth ? pixelWidth : maxWidth,
        pixelHeight < maxHeight ? pixelHeight : maxHeight);
    XFlush(m_display);
  }

private:
  Display* m_display;
  ::Window m_window;
  float m_scale;
};

// One primary window and no secondaries; what it hosts is the icon the
// taskbar and window switcher show for it.
class X11WindowHost : public evi::WindowHost
{
public:
  X11WindowHost(Display* display, ::Window window)
      : m_display(display)
      , m_window(window)
  {}

  evi::WindowCapabilities capabilities() const override { return {}; }
  evi::Window* createWindow(const evi::WindowDesc&) override { return nullptr; }
  void closeWindow(evi::Window*) override {}

  void activateWindow(evi::Window*) override
  {
    XEvent event = {};
    event.xclient.type = ClientMessage;
    event.xclient.window = m_window;
    event.xclient.message_type = XInternAtom(
        m_display,
        "_NET_ACTIVE_WINDOW",
        0);
    event.xclient.format = 32;
    // From an application rather than a pager.
    event.xclient.data.l[0] = 1;
    event.xclient.data.l[1] = (long)std::exchange(
        evi::x11Context().dropTime,
        0);
    XSendEvent(
        m_display,
        DefaultRootWindow(m_display),
        0,
        SubstructureRedirectMask | SubstructureNotifyMask,
        &event);
    XFlush(m_display);
  }

  void setProcessIcon(const uint8_t* rgba, uint32_t width, uint32_t height)
      override
  {
    if (rgba == nullptr || width == 0 || height == 0)
    {
      return;
    }
    // _NET_WM_ICON is a CARDINAL array of width, height and ARGB pixels,
    // one size after another; format 32 travels as long.
    std::vector<unsigned long> data;
    for (uint32_t size : evi::kIconSizes)
    {
      std::vector<uint8_t> pixels = evi::resampleIcon(
          rgba,
          width,
          height,
          size);
      data.push_back(size);
      data.push_back(size);
      for (size_t i = 0; i < pixels.size(); i += 4)
      {
        data.push_back(
            ((unsigned long)pixels[i + 3] << 24) |
            ((unsigned long)pixels[i] << 16) |
            ((unsigned long)pixels[i + 1] << 8) | pixels[i + 2]);
      }
    }
    XChangeProperty(
        m_display,
        m_window,
        XInternAtom(m_display, "_NET_WM_ICON", 0),
        XA_CARDINAL,
        32,
        PropModeReplace,
        reinterpret_cast<const unsigned char*>(data.data()),
        (int)data.size());
    XFlush(m_display);
  }

private:
  Display* m_display;
  ::Window m_window;
};

// --------------------------------------------------------------------------
// Argument parsing — partition argv into evi args and app args.
// --------------------------------------------------------------------------
#include "../evi_args.hpp"
using evi::EviArgs;
using evi::parseEviArgs;

// --------------------------------------------------------------------------
// EGL setup for headless rendering (surfaceless context via Mesa EGL).
// --------------------------------------------------------------------------
struct EGLState
{
  EGLDisplay display = EGL_NO_DISPLAY;
  EGLSurface surface = EGL_NO_SURFACE;
  EGLContext context = EGL_NO_CONTEXT;
  EGLConfig config = nullptr;
};

static bool initEGLHeadless(EGLState& egl)
{
  // Try several platforms in order:
  //   1. EGL_PLATFORM_DEVICE_EXT — GPU device without any display server
  //      (the only path that works over SSH / in containers / in CI).
  //   2. eglGetDisplay(EGL_DEFAULT_DISPLAY) — fallback when X/Wayland
  //      is available to the process.
  auto eglGetPlatformDisplayEXT = (PFNEGLGETPLATFORMDISPLAYEXTPROC)
      eglGetProcAddress("eglGetPlatformDisplayEXT");
  auto eglQueryDevicesEXT_ptr = (PFNEGLQUERYDEVICESEXTPROC)eglGetProcAddress(
      "eglQueryDevicesEXT");

  if (eglGetPlatformDisplayEXT && eglQueryDevicesEXT_ptr)
  {
    EGLDeviceEXT devices[16];
    EGLint deviceCount = 0;
    if (eglQueryDevicesEXT_ptr(16, devices, &deviceCount) && deviceCount > 0)
    {
      egl.display = eglGetPlatformDisplayEXT(
          EGL_PLATFORM_DEVICE_EXT,
          devices[0],
          nullptr);
      if (egl.display != EGL_NO_DISPLAY &&
          eglInitialize(egl.display, nullptr, nullptr))
      {
        fprintf(
            stderr,
            "[egl] using EGL_PLATFORM_DEVICE_EXT (%d device%s)\n",
            deviceCount,
            deviceCount == 1 ? "" : "s");
        goto platform_ok;
      }
      egl.display = EGL_NO_DISPLAY;
    }
  }

  egl.display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (egl.display == EGL_NO_DISPLAY)
  {
    fprintf(stderr, "eglGetDisplay failed\n");
    return false;
  }
  if (!eglInitialize(egl.display, nullptr, nullptr))
  {
    fprintf(stderr, "eglInitialize failed (no display server)\n");
    return false;
  }

platform_ok:

  eglBindAPI(EGL_OPENGL_ES_API);

  const EGLint configAttribs[] = {
      EGL_SURFACE_TYPE,
      EGL_PBUFFER_BIT,
      EGL_RED_SIZE,
      8,
      EGL_GREEN_SIZE,
      8,
      EGL_BLUE_SIZE,
      8,
      EGL_ALPHA_SIZE,
      8,
      EGL_DEPTH_SIZE,
      24,
      EGL_STENCIL_SIZE,
      8,
      EGL_RENDERABLE_TYPE,
      EGL_OPENGL_ES3_BIT,
      EGL_NONE,
  };
  EGLint numConfigs = 0;
  if (!eglChooseConfig(
          egl.display,
          configAttribs,
          &egl.config,
          1,
          &numConfigs) ||
      numConfigs == 0)
  {
    fprintf(stderr, "eglChooseConfig failed\n");
    return false;
  }

  // Try a surfaceless context first (Mesa EGL_KHR_surfaceless_context).
  // Fall back to a 1x1 pbuffer if unavailable.
  const EGLint contextAttribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  egl.context = eglCreateContext(
      egl.display,
      egl.config,
      EGL_NO_CONTEXT,
      contextAttribs);
  if (egl.context == EGL_NO_CONTEXT)
  {
    fprintf(stderr, "eglCreateContext failed\n");
    return false;
  }

  if (!eglMakeCurrent(egl.display, EGL_NO_SURFACE, EGL_NO_SURFACE, egl.context))
  {
    // Surfaceless context not supported — create a 1x1 pbuffer.
    const EGLint pbufferAttribs[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    egl.surface = eglCreatePbufferSurface(
        egl.display,
        egl.config,
        pbufferAttribs);
    if (egl.surface == EGL_NO_SURFACE)
    {
      fprintf(
          stderr,
          "Surfaceless + pbuffer both failed; EGL cannot current "
          "a context on this system\n");
      return false;
    }
    if (!eglMakeCurrent(egl.display, egl.surface, egl.surface, egl.context))
    {
      fprintf(stderr, "eglMakeCurrent (pbuffer) failed\n");
      return false;
    }
  }
#ifdef RIVE_DESKTOP_GL
  if (!gladLoadCustomLoader(reinterpret_cast<GLADloadfunc>(eglGetProcAddress)))
  {
    fprintf(stderr, "gladLoadCustomLoader failed\n");
    return false;
  }
#endif
  return true;
}

// --------------------------------------------------------------------------
// Windowed: X11 + EGL.
// --------------------------------------------------------------------------
static int runX11(
    EviArgs& eviArgs,
    evi::App* app,
    std::unique_ptr<evi::GraphicsContext> vulkanGC)
{
  XSetLocaleModifiers("");
  Display* display = XOpenDisplay(nullptr);
  if (!display)
  {
    fprintf(stderr, "XOpenDisplay failed\n");
    return 1;
  }
  int screen = DefaultScreen(display);
  ::Window root = RootWindow(display, screen);

  // Autorepeat otherwise arrives as a release/press pair, which reads as
  // the key having been let go.
  XkbSetDetectableAutoRepeat(display, 1 /* True */, nullptr);

  const float dpiScale = queryDpiScale(display);
  // A fullscreen window opens at the screen's size so the manager's
  // fullscreen state changes nothing, and a scene never sees a resize
  // between its first frame and the one that fills the screen.
  uint32_t windowWidth = (uint32_t)(kDefaultWindowWidth * dpiScale);
  uint32_t windowHeight = (uint32_t)(kDefaultWindowHeight * dpiScale);
  if (app->wantsFullscreen())
  {
    windowWidth = (uint32_t)DisplayWidth(display, screen);
    windowHeight = (uint32_t)DisplayHeight(display, screen);
  }
  else if (eviArgs.viewportGiven)
  {
    windowWidth = eviArgs.headlessWidth;
    windowHeight = eviArgs.headlessHeight;
  }

  const bool vulkan = vulkanGC != nullptr;
  EGLState egl;
  // Vulkan presents through its own surface, so the window takes the
  // screen's visual; GL needs the one its EGL config names.
  Visual* visual = DefaultVisual(display, screen);
  int depth = DefaultDepth(display, screen);
  XVisualInfo* visualInfo = nullptr;
  evi::EGLChoice choice;
  if (!vulkan)
  {
    egl.display = eglGetDisplay(display);
    if (egl.display == EGL_NO_DISPLAY ||
        !eglInitialize(egl.display, nullptr, nullptr))
    {
      fprintf(stderr, "eglInitialize failed on the X11 display\n");
      return 1;
    }
    if (!evi::chooseEGLConfig(egl.display, choice))
    {
      fprintf(stderr, "eglChooseConfig found no window config\n");
      return 1;
    }
    egl.config = choice.config;

    // The window's visual has to be the one the EGL config names, or
    // eglCreateWindowSurface rejects it as a bad match.
    EGLint nativeVisualId = 0;
    eglGetConfigAttrib(
        egl.display,
        egl.config,
        EGL_NATIVE_VISUAL_ID,
        &nativeVisualId);
    XVisualInfo visualTemplate = {};
    visualTemplate.visualid = (VisualID)nativeVisualId;
    int visualCount = 0;
    visualInfo = XGetVisualInfo(
        display,
        VisualIDMask,
        &visualTemplate,
        &visualCount);
    if (visualInfo == nullptr || visualCount == 0)
    {
      fprintf(
          stderr,
          "no X visual matches the EGL config (id %d)\n",
          nativeVisualId);
      return 1;
    }

    visual = visualInfo->visual;
    depth = visualInfo->depth;
  }
  XSetWindowAttributes swa = {};
  swa.colormap = XCreateColormap(display, root, visual, AllocNone);
  swa.background_pixel = 0;
  swa.border_pixel = 0;
  swa.event_mask = ExposureMask | KeyPressMask | KeyReleaseMask |
                   ButtonPressMask | ButtonReleaseMask | PointerMotionMask |
                   EnterWindowMask | LeaveWindowMask | StructureNotifyMask |
                   FocusChangeMask | PropertyChangeMask;
  ::Window xwin = XCreateWindow(
      display,
      root,
      0,
      0,
      windowWidth,
      windowHeight,
      0,
      depth,
      InputOutput,
      visual,
      CWColormap | CWBackPixel | CWBorderPixel | CWEventMask,
      &swa);
  if (visualInfo != nullptr)
  {
    XFree(visualInfo);
  }

  X11WindowOps windowOps(display, xwin, dpiScale);
  windowOps.setTitle(app->windowTitle());
  // Desktops key their taskbar grouping and icon lookup off WM_CLASS.
  XClassHint classHint = {};
  classHint.res_name = const_cast<char*>("evi");
  classHint.res_class = const_cast<char*>("Evi");
  XSetClassHint(display, xwin, &classHint);

  Atom wmDelete = XInternAtom(display, "WM_DELETE_WINDOW", 0 /* False */);
  XSetWMProtocols(display, xwin, &wmDelete, 1);
  if (app->wantsFullscreen())
  {
    // Set before the map so the window manager never shows it framed.
    Atom fullscreen = XInternAtom(
        display,
        "_NET_WM_STATE_FULLSCREEN",
        0 /* False */);
    XChangeProperty(
        display,
        xwin,
        XInternAtom(display, "_NET_WM_STATE", 0 /* False */),
        XA_ATOM,
        32,
        PropModeReplace,
        reinterpret_cast<unsigned char*>(&fullscreen),
        1);
  }
  XMapWindow(display, xwin);
  std::unique_ptr<evi::GraphicsContext> gc = std::move(vulkanGC);
  std::unique_ptr<evi::Window> window;
  evi::x11Context() = {display, xwin};
  if (vulkan)
  {
#if defined(EVI_BACKEND_VK)
    auto* vkGC = static_cast<evi::VulkanGraphicsContext*>(gc.get());
    auto* instance = vkGC->vulkanInstance();
    auto createSurface = instance->loadInstanceFunc<PFN_vkCreateXlibSurfaceKHR>(
        "vkCreateXlibSurfaceKHR");
    VkXlibSurfaceCreateInfoKHR info = {
        VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR,
        nullptr,
        0,
        display,
        xwin,
    };
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    if (createSurface == nullptr ||
        createSurface(instance->vkInstance(), &info, nullptr, &surface) !=
            VK_SUCCESS)
    {
      surface = VK_NULL_HANDLE;
    }
    window = vkGC->createWindowWithSurface(
        surface,
        windowWidth,
        windowHeight,
        &windowOps);
    // Vulkan nobody asked for by name gives way to GL on a window of its own.
    if (!window && eviArgs.backend != evi::Backend::Vulkan)
    {
      gc.reset();
      evi::x11Context() = {};
      XDestroyWindow(display, xwin);
      XCloseDisplay(display);
      return evi::kRunAgainWithGL;
    }
#endif
  }
  else
  {
    egl.surface = eglCreateWindowSurface(
        egl.display,
        egl.config,
        xwin,
        nullptr);
    if (egl.surface == EGL_NO_SURFACE)
    {
      fprintf(stderr, "eglCreateWindowSurface failed (0x%x)\n", eglGetError());
      return 1;
    }
    egl.context = evi::createEGLContext(egl.display, choice);
    if (egl.context == EGL_NO_CONTEXT)
    {
      fprintf(stderr, "eglCreateContext failed (0x%x)\n", eglGetError());
      return 1;
    }
    if (!eglMakeCurrent(egl.display, egl.surface, egl.surface, egl.context))
    {
      fprintf(stderr, "eglMakeCurrent failed (0x%x)\n", eglGetError());
      return 1;
    }
#ifdef RIVE_DESKTOP_GL
    if (!gladLoadCustomLoader(
            reinterpret_cast<GLADloadfunc>(eglGetProcAddress)))
    {
      fprintf(stderr, "gladLoadCustomLoader failed\n");
      return 1;
    }
#endif

    gc = evi::GraphicsContext::make(evi::Backend::GL);
    if (!gc)
    {
      fprintf(stderr, "Failed to create GL graphics context.\n");
      return 1;
    }

    auto* glGC = static_cast<evi::GLGraphicsContext*>(gc.get());
    window = glGC->createWindowWithEGL(
        egl.display,
        egl.surface,
        egl.context,
        reinterpret_cast<void*>(xwin),
        windowWidth,
        windowHeight,
        &windowOps);
  }
  if (!window)
  {
    fprintf(stderr, "Failed to create the window.\n");
    return 1;
  }

  // Composed text, so a dead key or a compose sequence yields the
  // character it produced rather than the keys that spelled it.
  XIM xim = XOpenIM(display, nullptr, nullptr, nullptr);
  XIC xic = nullptr;
  if (xim != nullptr)
  {
    xic = XCreateIC(
        xim,
        XNInputStyle,
        XIMPreeditNothing | XIMStatusNothing,
        XNClientWindow,
        xwin,
        nullptr);
  }

  if (!loadResourcesSync(app))
  {
    fprintf(stderr, "Failed to load resources.\n");
    return 1;
  }

  X11WindowHost windowHost(display, xwin);
  app->setWindowHost(&windowHost);
  evi::applyLaunchIcon(*app, windowHost);

  s_app = app;
  s_window = window.get();
  app->onCreate(gc.get(), window.get());

  evi::x11AcceptFileDrops();

  timespec lastTime;
  clock_gettime(CLOCK_MONOTONIC, &lastTime);
  bool running = true;
  uint32_t framesDrawn = 0;
  evi::HeldKeys heldKeys;
  std::vector<char> text(64);
  evi::installMainThreadWaker();
  // The app wanted no frame last tick, so wait for something to change.
  bool idle = false;
  // Without a compositor an uncovered window shows garbage until redrawn,
  // whatever the app thinks.
  bool exposed = false;
  while (running)
  {
    if (idle && XPending(display) == 0)
    {
      evi::sleepUntilReadable(ConnectionNumber(display), app->idleTimeout());
    }
    while (XPending(display) > 0)
    {
      XEvent ev;
      XNextEvent(display, &ev);
      // A filtered event was swallowed by the input method as part of
      // a compose sequence.
      if (xic != nullptr && XFilterEvent(&ev, xwin))
      {
        continue;
      }
      if (evi::x11ClipboardHandleEvent(ev) ||
          evi::x11FileDropHandleEvent(ev, *s_app, s_window))
      {
        continue;
      }
      switch (ev.type)
      {
        case ClientMessage:
          if ((Atom)ev.xclient.data.l[0] == wmDelete &&
              s_app->onWindowClose(s_window))
            running = false;
          break;
        case KeyPress:
        {
          KeySym ks = 0;
          int textLength = 0;
          if (xic != nullptr)
          {
            // The Status macro is undefined above, so spell
            // out its int.
            int status = 0;
            textLength = Xutf8LookupString(
                xic,
                &ev.xkey,
                text.data(),
                (int)text.size() - 1,
                &ks,
                &status);
            // An input method can commit more than fits and
            // reports the size it needs.
            if (status == XBufferOverflow)
            {
              text.resize(textLength + 1);
              textLength = Xutf8LookupString(
                  xic,
                  &ev.xkey,
                  text.data(),
                  (int)text.size() - 1,
                  &ks,
                  &status);
            }
            if (status == XLookupNone)
              break;
          }
          else
          {
            textLength = XLookupString(
                &ev.xkey,
                text.data(),
                (int)text.size() - 1,
                &ks,
                nullptr);
          }
          evi::KeyCode key = evi::translateKeysym((uint32_t)ks);
          evi::KeyboardEvent ke{
              .key = key,
              .modifiers = translateModifiers(ev.xkey.state),
              .isRepeat = !heldKeys.press(ev.xkey.keycode, key)};
          s_app->onKeyDown(s_window, ke);
          // Control chords are shortcuts, not typing, and the
          // control characters they produce are not text.
          if (textLength > 0 && !(ev.xkey.state & ControlMask) &&
              (unsigned char)text[0] >= 0x20 && text[0] != 0x7f)
          {
            text[textLength] = '\0';
            s_app->onTextInput(s_window, text.data());
          }
          break;
        }
        case KeyRelease:
        {
          std::optional<evi::KeyCode> key = heldKeys.release(ev.xkey.keycode);
          if (key)
          {
            evi::KeyboardEvent ke{
                .key = *key,
                .modifiers = translateModifiers(ev.xkey.state)};
            s_app->onKeyUp(s_window, ke);
          }
          break;
        }
        case ButtonPress:
        {
          float scrollX = 0, scrollY = 0;
          if (wheelDelta(ev.xbutton.button, scrollX, scrollY))
          {
            evi::PointerEvent pe{
                .x = ev.xbutton.x / dpiScale,
                .y = ev.xbutton.y / dpiScale,
                .scrollX = scrollX,
                .scrollY = scrollY,
                .modifiers = translateModifiers(ev.xbutton.state)};
            s_app->onScroll(s_window, pe);
            break;
          }
          evi::x11LockedPointerPosition(ev.xbutton.x, ev.xbutton.y);
          evi::PointerEvent pe{
              .x = ev.xbutton.x / dpiScale,
              .y = ev.xbutton.y / dpiScale,
              .button = translateButton(ev.xbutton.button),
              .modifiers = translateModifiers(ev.xbutton.state)};
          s_app->onPointerDown(s_window, pe);
          break;
        }
        case ButtonRelease:
        {
          float scrollX = 0, scrollY = 0;
          if (wheelDelta(ev.xbutton.button, scrollX, scrollY))
            break;
          evi::x11LockedPointerPosition(ev.xbutton.x, ev.xbutton.y);
          evi::PointerEvent pe{
              .x = ev.xbutton.x / dpiScale,
              .y = ev.xbutton.y / dpiScale,
              .button = translateButton(ev.xbutton.button),
              .modifiers = translateModifiers(ev.xbutton.state)};
          s_app->onPointerUp(s_window, pe);
          break;
        }
        case MotionNotify:
        {
          int dx, dy;
          if (!evi::x11LockedPointerMotion(ev.xmotion, dx, dy))
          {
            break;
          }
          evi::PointerEvent pe{
              .x = ev.xmotion.x / dpiScale,
              .y = ev.xmotion.y / dpiScale,
              .modifiers = translateModifiers(ev.xmotion.state),
              .movementX = dx / dpiScale,
              .movementY = dy / dpiScale};
          s_app->onPointerMove(s_window, pe);
          break;
        }
        case EnterNotify:
        {
          // A crossing is a move to where the pointer is; a grab
          // reports one without the pointer going anywhere.
          if (ev.xcrossing.mode != NotifyNormal)
          {
            break;
          }
          evi::PointerEvent pe{
              .x = ev.xcrossing.x / dpiScale,
              .y = ev.xcrossing.y / dpiScale,
              .modifiers = translateModifiers(ev.xcrossing.state)};
          s_app->onPointerMove(s_window, pe);
          break;
        }
        case LeaveNotify:
        {
          // A button press starts an implicit grab that reports a
          // NotifyGrab leave without the pointer going anywhere,
          // and a crossing mid-drag is one the grab keeps
          // delivering moves for; neither counts. The release
          // ends the grab, and when the pointer is outside by
          // then X reports that as a NotifyUngrab leave: the
          // exit the drag deferred.
          const unsigned held = Button1Mask | Button2Mask | Button3Mask;
          bool crossed = ev.xcrossing.mode == NotifyNormal &&
                         (ev.xcrossing.state & held) == 0;
          bool ungrabbedOutside = ev.xcrossing.mode == NotifyUngrab;
          if (crossed || ungrabbedOutside)
          {
            s_app->onPointerExit(s_window);
          }
          break;
        }
        case Expose:
          exposed = true;
          break;
        case ConfigureNotify:
        {
          evi::ResizeEvent re{
              .width = static_cast<uint32_t>(ev.xconfigure.width),
              .height = static_cast<uint32_t>(ev.xconfigure.height),
              .dpiScale = dpiScale};
          s_app->onResize(s_window, re);
          break;
        }
        case FocusIn:
          if (xic != nullptr)
            XSetICFocus(xic);
          s_app->onWindowFocus(s_window, true);
          break;
        case FocusOut:
          if (xic != nullptr)
            XUnsetICFocus(xic);
          // Releases while unfocused never arrive.
          heldKeys.releaseAll(s_app, s_window);
          // Older than what the user does elsewhere from here on.
          evi::x11Context().dropTime = 0;
          s_app->onWindowFocus(s_window, false);
          break;
        default:
          break;
      }
    }
    if (!running)
      break;

    evi::pollGamepads(s_app, s_window);
    evi::runMainThreadTasks();

    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    double elapsed = (now.tv_sec - lastTime.tv_sec) +
                     (now.tv_nsec - lastTime.tv_nsec) / 1e9;
    lastTime = now;

    idle = false;
    if (app->appDrivesFrames())
    {
      app->onDraw(window.get(), nullptr, elapsed);
    }
    else if (!exposed && !app->needsFrame(window.get()))
    {
      idle = true;
    }
    else if (auto* frame = window->beginFrame())
    {
      exposed = false;
      app->onDraw(window.get(), frame, elapsed);
      window->endFrame(frame);
    }
    if (eviArgs.frames != 0 && ++framesDrawn >= eviArgs.frames)
      break;

    // A tick that came straight back waited on no display, so sleep
    // rather than spin. The socket is no wait target, swaps keep it busy.
    timespec tickEnd;
    clock_gettime(CLOCK_MONOTONIC, &tickEnd);
    double tickSeconds = (tickEnd.tv_sec - now.tv_sec) +
                         (tickEnd.tv_nsec - now.tv_nsec) / 1e9;
    if (!idle && tickSeconds < 0.001)
    {
      timespec pause = {0, 4000000};
      nanosleep(&pause, nullptr);
    }
  }

  app->onDestroy();
  app->setWindowHost(nullptr);
  s_app = nullptr;
  s_window = nullptr;
  app->onWindowDestroyed(window.get());
  // The Vulkan window owns a surface on this X11 window and display.
  window.reset();
  evi::x11Context() = {};

  if (xic != nullptr)
    XDestroyIC(xic);
  if (xim != nullptr)
    XCloseIM(xim);
  if (!vulkan)
  {
    eglMakeCurrent(egl.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(egl.display, egl.surface);
    eglDestroyContext(egl.display, egl.context);
    eglTerminate(egl.display);
  }
  XDestroyWindow(display, xwin);
  XCloseDisplay(display);
  return 0;
}

// --------------------------------------------------------------------------
// main
// --------------------------------------------------------------------------
int main(int argc, const char* argv[])
{
  EviArgs eviArgs = parseEviArgs(argc, argv);
  // Input methods and compose tables want the character locale, and
  // only that, so number parsing stays in the C locale.
  setlocale(LC_CTYPE, "");

  auto app = evi_make_app();
  if (!app->onArgs(rive::Span<const char*>(
          eviArgs.appArgs.data(),
          eviArgs.appArgs.size())))
  {
    return 1;
  }
  evi::applyHeadlessRequest(eviArgs, *app);
  evi::applyPreferredBackend(eviArgs, *app);

  if (eviArgs.backend != evi::Backend::Default &&
      eviArgs.backend != evi::Backend::GL &&
      eviArgs.backend != evi::Backend::Vulkan)
  {
    fprintf(
        stderr,
        "Linux supports the GL and Vulkan backends (got '%s').\n",
        evi::backendName(eviArgs.backend));
    return 1;
  }
  // Vulkan where a GPU has it, unless a backend was named.
  std::unique_ptr<evi::GraphicsContext> vulkanGC;
#if defined(EVI_BACKEND_VK)
  if (eviArgs.backend != evi::Backend::GL)
  {
    // A window needs a device that can present to its surface.
    evi::VulkanContextOptions opts;
    opts.wantPresentation = !eviArgs.headless;
    vulkanGC = eviArgs.backend == evi::Backend::Vulkan
                   ? evi::VulkanGraphicsContext::Make(opts)
                   : evi::VulkanGraphicsContext::MakeOnGPU(opts);
  }
#endif
  if (!vulkanGC && eviArgs.backend == evi::Backend::Vulkan)
  {
    fprintf(stderr, "Failed to create Vulkan graphics context.\n");
    return 1;
  }

  if (eviArgs.headless)
  {
    // Vulkan headless: no EGL needed, VulkanHeadlessFrameSynchronizer
    // owns the VkImage + readback buffer.
    if (vulkanGC != nullptr)
    {
      auto gc = std::move(vulkanGC);
      if (!loadResourcesSync(app.get()))
      {
        fprintf(stderr, "Failed to load resources.\n");
        return 1;
      }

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
      app->onDraw(window.get(), nullptr, 0.0);
      app->onDestroy();
      return 0;
    }

    // ---- GL headless: EGL surfaceless (or pbuffer fallback), FBO.
    EGLState egl;
    if (!initEGLHeadless(egl))
      return 1;

    auto gc = evi::GraphicsContext::make(evi::Backend::GL);
    if (!gc)
    {
      fprintf(stderr, "Failed to create GL graphics context.\n");
      return 1;
    }

    if (!loadResourcesSync(app.get()))
    {
      fprintf(stderr, "Failed to load resources.\n");
      return 1;
    }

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
    app->onDraw(window.get(), nullptr, 0.0);
    app->onDestroy();
    return 0;
  }

  // Wayland when there is a compositor to talk to, X11 otherwise. EVI_X11
  // forces X11 on a Wayland desktop.
  auto run = [&](std::unique_ptr<evi::GraphicsContext> vulkan) {
    if (getenv("EVI_X11") == nullptr)
    {
      int result = evi::runWayland(eviArgs, app.get(), vulkan);
      if (result != -1)
      {
        return result;
      }
    }
    return runX11(eviArgs, app.get(), std::move(vulkan));
  };
  int result = run(std::move(vulkanGC));
  return result == evi::kRunAgainWithGL ? run(nullptr) : result;
}

#endif // EVI_PLATFORM_LINUX && !TESTING
