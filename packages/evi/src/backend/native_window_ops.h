#pragma once

#include <cstdint>

namespace evi
{

/// Window management only the platform layer can reach. The GL backend
/// holds the surface, not the X11 or Android handles behind it.
class NativeWindowOps
{
public:
  virtual ~NativeWindowOps() {}
  virtual void setTitle(const char* title) = 0;
  // Asked per frame, since a Wayland window can move between scales.
  virtual float dpiScale() const { return 1.f; }
  // Content area in logical points, clamped to the screen. Platforms that
  // cannot resize themselves leave it unimplemented.
  virtual void setSize(uint32_t width, uint32_t height) {}
  // The surface's size in pixels, where only the platform knows it. A
  // Wayland surface has none until a buffer is attached.
  virtual bool surfaceSize(uint32_t* width, uint32_t* height) const
  {
    return false;
  }
  // The platform times frames itself, so presenting must not wait.
  virtual bool pacesFrames() const { return false; }
};

} // namespace evi
