#ifndef _RIVE_CLI_CURSOR_CONTROL_HPP_
#define _RIVE_CLI_CURSOR_CONTROL_HPP_

#include "evi/cursor.hpp"

#include <functional>
#include <map>
#include <string>

namespace evi
{
class Window;
}

namespace rive::cli
{

// The names a scene writes into its cursor property, one per evi shape.
// Matching ignores case and any '-' or '_', so "resize-horizontal" and
// "RESIZE_HORIZONTAL" both read as resizeHorizontal. An empty name is the
// arrow. False for anything else; the caller decides what a name it does
// not know falls back to (the arrow, everywhere this is used).
bool parseCursorName(const std::string& name, evi::CursorShape& outShape);
// The canonical spelling, the one the docs and the sample use.
const char* cursorName(evi::CursorShape shape);
// Every canonical name, comma separated, for messages and docs.
std::string cursorNames();
constexpr size_t kCursorShapeCount = 6;

// Decides which scene's cursor request the OS pointer shows. Scenes request
// per window; the request applied is the one for the window the pointer is
// in, and the arrow returns whenever that stops being knowable: the pointer
// leaves, the window loses focus or is destroyed, the scene goes away. The
// sink is the platform call (evi::setCursor in the apps); tests hand in a
// recorder. Every entry point expects the platform's UI thread, the thread
// evi delivers input on.
class CursorController
{
public:
  using Sink = std::function<void(evi::CursorShape)>;
  explicit CursorController(Sink sink);

  // The scene in `window` wants `shape`. Remembered per window and shown
  // at once when the pointer is in that window; otherwise shown when the
  // pointer next moves in it.
  void request(evi::Window* window, evi::CursorShape shape);

  // The pointer moved (or pressed) in `window`, which makes it the window
  // whose request shows. Re-applies the request each time: some platforms
  // (AppKit) reset the cursor behind the app's back when the pointer
  // crosses their own chrome, and a set on every move is how they expect
  // an app to hold its shape. A window with no request touches nothing:
  // the sink is never called until some scene asks for a cursor, and a
  // project that has not opted in leaves the OS cursor alone.
  void pointerMoved(evi::Window* window);

  // The pointer left `window`: back to the arrow, and no window's request
  // shows until the pointer moves in one again. The request itself
  // survives, so re-entry restores it if the scene still holds it.
  void pointerExited(evi::Window* window);

  // Losing focus drops the shown cursor to the arrow the same way; another
  // app's window now owns the pointer. Gaining it changes nothing until the
  // pointer moves.
  void windowFocus(evi::Window* window, bool focused);

  // Forgets the window's request; the arrow if its request was showing.
  void windowDestroyed(evi::Window* window);

  // What the sink was last asked to show.
  evi::CursorShape shown() const { return m_shown; }
  // The window whose request the pointer is showing, or null.
  evi::Window* pointerWindow() const { return m_pointerWindow; }

private:
  void show(evi::CursorShape shape, bool force);
  evi::CursorShape requestFor(evi::Window* window) const;

  Sink m_sink;
  std::map<evi::Window*, evi::CursorShape> m_requests;
  evi::Window* m_pointerWindow = nullptr;
  evi::CursorShape m_shown = evi::CursorShape::arrow;
};

} // namespace rive::cli
#endif
