#ifndef _EVI_VULKAN_FRAME_H_
#define _EVI_VULKAN_FRAME_H_

// Internal header — not part of the evi public API. Shared by the Vulkan
// backend TUs (graphics_context, offscreen, swapchain) which each include
// different rive_vk_bootstrap synchronizer headers and therefore cannot
// share a single big .cpp.

#if defined(EVI_BACKEND_VK)

#include "evi/window.hpp"
#include "rive/renderer/render_context.hpp"
#include <vulkan/vulkan.h>

namespace evi
{

class VulkanFrame : public Frame
{
public:
  VulkanFrame(
      rive::rcp<rive::gpu::RenderTarget> rt,
      VkCommandBuffer cb,
      uint64_t currentFrameNumber,
      uint64_t safeFrameNumber,
      uint32_t w,
      uint32_t h)
      : m_renderTarget(std::move(rt))
      , m_commandBuffer(cb)
      , m_currentFrameNumber(currentFrameNumber)
      , m_safeFrameNumber(safeFrameNumber)
      , m_width(w)
      , m_height(h)
  {}

  rive::gpu::RenderTarget* renderTarget() override
  {
    return m_renderTarget.get();
  }
  uint32_t width() const override { return m_width; }
  uint32_t height() const override { return m_height; }

  VkCommandBuffer commandBuffer() const { return m_commandBuffer; }
  uint64_t currentFrameNumber() const { return m_currentFrameNumber; }
  uint64_t safeFrameNumber() const { return m_safeFrameNumber; }

  OreFrame oreFrame() const override
  {
    return {
        .commandBuffer = m_commandBuffer,
        .currentFrameNumber = m_currentFrameNumber,
        .safeFrameNumber = m_safeFrameNumber};
  }

  void* riveCommandBuffer() override { return m_commandBuffer; }

private:
  rive::rcp<rive::gpu::RenderTarget> m_renderTarget;
  VkCommandBuffer m_commandBuffer;
  uint64_t m_currentFrameNumber;
  uint64_t m_safeFrameNumber;
  uint32_t m_width;
  uint32_t m_height;
};

} // namespace evi

#endif // EVI_BACKEND_VK
#endif
