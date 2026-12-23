#if defined(EVI_BACKEND_VK) &&                                                 \
    (defined(__ANDROID__) || defined(EVI_PLATFORM_LINUX) ||                    \
     defined(EVI_PLATFORM_EXTERNAL))

#include "graphics_context_vulkan.h"
#include "vulkan_frame.h"
#include "rive_vk_bootstrap/vulkan_device.hpp"
#include "rive_vk_bootstrap/vulkan_instance.hpp"
#include "rive_vk_bootstrap/vulkan_swapchain.hpp"
#include "rive/renderer/vulkan/render_context_vulkan_impl.hpp"
#include "rive/renderer/vulkan/render_target_vulkan.hpp"
#include <atomic>
#include <deque>
#include <vector>

namespace evi
{

static void destroySurface(VulkanGraphicsContext* gc, VkSurfaceKHR surface)
{
  auto* instance = gc->vulkanInstance();
  auto destroy = instance->loadInstanceFunc<PFN_vkDestroySurfaceKHR>(
      "vkDestroySurfaceKHR");
  if (destroy != nullptr)
  {
    destroy(instance->vkInstance(), surface, nullptr);
  }
}

class SwapchainVulkanWindow : public Window
{
public:
  SwapchainVulkanWindow(
      VulkanGraphicsContext* gc,
      VkSurfaceKHR surface,
      std::unique_ptr<rive_vkb::VulkanSwapchain> swapchain,
      NativeWindowOps* ops)
      : m_gc(gc)
      , m_surface(surface)
      , m_ops(ops)
  {
    adopt(std::move(swapchain));
  }

  ~SwapchainVulkanWindow() override
  {
    m_swapchain.reset();
    m_renderTarget.reset();
    destroySurface(m_gc, m_surface);
  }

  // Recording asks from another thread while a rebuild swaps the chain.
  TargetFormat targetFormat() const override
  {
    VkFormat format = m_imageFormat.load();
    return {
        format == VK_FORMAT_R8G8B8A8_UNORM ||
            format == VK_FORMAT_B8G8R8A8_UNORM,
        format == VK_FORMAT_B8G8R8A8_UNORM};
  }
  uint32_t width() const override { return m_width; }
  uint32_t height() const override { return m_height; }
  float dpiScale() const override
  {
    return m_ops != nullptr ? m_ops->dpiScale() : 1.f;
  }
  void setTitle(const char* title) override
  {
    if (m_ops != nullptr)
    {
      m_ops->setTitle(title);
    }
  }
  void setSize(uint32_t width, uint32_t height) override
  {
    if (m_ops != nullptr)
    {
      m_ops->setSize(width, height);
    }
  }

  Frame* beginFrame() override
  {
    // A frame its caller abandoned never reached endFrame.
    if (m_currentFrame != nullptr)
    {
      m_gc->endFrameNumber();
      m_currentFrame.reset();
    }
    // No swapchain after a failed rebuild: try again, and stay paused
    // while the surface cannot be presented to.
    if ((m_swapchain == nullptr || surfaceResized()) && !rebuild())
    {
      return nullptr;
    }
    if (m_swapchain->beginFrame() != VK_SUCCESS)
    {
      // The surface changed under the swapchain, a resize usually.
      if (!rebuild() || m_swapchain->beginFrame() != VK_SUCCESS)
      {
        return nullptr;
      }
    }
    m_renderTarget->setTargetImageView(
        m_swapchain->currentVkImageView(),
        m_swapchain->currentVkImage(),
        m_swapchain->currentLastAccess());
    // The frames the swapchain reports finished, on the context's clock.
    while (!m_inFlight.empty() &&
           m_inFlight.front().swapchainNumber <= m_swapchain->safeFrameNumber())
    {
      m_gc->markFramesDone(m_inFlight.front().contextNumber);
      m_inFlight.pop_front();
    }
    m_lastFrameNumber = m_swapchain->currentFrameNumber();
    const uint64_t frameNumber = m_gc->beginFrameNumber();
    m_inFlight.push_back({m_lastFrameNumber, frameNumber});
    m_currentFrame = std::make_unique<VulkanFrame>(
        m_renderTarget,
        static_cast<VkCommandBuffer>(m_swapchain->currentCommandBuffer()),
        frameNumber,
        m_gc->safeFrameNumber(),
        m_width,
        m_height);
    return m_currentFrame.get();
  }

  void endFrame(Frame* frame) override
  {
    if (frame == nullptr || m_swapchain == nullptr)
    {
      return;
    }
    auto* vf = static_cast<VulkanFrame*>(frame);
    m_gc->renderContext()->flush({
        .renderTarget = vf->renderTarget(),
        .externalCommandBuffer = vf->commandBuffer(),
        .currentFrameNumber = vf->currentFrameNumber(),
        .safeFrameNumber = vf->safeFrameNumber(),
    });
    auto lastAccess = m_renderTarget->targetLastAccess();
    m_swapchain->endFrame(lastAccess);
    m_gc->endFrameNumber();
    m_currentFrame.reset();
  }

private:
  void adopt(std::unique_ptr<rive_vkb::VulkanSwapchain> swapchain)
  {
    m_swapchain = std::move(swapchain);
    m_width = m_swapchain->width();
    m_height = m_swapchain->height();
    m_imageFormat = m_swapchain->imageFormat();
    auto* impl = m_gc->renderContext()
                     ->static_impl_cast<rive::gpu::RenderContextVulkanImpl>();
    m_renderTarget = impl->makeRenderTarget(
        m_width,
        m_height,
        m_swapchain->imageFormat(),
        m_swapchain->imageUsageFlags());
  }

