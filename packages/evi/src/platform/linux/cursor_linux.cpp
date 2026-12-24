#if defined(EVI_PLATFORM_LINUX)

#include "evi/cursor.hpp"
#include "wayland_linux.hpp"
#include "x11_context.hpp"

#include <X11/cursorfont.h>

#include <cstdlib>

namespace evi
{
namespace
{
unsigned glyphOf(CursorShape shape)
{
  switch (shape)
  {
    case CursorShape::resizeHorizontal:
      return XC_sb_h_double_arrow;
    case CursorShape::resizeVertical:
      return XC_sb_v_double_arrow;
    case CursorShape::notAllowed:
      return XC_X_cursor;
    case CursorShape::text:
      return XC_xterm;
    // These backends use the native hand fallback for both pan states.
    case CursorShape::grab:
    case CursorShape::grabbing:
    case CursorShape::pointer:
      return XC_hand2;
    case CursorShape::arrow:
    case CursorShape::hidden:
      break;
  }
  return XC_left_ptr;
}

// Core X has no hidden cursor, only one with nothing in it.
Cursor blankCursor(const X11Context& x11)
{
  char bits = 0;
  Pixmap blank = XCreateBitmapFromData(x11.display, x11.window, &bits, 1, 1);
  XColor black = {};
  Cursor cursor = XCreatePixmapCursor(
      x11.display,
      blank,
      blank,
      &black,
      &black,
      0,
      0);
  XFreePixmap(x11.display, blank);
  return cursor;
}

// X has no relative mode, so the locked pointer roams a grab that confines
// it to the window and is put back at the centre before it reaches an edge.
struct X11PointerLock
{
  bool locked = false;
  // The recentering request, whose echo is the first event at or past it.
  unsigned long warpSerial = 0;
  int centerX = 0;
  int centerY = 0;
  int lastX = 0;
  int lastY = 0;
  int frozenX = 0;
  int frozenY = 0;
};
X11PointerLock s_lock;

void recenter(const X11Context& x11)
{
  s_lock.warpSerial = NextRequest(x11.display);
  XWarpPointer(
      x11.display,
      0,
      x11.window,
      0,
      0,
      0,
      0,
      s_lock.centerX,
      s_lock.centerY);
  XFlush(x11.display);
}

bool x11SetPointerLock(const X11Context& x11, bool locked)
{
  if (x11.display == nullptr)
  {
    return false;
  }
  if (locked == s_lock.locked)
  {
    return true;
  }
  if (!locked)
  {
    // Back first: X reports an ungrab outside the window as a leave.
    XWarpPointer(
        x11.display,
        0,
        x11.window,
        0,
        0,
        0,
        0,
        s_lock.frozenX,
        s_lock.frozenY);
    XUngrabPointer(x11.display, CurrentTime);
    XFlush(x11.display);
    s_lock = {};
    return true;
  }
  ::Window root, child;
  int rootX, rootY;
  unsigned mask;
  XWindowAttributes attributes;
  if (!XQueryPointer(
          x11.display,
          x11.window,
          &root,
          &child,
          &rootX,
          &rootY,
          &s_lock.frozenX,
          &s_lock.frozenY,
          &mask) ||
      !XGetWindowAttributes(x11.display, x11.window, &attributes))
  {
    return false;
  }
  // The grab's cursor is apart from the window's, which setCursor owns.
  Cursor blank = blankCursor(x11);
  int grabbed = XGrabPointer(
      x11.display,
      x11.window,
      False,
      ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
      GrabModeAsync,
      GrabModeAsync,
      x11.window,
      blank,
      CurrentTime);
  XFreeCursor(x11.display, blank);
  if (grabbed != GrabSuccess)
  {
    return false;
  }
  s_lock.locked = true;
  s_lock.lastX = s_lock.frozenX;
  s_lock.lastY = s_lock.frozenY;
  s_lock.centerX = attributes.width / 2;
  s_lock.centerY = attributes.height / 2;
  recenter(x11);
  return true;
}
} // namespace

void x11LockedPointerPosition(int& x, int& y)
{
  if (s_lock.locked)
  {
    x = s_lock.frozenX;
    y = s_lock.frozenY;
  }
}

bool x11LockedPointerMotion(XMotionEvent& event, int& dx, int& dy)
{
  dx = 0;
  dy = 0;
  if (!s_lock.locked)
  {
    return true;
  }
  bool echo = s_lock.warpSerial != 0 && event.serial >= s_lock.warpSerial;
  if (echo)
  {
    s_lock.warpSerial = 0;
  }
  else
  {
    dx = event.x - s_lock.lastX;
    dy = event.y - s_lock.lastY;
  }
  s_lock.lastX = event.x;
  s_lock.lastY = event.y;
  if (s_lock.warpSerial == 0 &&
      (std::abs(event.x - s_lock.centerX) > s_lock.centerX / 2 ||
       std::abs(event.y - s_lock.centerY) > s_lock.centerY / 2))
  {
    recenter(x11Context());
  }
  x11LockedPointerPosition(event.x, event.y);
  return !echo;
}

bool setPointerLock(bool locked, bool)
{
  return waylandActive() ? waylandSetPointerLock(locked)
                         : x11SetPointerLock(x11Context(), locked);
}

void setCursor(CursorShape shape)
{
  if (waylandActive())
  {
    waylandSetCursor(shape);
    return;
  }
  X11Context& x11 = x11Context();
  if (x11.display == nullptr)
  {
    return;
  }
  // Unlike AppKit, X keeps a window's cursor until told otherwise, so the
  // last shape asked for is what is showing.
  static int s_current = -1;
  static Cursor s_cursors[static_cast<int>(CursorShape::notAllowed) + 1] = {};
  int index = static_cast<int>(shape);
  if (index == s_current)
  {
    return;
  }
  if (s_cursors[index] == 0)
  {
    s_cursors[index] = shape == CursorShape::hidden
                           ? blankCursor(x11)
                           : XCreateFontCursor(x11.display, glyphOf(shape));
  }
  XDefineCursor(x11.display, x11.window, s_cursors[index]);
  XFlush(x11.display);
  s_current = index;
}
} // namespace evi

#endif
