#ifndef _RIVE_CLI_PLAYER_SCENE_OVERLAY_HPP_
#define _RIVE_CLI_PLAYER_SCENE_OVERLAY_HPP_

#include "rive/math/aabb.hpp"

namespace rive
{
class Factory;
class Renderer;
} // namespace rive

namespace rive::cli
{
// Host UI in a strip along the bottom of the window, below the scene.
class SceneOverlay
{
public:
  virtual ~SceneOverlay() = default;

  // In points.
  virtual float height() const = 0;

  // box is the strip in points and renderer is in pixels. Resources must
  // come from factory, which changes when the display is rebuilt.
  virtual void draw(
      rive::Renderer& renderer,
      rive::Factory* factory,
      const rive::AABB& box,
      float scale,
      double elapsed) = 0;

  // Drops everything made by the last factory before it goes away.
  virtual void releaseResources() = 0;
};
} // namespace rive::cli

#endif
