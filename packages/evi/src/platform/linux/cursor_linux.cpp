#if defined(EVI_PLATFORM_LINUX)

#include "evi/cursor.hpp"
#include "wayland_linux.hpp"
#include "x11_context.hpp"

#include <X11/cursorfont.h>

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
} // namespace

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
