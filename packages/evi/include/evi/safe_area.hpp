#ifndef _EVI_SAFE_AREA_HPP_
#define _EVI_SAFE_AREA_HPP_

namespace evi
{
// How far in from each edge a phone covers the window, in points: its notch,
// home bar and on-screen keyboard. A change arrives as onResize.
struct SafeArea
{
  float top = 0;
  float left = 0;
  float bottom = 0;
  float right = 0;
  // The on-screen keyboard is what covers the bottom.
  bool keyboard = false;
};

// All zero on platforms without one.
SafeArea safeArea();
} // namespace evi

#endif
