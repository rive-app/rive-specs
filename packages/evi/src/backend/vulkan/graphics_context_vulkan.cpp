#if defined(EVI_BACKEND_VK)

#include "graphics_context_vulkan.h"
#include "vulkan_frame.h"
#include "rive_vk_bootstrap/vulkan_device.hpp"
#include "rive_vk_bootstrap/vulkan_instance.hpp"
#include "rive/renderer/vulkan/render_context_vulkan_impl.hpp"

#include <vector>

#if defined(EVI_PLATFORM_LINUX)
#include <dlfcn.h>
#endif

namespace evi
{

VulkanGraphicsContext::VulkanGraphicsContext()
    : VulkanGraphicsContext(VulkanContextOptions{})
{}

VulkanGraphicsContext::VulkanGraphicsContext(const VulkanContextOptions& opts)
{
  std::vector<const char*> requiredExts;
  std::vector<const char*> optionalExts;
  std::vector<const char*> deviceExts;
  for (const std::string& name : opts.instanceExtensions)
  {
    requiredExts.push_back(name.c_str());
  }
  for (const std::string& name : opts.deviceExtensions)
  {
    deviceExts.push_back(name.c_str());
  }
  if (opts.wantPresentation)
  {
    requiredExts.push_back("VK_KHR_surface");
#if defined(__ANDROID__)
    requiredExts.push_back("VK_KHR_android_surface");
#elif defined(EVI_PLATFORM_LINUX)
    // Whichever the display turns out to be; a driver may have only one.
    optionalExts.push_back("VK_KHR_wayland_surface");
    optionalExts.push_back("VK_KHR_xlib_surface");
#endif
  }

  m_instance = rive_vkb::VulkanInstance::Create(
      rive_vkb::VulkanInstance::Options{
          .appName = "evi",
          .idealAPIVersion = VK_API_VERSION_1_3,
          .requiredExtensions = rive::Span<const char*>(
              requiredExts.data(),
              requiredExts.size()),
          .optionalExtensions = rive::Span<const char*>(
              optionalExts.data(),
              optionalExts.size()),
#ifndef NDEBUG
          .desiredValidationType = rive_vkb::VulkanValidationType::none,
          .wantDebugCallbacks = false,
#endif
      });
  if (!m_instance)
  {
    fprintf(stderr, "VulkanInstance::Create failed\n");
    return;
  }

  m_device = rive_vkb::VulkanDevice::Create(
      *m_instance,
      rive_vkb::VulkanDevice::Options{
          .coreFeaturesOnly = false,
          .headless = !opts.wantPresentation,
          // stdout is the app's: the CLI answers commands on it.
          .printInitializationMessage = false,
          .presentationSurfaceForDeviceSelection = opts.surfaceHint,
          .extraExtensions = rive::Span<const char*>(
              deviceExts.data(),
              deviceExts.size()),
          .atomics = opts.atomics,
          .multiview = opts.multiview,
          .fragmentDensityMap = opts.fragmentDensityMap,
      });
  if (!m_device)
  {
    fprintf(stderr, "VulkanDevice::Create failed\n");
    return;
  }

  m_renderContext = rive::gpu::RenderContextVulkanImpl::MakeContext(
      m_instance->vkInstance(),
      m_device->vkPhysicalDevice(),
      m_device->vkDevice(),
      m_device->graphicsQueueFamilyIndex(),
      m_device->vulkanFeatures(),
      m_instance->getVkGetInstanceProcAddrPtr());
#if defined(RIVE_CANVAS)
  // A scripted canvas flushes through a command buffer the impl only makes
  // once it has a queue; without one the deferred host flushes into null.
  if (m_renderContext != nullptr)
  {
    auto getDeviceQueue = m_device->loadDeviceFunc<PFN_vkGetDeviceQueue>(
        "vkGetDeviceQueue");
    VkQueue queue = VK_NULL_HANDLE;
    getDeviceQueue(
        m_device->vkDevice(),
        m_device->graphicsQueueFamilyIndex(),
        0,
        &queue);
    m_renderContext->static_impl_cast<rive::gpu::RenderContextVulkanImpl>()
        ->setCanvasQueue(queue, m_device->graphicsQueueFamilyIndex());
  }
#endif
}

VulkanGraphicsContext::~VulkanGraphicsContext()
{
  m_renderContext.reset();
  m_device.reset();
  m_instance.reset();
}

#if defined(EVI_PLATFORM_LINUX)
bool VulkanGraphicsContext::HasGPU()
{
  void* loader = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
  if (loader == nullptr)
  {
    return false;
  }
  bool found = false;
  auto getProc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
      dlsym(loader, "vkGetInstanceProcAddr"));
  auto createInstance = getProc == nullptr
                            ? nullptr
                            : reinterpret_cast<PFN_vkCreateInstance>(
                                  getProc(nullptr, "vkCreateInstance"));
  VkInstanceCreateInfo info = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  VkInstance instance = VK_NULL_HANDLE;
  if (createInstance != nullptr &&
      createInstance(&info, nullptr, &instance) == VK_SUCCESS)
  {
    auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        getProc(instance, "vkEnumeratePhysicalDevices"));
    auto getProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
        getProc(instance, "vkGetPhysicalDeviceProperties"));
    uint32_t count = 0;
    enumerate(instance, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    enumerate(instance, &count, devices.data());
    for (uint32_t i = 0; i < count && !found; ++i)
    {
      VkPhysicalDeviceProperties properties;
      getProperties(devices[i], &properties);
      // Older hardware is passed over when the device is picked.
      found = properties.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU &&
              properties.apiVersion >=
                  rive_vkb::VulkanDevice::Options().minimumSupportedAPIVersion;
    }
    reinterpret_cast<PFN_vkDestroyInstance>(
        getProc(instance, "vkDestroyInstance"))(instance, nullptr);
  }
  dlclose(loader);
  return found;
}

