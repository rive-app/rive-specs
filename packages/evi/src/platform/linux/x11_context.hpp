#ifndef _EVI_X11_CONTEXT_HPP_
#define _EVI_X11_CONTEXT_HPP_

#include <X11/Xlib.h>

// X.h defines this as a query constant, which mangles evi::CursorShape for
// anything including both.
#undef CursorShape

namespace evi
{
// The connection and window the platform loop owns. Null before the window
// exists and throughout a headless run.
struct X11Context
{
  Display* display = nullptr;
  ::Window window = 0;
};
X11Context& x11Context();

// Selection traffic the platform loop forwards. True when the event was
// clipboard business and needs no further handling.
bool x11ClipboardHandleEvent(XEvent& event);

// Puts a locked pointer's event back where the pointer froze. No-op while
// the pointer is free.
void x11LockedPointerPosition(int& x, int& y);
// The same for a move, with how far it went in pixels. False for the echo
// of our own recentering, which is no move at all.
bool x11LockedPointerMotion(XMotionEvent& event, int& dx, int& dy);
} // namespace evi

#endif
