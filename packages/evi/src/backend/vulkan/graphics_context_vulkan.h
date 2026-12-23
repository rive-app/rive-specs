#ifndef _EVI_GRAPHICS_CONTEXT_VULKAN_H_
#define _EVI_GRAPHICS_CONTEXT_VULKAN_H_

#if defined(EVI_BACKEND_VK)

#include "evi/graphics_context.hpp"
#include "../native_window_ops.h"
#include <cstdint>
#include <memory>

// Forward declarations to keep full Vulkan headers out of this header. Vulkan
// makes the handle a plain integer where pointers are 32 bit.
#if UINTPTR_MAX == UINT64_MAX
typedef struct VkSurfaceKHR_T* VkSurfaceKHR;
#else
typedef uint64_t VkSurfaceKHR;
#endif
namespace rive_vkb
{
class VulkanInstance;
class VulkanDevice;
class VulkanSwapchain;
} // namespace rive_vkb

namespace evi
{

struct VulkanContextOptions
{
  /// When true, create a presentation-capable device (for windowed
  /// rendering). When false, create a headless compute/graphics-only
  /// device (for offscreen).
  bool wantPresentation = false;
  /// If set, the device picker will prefer physical devices that can
  /// present to this surface. The surface must be created against the
  /// VulkanInstance returned by an earlier call to make() with
  /// wantPresentation=true then queried via vulkanInstance(). Typical
  /// flow on Android: create VkInstance-only first (via a separate
  /// bootstrap), create surface from ANativeWindow, then create
  /// GraphicsContext. Simpler flow: do create-instance + create-device
  /// internally and accept that a best-effort present-compatible
  /// device will be chosen without a surface hint.
  VkSurfaceKHR surfaceHint = 0;
  /// Extensions a host needs besides ours, such as the ones an OpenXR
  /// runtime asks for. The context is not made without them.
  std::vector<std::string> instanceExtensions;
  std::vector<std::string> deviceExtensions;
  // False keeps Rive out of atomic mode, for a driver that faults in it.
  bool atomics = true;
  // Enables multiview where the device has it.
  bool multiview = true;
  // Enables fragment density maps where the device has them, for a host
  // whose headset foveates.
  bool fragmentDensityMap = false;
};

class VulkanGraphicsContext : public GraphicsContext
{
public:
  VulkanGraphicsContext();
  /// Create with options — caller controls whether the device is
  /// headless (offscreen-only) or presentation-capable.
  explicit VulkanGraphicsContext(const VulkanContextOptions& opts);
  ~VulkanGraphicsContext() override;

  /// Construct + return a graphics context or nullptr on failure.
  /// Prefer this over calling the constructor directly so platform
  /// code doesn't have to know that a successful construction still
  /// needs to verify renderContext() != nullptr.
  static std::unique_ptr<GraphicsContext> Make(
      const VulkanContextOptions& opts);

#if defined(EVI_PLATFORM_LINUX)
  /// A context on a device that is not a software one, or nullptr. A machine
  /// without one is found in silence, so it draws with GL and prints nothing.
  static std::unique_ptr<GraphicsContext> MakeOnGPU(
      const VulkanContextOptions& opts);
#endif

  Backend backend() const override { return Backend::Vulkan; }

  std::unique_ptr<Window> createWindow(const WindowDesc& desc) override;
  std::unique_ptr<Window> createOffscreenWindow(
      const OffscreenWindowDesc& desc) override;

#if defined(__ANDROID__) || defined(EVI_PLATFORM_LINUX) ||                     \
    defined(EVI_PLATFORM_EXTERNAL)
  /// Called by the platform layer after it created a VkSurfaceKHR for its
  /// native window. The context must have been created with
  /// wantPresentation=true. The window owns the surface from here on and
  /// rebuilds its swapchain whenever presentation reports it out of date.
  std::unique_ptr<Window> createWindowWithSurface(
      VkSurfaceKHR surface,
      uint32_t width,
      uint32_t height,
      NativeWindowOps* ops = nullptr);
  std::unique_ptr<rive_vkb::VulkanSwapchain> makeSwapchain(
      VkSurfaceKHR surface,
      uint64_t initialFrameNumber,
      const NativeWindowOps* ops = nullptr);
#endif

  rive_vkb::VulkanInstance* vulkanInstance() const { return m_instance.get(); }
  rive_vkb::VulkanDevice* vulkanDevice() const { return m_device.get(); }

  // The render context frees resources by frame number, so every window's
  // frames count on one clock, whatever its own synchronizer numbers them.
  // A frame begun inside another shares its number, so their flushes count
  // in order whichever ends first.
  uint64_t beginFrameNumber()
  {
    return m_openFrames++ == 0 ? ++m_frameNumber : m_frameNumber;
  }
  void endFrameNumber() { --m_openFrames; }
  uint64_t safeFrameNumber() const { return m_safeFrameNumber; }
  // Frames up to `frameNumber` have left the GPU.
  void markFramesDone(uint64_t frameNumber)
  {
    // An open frame flushes with the number it began with, so nothing moves
    // under it.
    if (m_openFrames == 0 && frameNumber > m_safeFrameNumber)
    {
      m_safeFrameNumber = frameNumber;
    }
  }
  // Waits for every frame begun so far.
  void finishFrames();

private:
#if defined(EVI_PLATFORM_LINUX)
  static bool HasGPU();
#endif

  uint64_t m_frameNumber = 0;
  uint32_t m_openFrames = 0;
  uint64_t m_safeFrameNumber = 0;
  std::unique_ptr<rive_vkb::VulkanInstance> m_instance;
  std::unique_ptr<rive_vkb::VulkanDevice> m_device;
};

} // namespace evi

#endif // EVI_BACKEND_VK
#endif