  // Android scales a stale swapchain to a rotated surface instead of
  // reporting it out of date.
  bool surfaceResized() const
  {
#if defined(__ANDROID__)
    VkSurfaceCapabilitiesKHR caps;
    return m_gc->vulkanDevice()->getSurfaceCapabilities(m_surface, &caps) ==
               VK_SUCCESS &&
           (caps.currentExtent.width != m_width ||
            caps.currentExtent.height != m_height);
#else
    // Wayland reports no size, and so no change of one.
    uint32_t width, height;
    return m_ops != nullptr && m_ops->surfaceSize(&width, &height) &&
           (width != m_width || height != m_height);
#endif
  }

  bool rebuild()
  {
    m_gc->finishFrames();
    m_inFlight.clear();
    m_swapchain.reset();
    m_renderTarget.reset();
    auto swapchain = m_gc->makeSwapchain(
        m_surface,
        m_lastFrameNumber + 1,
        m_ops);
    if (swapchain == nullptr)
    {
      return false;
    }
    adopt(std::move(swapchain));
    return true;
  }

  VulkanGraphicsContext* m_gc;
  VkSurfaceKHR m_surface;
  NativeWindowOps* m_ops;
  std::unique_ptr<rive_vkb::VulkanSwapchain> m_swapchain;
  rive::rcp<rive::gpu::RenderTargetVulkanImpl> m_renderTarget;
  std::unique_ptr<VulkanFrame> m_currentFrame;
  // The swapchain's own number of its last frame, for the next swapchain.
  uint64_t m_lastFrameNumber = 0;
  struct InFlight
  {
    uint64_t swapchainNumber;
    uint64_t contextNumber;
  };
  std::deque<InFlight> m_inFlight;
  std::atomic<uint32_t> m_width{0};
  std::atomic<uint32_t> m_height{0};
  std::atomic<VkFormat> m_imageFormat{VK_FORMAT_UNDEFINED};
};

std::unique_ptr<rive_vkb::VulkanSwapchain> VulkanGraphicsContext::makeSwapchain(
    VkSurfaceKHR surface,
    uint64_t initialFrameNumber,
    const NativeWindowOps* ops)
{
  auto* impl = m_renderContext
                   ->static_impl_cast<rive::gpu::RenderContextVulkanImpl>();
  rive::rcp<rive::gpu::VulkanContext> vkCtx = rive::ref_rcp(
      impl->vulkanContext());
  std::vector<VkSurfaceFormatKHR> formatPrefs = {
      {VK_FORMAT_R8G8B8A8_UNORM, VK_COLORSPACE_SRGB_NONLINEAR_KHR},
      {VK_FORMAT_B8G8R8A8_UNORM, VK_COLORSPACE_SRGB_NONLINEAR_KHR},
  };
  std::vector<VkPresentModeKHR> presentModePrefs = {
      VK_PRESENT_MODE_FIFO_KHR,
  };
  VkExtent2D extent = {};
  if (ops != nullptr)
  {
    ops->surfaceSize(&extent.width, &extent.height);
    if (ops->pacesFrames())
    {
      presentModePrefs.insert(
          presentModePrefs.begin(),
          {VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR});
    }
  }
  auto swapchain = rive_vkb::VulkanSwapchain::Create(
      *m_instance,
      *m_device,
      std::move(vkCtx),
      surface,
      rive_vkb::VulkanSwapchain::Options{
          .formatPreferences = std::move(formatPrefs),
          .presentModePreferences = std::move(presentModePrefs),
          // Rive's RenderTargetVulkan asserts on TRANSFER_SRC+TRANSFER_DST
          // (or INPUT_ATTACHMENT). Grant both transfer flags.
          .imageUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                             VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                             VK_IMAGE_USAGE_TRANSFER_DST_BIT,
          .initialFrameNumber = initialFrameNumber,
          .extentIfSurfaceHasNone = extent,
      });
  if (!swapchain)
  {
    fprintf(stderr, "VulkanSwapchain::Create failed\n");
  }
  return swapchain;
}

std::unique_ptr<Window> VulkanGraphicsContext::createWindowWithSurface(
    VkSurfaceKHR surface,
    uint32_t width,
    uint32_t height,
    NativeWindowOps* ops)
{
  (void)width;
  (void)height;
  if (!m_renderContext || surface == VK_NULL_HANDLE)
    return nullptr;
  auto swapchain = makeSwapchain(surface, 0, ops);
  if (!swapchain)
  {
    destroySurface(this, surface);
    return nullptr;
  }
  return std::make_unique<SwapchainVulkanWindow>(
      this,
      surface,
      std::move(swapchain),
      ops);
}

} // namespace evi

#endif // EVI_BACKEND_VK && a platform with a surface
