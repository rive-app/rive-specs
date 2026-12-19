#ifndef _EVI_WAYLAND_LINUX_HPP_
#define _EVI_WAYLAND_LINUX_HPP_

// X.h defines this as a query constant, which mangles evi::CursorShape
// wherever X11 headers came first.
#undef CursorShape
#include "evi/cursor.hpp"

#include <memory>
#include <string>

namespace evi
{
class App;
class GraphicsContext;
struct EviArgs;

// What a run returns where Vulkan nobody asked for by name could not present
// to the window, for the caller to run again with GL.
constexpr int kRunAgainWithGL = -2;

// Runs the windowed app on the Wayland display, with `vulkan` where it is
// set and GL where it is not. Returns -1 when there is no Wayland display,
// leaving `vulkan` for the caller to fall back to X11 with.
int runWayland(
    EviArgs& args,
    App* app,
    std::unique_ptr<GraphicsContext>& vulkan);

// True while runWayland owns a window, so the cursor and clipboard route
// here instead of to X11.
bool waylandActive();
void waylandSetCursor(CursorShape shape);
bool waylandSetPointerLock(bool locked);
std::string waylandClipboardText();
void waylandSetClipboardText(const std::string& text);
} // namespace evi

#endif
