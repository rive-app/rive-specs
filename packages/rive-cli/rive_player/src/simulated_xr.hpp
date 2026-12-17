/*
 * Copyright 2026 Rive
 */

// The geometry of the player's simulated headset that a real one has no use
// for: its window's layout and the mouse standing in for a controller.

#ifndef _RIVE_CLI_SIMULATED_XR_HPP_
#define _RIVE_CLI_SIMULATED_XR_HPP_

#include "rive/xr/xr_panel.hpp"

#include <algorithm>
#include <cmath>

namespace rive::cli
{
using Pose = cmd::XRPose;
using PanelSight = cmd::XRPanelSight;
using cmd::fitPanel;

// The pose that looks out of a view through a point of its image, 0 to 1
// from the top left: what a pointer over the image aims along.
inline Pose sightThrough(const XRViewState& view, float x, float y)
{
  const float left = tanf(view.fovLeft);
  const float up = tanf(view.fovUp);
  const float across = left + x * (tanf(view.fovRight) - left);
  const float rise = up - y * (up - tanf(view.fovDown));
  // Turned about Y to face the point, then tipped about X up to it.
  const float turn = -atanf(across) * 0.5f;
  const float tip = atan2f(rise, sqrtf(1 + across * across)) * 0.5f;
  const Pose turned = {{0, 0, 0}, {0, sinf(turn), 0, cosf(turn)}};
  const Pose tipped = {{0, 0, 0}, {sinf(tip), 0, 0, cosf(tip)}};
  return Pose::of(view.position, view.orientation)
      .compose(turned.compose(tipped));
}

// Where the simulator shows one of `count` views in a window: squares side
// by side, each as large as fits.
struct EyeCell
{
  float x;
  float y;
  float size;
};

inline EyeCell eyeCell(
    float width,
    float height,
    uint32_t count,
    uint32_t index)
{
  const float cell = width / (float)count;
  const float size = std::min(cell, height);
  return {
      cell * (float)index + (cell - size) * 0.5f,
      (height - size) * 0.5f,
      size};
}

// Turns a point of the window, in pixels, into the point of the panel's
// image shown there. False where no view shows the panel.
inline bool windowToPanel(
    const XRPanelState& panel,
    const XRViewState* views,
    uint32_t count,
    float width,
    float height,
    float point[2])
{
  for (uint32_t i = 0; i < count; i++)
  {
    const EyeCell cell = eyeCell(width, height, count, i);
    const float x = (point[0] - cell.x) / cell.size;
    const float y = (point[1] - cell.y) / cell.size;
    float on[2];
    if (x >= 0 && x <= 1 && y >= 0 && y <= 1 &&
        PanelSight(panel, views[i]).toPanel(x, y, on))
    {
      point[0] = on[0] * width;
      point[1] = on[1] * height;
      return true;
    }
  }
  return false;
}
} // namespace rive::cli

#endif
