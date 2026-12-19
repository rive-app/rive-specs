#if defined(EVI_BACKEND_VK)

#include "graphics_context_vulkan.h"
#include "vulkan_frame.h"
#include "rive_vk_bootstrap/vulkan_device.hpp"
#include "rive_vk_bootstrap/vulkan_headless_frame_synchronizer.hpp"
#include "rive_vk_bootstrap/vulkan_instance.hpp"
#include "rive/renderer/vulkan/render_context_vulkan_impl.hpp"
#include "rive/renderer/vulkan/render_target_vulkan.hpp"

#include <cstring>
#include <deque>
#include <utility>
#include <vector>

namespace evi
{

// --------------------------------------------------------------------------
// Offscreen Vulkan window — VulkanHeadlessFrameSynchronizer owns the
// VkImage + CB ring + readback staging. Works on Linux and Android.
// --------------------------------------------------------------------------
class OffscreenVulkanWindow : public Window
{
public:
  OffscreenVulkanWindow(
      VulkanGraphicsContext* gc,
      const OffscreenWindowDesc& desc)
      : m_gc(gc)
      , m_width(desc.width)
      , m_height(desc.height)
      , m_readback(desc.readback)
  {
    auto* impl = gc->renderContext()
                     ->static_impl_cast<rive::gpu::RenderContextVulkanImpl>();
    rive::rcp<rive::gpu::VulkanContext> vkCtx = rive::ref_rcp(
        impl->vulkanContext());

    VkFormat imageFormat = VK_FORMAT_R8G8B8A8_UNORM;
    VkImageUsageFlags usageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                   VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                   VK_IMAGE_USAGE_TRANSFER_DST_BIT;

    m_frameSync = rive_vkb::VulkanHeadlessFrameSynchronizer::Create(
        *gc->vulkanInstance(),
        *gc->vulkanDevice(),
        std::move(vkCtx),
        rive_vkb::VulkanHeadlessFrameSynchronizer::Options{
            .width = m_width,
            .height = m_height,
            .imageFormat = imageFormat,
            .imageUsageFlags = usageFlags,
            .initialFrameNumber = 0,
        });

    m_renderTarget = impl->makeRenderTarget(
        m_width,
        m_height,
        imageFormat,
        usageFlags);
  }

  ~OffscreenVulkanWindow() override
  {
    m_frameSync.reset();
    m_renderTarget.reset();
  }

  bool isOffscreen() const override { return true; }
  TargetFormat targetFormat() const override { return {true, false}; }
  uint32_t width() const override { return m_width; }
  uint32_t height() const override { return m_height; }

  Frame* beginFrame() override
  {
    // A frame its caller abandoned never reached endFrame.
    if (m_currentFrame != nullptr)
    {
      m_gc->endFrameNumber();
      m_currentFrame.reset();
    }
    if (m_frameSync->beginFrame() != VK_SUCCESS)
      return nullptr;
    m_renderTarget->setTargetImageView(
        m_frameSync->vkImageView(),
        m_frameSync->vkImage(),
        m_frameSync->lastAccess());
    // The frames the synchronizer reports finished, on the context's clock.
    while (!m_inFlight.empty() &&
           m_inFlight.front().first <= m_frameSync->safeFrameNumber())
    {
      m_gc->markFramesDone(m_inFlight.front().second);
      m_inFlight.pop_front();
    }
    const uint64_t frameNumber = m_gc->beginFrameNumber();
    if (!m_readback)
    {
      m_inFlight.push_back({m_frameSync->currentFrameNumber(), frameNumber});
    }
    m_currentFrame = std::make_unique<VulkanFrame>(
        m_renderTarget,
        static_cast<VkCommandBuffer>(m_frameSync->currentCommandBuffer()),
        frameNumber,
        m_gc->safeFrameNumber(),
        m_width,
        m_height);
    return m_currentFrame.get();
  }

  void endFrame(Frame* frame) override
  {
    auto* vf = static_cast<VulkanFrame*>(frame);
    m_gc->renderContext()->flush({
        .renderTarget = vf->renderTarget(),
        .externalCommandBuffer = vf->commandBuffer(),
        .currentFrameNumber = vf->currentFrameNumber(),
        .safeFrameNumber = vf->safeFrameNumber(),
    });
    if (!m_readback)
    {
      endFrameUndrawn(frame);
      return;
    }
    auto lastAccess = m_renderTarget->targetLastAccess();
    // A frame nobody read still holds the synchronizer's one copy.
    if (m_readbackPending)
      m_frameSync->finishPixelRead();
    m_frameSync->queueImageCopy(&lastAccess);
    m_frameSync->endFrame(lastAccess);
    m_gc->endFrameNumber();
    // Nothing reports this synchronizer's progress to the context's clock,
    // so the frame is done before another window draws.
    m_gc->finishFrames();
    m_currentFrame.reset();
    m_readbackPending = true;
  }

  bool canEndFrameUndrawn() const override { return !m_readback; }

  // Nobody reads this window, so the frame is not waited for.
  void endFrameUndrawn(Frame*) override
  {
    m_frameSync->endFrame(m_renderTarget->targetLastAccess());
    m_gc->endFrameNumber();
    m_currentFrame.reset();
  }

  bool readPixels(uint8_t* dst, size_t dstSize) override
  {
    if (!m_readback || dstSize < requiredReadbackBytes())
      return false;
    // The synchronizer hands a frame's copy out once, and a frame may be
    // read more than once.
    if (m_readbackPending)
    {
      std::vector<uint8_t> tmp;
      if (m_frameSync->getPixelsFromLastImageCopy(&tmp) != VK_SUCCESS ||
          tmp.size() != requiredReadbackBytes())
        return false;
      // Synchronizer returns bottom-up (GL convention); flip to top-down.
      m_pixels.resize(tmp.size());
      size_t rowBytes = m_width * 4;
      for (uint32_t y = 0; y < m_height; ++y)
      {
        memcpy(
            m_pixels.data() + y * rowBytes,
            tmp.data() + (m_height - 1 - y) * rowBytes,
            rowBytes);
      }
      m_readbackPending = false;
    }
    if (m_pixels.empty())
      return false;
    memcpy(dst, m_pixels.data(), m_pixels.size());
    return true;
  }

  size_t requiredReadbackBytes() const override
  {
    return m_width * m_height * 4;
  }

private:
  VulkanGraphicsContext* m_gc;
  std::unique_ptr<rive_vkb::VulkanHeadlessFrameSynchronizer> m_frameSync;
  rive::rcp<rive::gpu::RenderTargetVulkanImpl> m_renderTarget;
  std::unique_ptr<VulkanFrame> m_currentFrame;
  uint32_t m_width;
  uint32_t m_height;
  bool m_readback;
  // Frames not yet off the GPU: the synchronizer's number, then the
  // context's.
  std::deque<std::pair<uint64_t, uint64_t>> m_inFlight;
  bool m_readbackPending = false;
  std::vector<uint8_t> m_pixels;
};

std::unique_ptr<Window> VulkanGraphicsContext::createOffscreenWindow(
    const OffscreenWindowDesc& desc)
{
  if (!m_renderContext)
    return nullptr;
  return std::make_unique<OffscreenVulkanWindow>(this, desc);
}

} // namespace evi

#endif // EVI_BACKEND_VK
