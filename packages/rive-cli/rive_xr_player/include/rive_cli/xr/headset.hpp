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
} // namespace rive::cli

#endif
