/*
 * Copyright 2026 Rive
 */

#include "rive_cli/xr/headset.hpp"

#include "rive_cli/player/deferred_display.hpp"
#include "rive/xr/openxr_session.hpp"

// clang-format off: the Vulkan types have to come before what names them.
#include <vulkan/vulkan.h>
#include "backend/vulkan/graphics_context_vulkan.h"
// clang-format on

#ifdef __ANDROID__
#include <android/native_activity.h>
#endif

namespace rive::cli
{
bool connectHeadset(void* activity, evi::VulkanContextOptions* options)
{
  OpenXRVulkanNeeds needs;
  if (!OpenXRSession::connect(activity, &needs))
  {
    return false;
  }
  options->instanceExtensions = needs.instanceExtensions;
  options->deviceExtensions = needs.deviceExtensions;
  options->fragmentDensityMap = needs.fragmentDensityMap;
  return true;
}

void beginHeadset(evi::GraphicsContext* graphics)
{
  OpenXRSession* session = OpenXRSession::get();
  if (session == nullptr)
  {
    return;
  }
  auto* vulkan = static_cast<evi::VulkanGraphicsContext*>(graphics);
  OpenXRGraphics ours;
  ours.instance = vulkan->vulkanInstance();
  ours.device = vulkan->vulkanDevice();
  ours.renderContext = vulkan->renderContext();
  ours.ore = static_cast<ore::Context*>(vulkan->oreContextPtr());
  ours.finishFrames = [vulkan] { vulkan->finishFrames(); };
  ours.present = DeferredDisplay::setXRPresenter;
  session->begin(ours);
  // No raster ordering on a headset's GPU, and crisper than multisampling.
  graphics->setRenderMode(evi::RenderMode::Inkbleed);
}

bool hasHeadset() { return OpenXRSession::get() != nullptr; }

void endHeadset()
{
  if (OpenXRSession* session = OpenXRSession::get())
  {
    session->end();
  }
}

HeadsetFrame::HeadsetFrame()
{
  OpenXRSession* session = OpenXRSession::get();
  if (session == nullptr)
  {
    return;
  }
  m_open = session->beginFrame();
  m_hidden = !(m_open && session->shouldRender());
}

HeadsetFrame::~HeadsetFrame()
{
  // The runtime wants a waited frame closed whether or not it drew.
  if (m_open)
  {
    OpenXRSession::get()->endFrame();
  }
}
} // namespace rive::cli

#ifdef __ANDROID__
// Called by the app's entry point before it makes its graphics context.
extern "C" bool evi_android_xr_vulkan(
    ANativeActivity* activity,
    evi::VulkanContextOptions* options)
{
  return rive::cli::connectHeadset(activity, options);
}
#endif
