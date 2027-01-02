#if defined(EVI_PLATFORM_LINUX) && !defined(TESTING)

// Before X11, whose macros collide with evi's enums.
#include "file_drop_linux.hpp"

#include "x11_context.hpp"

#include <X11/Xatom.h>

#include <algorithm>
#include <utility>

namespace evi
{
namespace
{
constexpr long kXdndVersion = 5;

struct Atoms
{
  Atom aware;
  Atom enter;
  Atom position;
  Atom status;
  Atom leave;
  Atom drop;
  Atom finished;
  Atom selection;
  Atom typeList;
  Atom copy;
  Atom uriList;
};

const Atoms& atoms(Display* display)
{
  static const Atoms s_atoms = {
      XInternAtom(display, "XdndAware", False),
      XInternAtom(display, "XdndEnter", False),
      XInternAtom(display, "XdndPosition", False),
      XInternAtom(display, "XdndStatus", False),
      XInternAtom(display, "XdndLeave", False),
      XInternAtom(display, "XdndDrop", False),
      XInternAtom(display, "XdndFinished", False),
      XInternAtom(display, "XdndSelection", False),
      XInternAtom(display, "XdndTypeList", False),
      XInternAtom(display, "XdndActionCopy", False),
      XInternAtom(display, kUriListMime, False),
  };
  return s_atoms;
}

struct Drag
{
  // None while nothing with files is over the window.
  ::Window source = None;
  bool accepted = false;
  float x = 0;
  float y = 0;
};
Drag s_drag;

int ignoreError(Display*, XErrorEvent*) { return 0; }

// The source may be gone at any time, and Xlib ends the process over a
// request to a window that is.
class IgnoresErrors
{
public:
  explicit IgnoresErrors(Display* display) : m_display(display)
  {
    XSync(display, False);
    m_before = XSetErrorHandler(ignoreError);
  }
  ~IgnoresErrors()
  {
    XSync(m_display, False);
    XSetErrorHandler(m_before);
  }

private:
  Display* m_display;
  XErrorHandler m_before;
};

void answer(::Window source, Atom type, long flags, long l2, long l4)
{
  const X11Context& x11 = x11Context();
  IgnoresErrors ignores(x11.display);
  XEvent event = {};
  event.xclient.type = ClientMessage;
  event.xclient.display = x11.display;
  event.xclient.window = source;
  event.xclient.message_type = type;
  event.xclient.format = 32;
  event.xclient.data.l[0] = (long)x11.window;
  event.xclient.data.l[1] = flags;
  event.xclient.data.l[2] = l2;
  event.xclient.data.l[4] = l4;
  XSendEvent(x11.display, source, False, NoEventMask, &event);
}

bool bringsFiles(const XClientMessageEvent& enter)
{
  Display* display = x11Context().display;
  const Atom files = atoms(display).uriList;
  // Past three types the rest are only on the source.
  if ((enter.data.l[1] & 1) == 0)
  {
    return std::find(enter.data.l + 2, enter.data.l + 5, (long)files) !=
           enter.data.l + 5;
  }
  IgnoresErrors ignores(display);
  Atom type = None;
  int format = 0;
  unsigned long count = 0, after = 0;
  unsigned char* data = nullptr;
  XGetWindowProperty(
      display,
      (::Window)enter.data.l[0],
      atoms(display).typeList,
      0,
      1024,
      False,
      XA_ATOM,
      &type,
      &format,
      &count,
      &after,
      &data);
  bool found = false;
  if (data != nullptr)
  {
    const Atom* types = reinterpret_cast<const Atom*>(data);
    found = type == XA_ATOM && format == 32 &&
            std::find(types, types + count, files) != types + count;
    XFree(data);
  }
  return found;
}
} // namespace

void x11AcceptFileDrops()
{
  const X11Context& x11 = x11Context();
  XChangeProperty(
      x11.display,
      x11.window,
      atoms(x11.display).aware,
      XA_ATOM,
      32,
      PropModeReplace,
      reinterpret_cast<const unsigned char*>(&kXdndVersion),
      1);
}

bool x11FileDropHandleEvent(XEvent& event, App& app, Window* window)
{
  X11Context& x11 = x11Context();
  if (event.type != ClientMessage || x11.display == nullptr)
  {
    return false;
  }
  const Atoms& a = atoms(x11.display);
  const XClientMessageEvent& message = event.xclient;
  const ::Window source = (::Window)message.data.l[0];
  if (message.message_type == a.enter)
  {
    // A source that died never said it left.
    if (s_drag.source != None)
    {
      app.onFileDragEnd(window);
    }
    s_drag = {};
    s_drag.source = bringsFiles(message) ? source : None;
  }
  else if (message.message_type == a.position)
  {
    if (source == s_drag.source)
    {
      int x = 0, y = 0;
      ::Window child;
      XTranslateCoordinates(
          x11.display,
          DefaultRootWindow(x11.display),
          x11.window,
          (int)((message.data.l[2] >> 16) & 0xFFFF),
          (int)(message.data.l[2] & 0xFFFF),
          &x,
          &y,
          &child);
      s_drag.x = x / window->dpiScale();
      s_drag.y = y / window->dpiScale();
      s_drag.accepted = app.acceptsFileDrop(window, s_drag.x, s_drag.y);
    }
    const bool accepts = source == s_drag.source && s_drag.accepted;
    // The second flag asks to hear of every move.
    answer(source, a.status, accepts ? 3 : 2, 0, accepts ? (long)a.copy : 0);
  }
  else if (message.message_type == a.leave)
  {
    if (source == s_drag.source)
    {
      s_drag = {};
      app.onFileDragEnd(window);
    }
  }
  else if (message.message_type == a.drop)
  {
    const Drag drag = std::exchange(s_drag, {});
    const bool ours = source == drag.source;
    std::string list;
    const bool came = ours && drag.accepted &&
                      x11ReadSelection(
                          a.selection,
                          a.uriList,
                          (Time)message.data.l[2],
                          list);
    answer(source, a.finished, came ? 1 : 0, came ? (long)a.copy : 0, 0);
    if (ours)
    {
      x11.dropTime = (Time)message.data.l[2];
      dropFiles(app, window, came ? list : std::string(), drag.x, drag.y);
    }
  }
  else
  {
    return false;
  }
  return true;
}
} // namespace evi

#endif
