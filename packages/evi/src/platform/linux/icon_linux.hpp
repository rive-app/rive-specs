#ifndef _EVI_ICON_LINUX_HPP_
#define _EVI_ICON_LINUX_HPP_

#include <cstddef>
#include <cstdint>

namespace evi
{
class App;
class WindowHost;

// The sizes a desktop with no preference of its own gets, smallest first.
constexpr uint32_t kIconSizes[] = {16, 32, 48, 64, 128, 256};
// A desktop asking for more than this gets nothing at that size: past it
// the icon only upscales, and the pixels for one set of sizes stay bounded.
constexpr uint32_t kMaxIconSize = 1024;
constexpr size_t kMaxIconBytes = 64u << 20;

// Hands App::iconPng to the host, so the window opens under the app's own
// icon rather than the desktop's placeholder.
void applyLaunchIcon(App& app, WindowHost& host);
} // namespace evi

#endif
