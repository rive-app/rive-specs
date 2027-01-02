#ifndef _EVI_X11_CONTEXT_HPP_
#define _EVI_X11_CONTEXT_HPP_

#include <X11/Xlib.h>

#include <string>

// X.h defines this as a query constant, which mangles evi::CursorShape for
// anything including both.
#undef CursorShape

namespace evi
{
class App;
class Window;

// The connection and window the platform loop owns. Null before the window
// exists and throughout a headless run.
struct X11Context
{
  Display* display = nullptr;
  ::Window window = 0;
  // Of the last drop, which lets the window manager bring the window forward.
  Time dropTime = 0;
};
X11Context& x11Context();

// Selection traffic the platform loop forwards. True when the event was
// clipboard business and needs no further handling.
bool x11ClipboardHandleEvent(XEvent& event);

// Waits for the selection's owner to hand it over as `target`.
// False when it does not all come in time.
bool x11ReadSelection(Atom selection, Atom target, Time time, std::string& out);

void x11AcceptFileDrops();
// True when the event was about a drag from another program.
bool x11FileDropHandleEvent(XEvent& event, App& app, Window* window);

// Puts a locked pointer's event back where the pointer froze. No-op while
// the pointer is free.
void x11LockedPointerPosition(int& x, int& y);
// The same for a move, with how far it went in pixels. False for the echo
// of our own recentering, which is no move at all.
bool x11LockedPointerMotion(XMotionEvent& event, int& dx, int& dy);
} // namespace evi

#endif
