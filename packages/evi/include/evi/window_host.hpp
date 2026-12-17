#ifndef _EVI_WINDOW_HOST_HPP_
#define _EVI_WINDOW_HOST_HPP_

#include "evi/window.hpp"

namespace evi
{
struct WindowCapabilities
{
  bool multiWindow = false;
};

// Owns secondary OS windows and reports what the platform can do. Platforms
// without one leave App::windowHost() null, which reads as no capabilities;
// createWindow returns null where unsupported or on failure. Secondary
// windows are host-owned: the app holds bare pointers and hears
// onWindowDestroyed before one dies.
class WindowHost
{
public:
  virtual ~WindowHost() {}
  virtual WindowCapabilities capabilities() const = 0;
  virtual Window* createWindow(const WindowDesc& desc) = 0;
  // Deferred until the end of the current tick so a window never dies
  // under its own event.
  virtual void closeWindow(Window* window) = 0;

  // Resolve a captured drag point to the frontmost app window's content.
  // Coordinates are logical content points, top-left origin, on input and
  // output. Null means outside our content (including an occluding app).
  // Hosts without cross-window support keep the event in its source window.
  virtual Window* dragTarget(Window* source, float& x, float& y)
  {
    return source;
  }
  virtual void activateWindow(Window* window) {}

  /// The icon the desktop shows for the process, replacing App::iconPng
  /// while it runs: the Dock and Cmd-Tab on macOS, the taskbar and window
  /// switcher on Windows and Linux. Tightly packed RGBA with straight
  /// alpha, top row first; the host copies it. Ignored on platforms that
  /// take no runtime icon yet.
  virtual void setProcessIcon(
      const uint8_t* rgba,
      uint32_t width,
      uint32_t height)
  {}
};
} // namespace evi

#endif
