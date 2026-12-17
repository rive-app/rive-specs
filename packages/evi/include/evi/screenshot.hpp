#ifndef _EVI_SCREENSHOT_HPP_
#define _EVI_SCREENSHOT_HPP_

#include <cstdint>

namespace evi
{

class Window;

/// Encodes tightly packed top-left-origin RGBA8 pixels as a PNG file.
bool writePNG(
    const char* path,
    const uint8_t* rgba,
    uint32_t width,
    uint32_t height);

/// Reads back an offscreen window's last rendered frame and writes it as a
/// PNG. Fails on windows without readback, which is every OS-backed one.
bool captureWindowPNG(Window* window, const char* path);

} // namespace evi
#endif
