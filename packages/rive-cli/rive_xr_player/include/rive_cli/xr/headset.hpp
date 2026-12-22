/*
 * Copyright 2026 Rive
 */

#ifndef _RIVE_CLI_HEADSET_HPP_
#define _RIVE_CLI_HEADSET_HPP_

namespace evi
{
class GraphicsContext;
struct VulkanContextOptions;
} // namespace evi

namespace rive::cli
{
// Reaches the headset's runtime and adds the Vulkan extensions it needs.
// Takes an ANativeActivity on Android. False when there is no runtime.
bool connectHeadset(void* activity, evi::VulkanContextOptions* options);

// Starts the session, when one was connected, and has every display made
// after this show through it.
void beginHeadset(evi::GraphicsContext* graphics);

// Whether a headset's runtime was reached.
bool hasHeadset();

// Ends the session, once every display showing through it is gone.
void endHeadset();

// The headset's frame around one draw: opened here and closed where this
// goes, however the draw returns. Idle without a session.
class HeadsetFrame
{
public:
  HeadsetFrame();
  ~HeadsetFrame();
  HeadsetFrame(const HeadsetFrame&) = delete;
  HeadsetFrame& operator=(const HeadsetFrame&) = delete;

  // The headset shows no frame now, so nothing should advance or draw.
  bool hidden() const { return m_hidden; }

private:
  bool m_open = false;
  bool m_hidden = false;
};
} // namespace rive::cli

#endif