std::unique_ptr<GraphicsContext> VulkanGraphicsContext::MakeOnGPU(
    const VulkanContextOptions& opts)
{
  if (!HasGPU())
  {
    return nullptr;
  }
  auto gc = Make(opts);
  // The device picker settles for a software device listed ahead of a GPU.
  if (gc != nullptr && static_cast<VulkanGraphicsContext*>(gc.get())
                               ->vulkanDevice()
                               ->deviceType() == VK_PHYSICAL_DEVICE_TYPE_CPU)
  {
    return nullptr;
  }
  return gc;
}
#endif

void VulkanGraphicsContext::finishFrames()
{
  auto waitIdle = m_device->loadDeviceFunc<PFN_vkDeviceWaitIdle>(
      "vkDeviceWaitIdle");
  if (waitIdle != nullptr && waitIdle(m_device->vkDevice()) == VK_SUCCESS)
  {
    markFramesDone(m_frameNumber);
  }
}

std::unique_ptr<GraphicsContext> VulkanGraphicsContext::Make(
    const VulkanContextOptions& opts)
{
  auto gc = std::make_unique<VulkanGraphicsContext>(opts);
  if (gc->renderContext() == nullptr)
    return nullptr;
  return gc;
}

std::unique_ptr<Window> VulkanGraphicsContext::createWindow(const WindowDesc&)
{
  // Windowed Vulkan on each platform uses a platform-specific surface
  // creation path (Android via createWindowWithSurface). Return null
  // here; the platform layer calls the right overload directly.
  return nullptr;
}

} // namespace evi

// Factory — called by GraphicsContext::make(Backend::Vulkan).
std::unique_ptr<evi::GraphicsContext> evi_make_vulkan_context()
{
#if defined(__ANDROID__)
  evi::VulkanContextOptions opts;
  opts.wantPresentation = true;
  auto gc = std::make_unique<evi::VulkanGraphicsContext>(opts);
#else
  auto gc = std::make_unique<evi::VulkanGraphicsContext>();
#endif
  if (gc->renderContext() == nullptr)
    return nullptr;
  return gc;
}

#endif // EVI_BACKEND_VK
