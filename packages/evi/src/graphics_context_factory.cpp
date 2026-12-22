#include "evi/graphics_context.hpp"
#include "evi/deferred_presenter.hpp"
#include <cstdlib>
#include <cstring>

#ifdef RIVE_CANVAS
#include "rive/renderer/render_context.hpp"
#include "rive/renderer/ore/ore_context.hpp"
#endif

#if defined(EVI_PLATFORM_LINUX) && defined(EVI_BACKEND_VK)
#include "backend/vulkan/graphics_context_vulkan.h"
#endif

// Forward declarations for backend factories. Each backend defines its own
// factory function compiled only when the backend is enabled.
#if defined(EVI_BACKEND_METAL)
extern std::unique_ptr<evi::GraphicsContext> evi_make_metal_context();
#endif
#if defined(EVI_BACKEND_VK)
extern std::unique_ptr<evi::GraphicsContext> evi_make_vulkan_context();
#endif
#if defined(EVI_BACKEND_GL)
extern std::unique_ptr<evi::GraphicsContext> evi_make_gl_context();
#endif
#if defined(EVI_BACKEND_D3D11)
extern std::unique_ptr<evi::GraphicsContext> evi_make_d3d11_context();
#endif
#if defined(EVI_BACKEND_D3D12)
extern std::unique_ptr<evi::GraphicsContext> evi_make_d3d12_context();
#endif

namespace evi
{

GraphicsContext::GraphicsContext() = default;
GraphicsContext::~GraphicsContext() = default;

rive::Factory* GraphicsContext::factory() const
{
  return m_deferred != nullptr
             ? m_deferred->factory()
             : static_cast<rive::Factory*>(m_renderContext.get());
}

bool GraphicsContext::enableDeferred()
{
  if (m_deferred != nullptr)
  {
    return true;
  }
  const char* immediate = getenv("EVI_IMMEDIATE");
  if (immediate != nullptr && strcmp(immediate, "0") != 0)
  {
    return false;
  }
  // Metal and Direct3D present from a thread other than the one that owns
  // the window; the rest keep the immediate path.
  if ((backend() != Backend::Metal && backend() != Backend::D3D11 &&
       backend() != Backend::D3D12) ||
      m_renderContext == nullptr)
  {
    return false;
  }
  m_deferred = std::make_unique<DeferredPresenter>(m_renderContext.get());
  return true;
}

rive::Renderer* GraphicsContext::beginRiveFrame(
    Frame* frame,
    uint32_t clearColor)
{
  return frame == nullptr ? nullptr
                          : frame->beginRiveFrame(
                                m_renderContext.get(),
                                clearColor,
                                m_renderMode);
}

std::unique_ptr<GraphicsContext> GraphicsContext::make(Backend backend)
{
#if defined(EVI_PLATFORM_LINUX) && defined(EVI_BACKEND_VK)
  // Linux draws with Vulkan where a GPU has it and with GL elsewhere.
  if (backend == Backend::Default)
  {
    if (auto gc = VulkanGraphicsContext::MakeOnGPU({}))
      return gc;
    backend = Backend::GL;
  }
#endif
  if (backend == Backend::Default)
    backend = platformDefaultBackend();

  switch (backend)
  {
#if defined(EVI_BACKEND_METAL)
    case Backend::Metal:
      return evi_make_metal_context();
#endif
#if defined(EVI_BACKEND_VK)
    case Backend::Vulkan:
      return evi_make_vulkan_context();
#endif
#if defined(EVI_BACKEND_GL)
    case Backend::GL:
      return evi_make_gl_context();
#endif
#if defined(EVI_BACKEND_D3D11)
    case Backend::D3D11:
      return evi_make_d3d11_context();
#endif
#if defined(EVI_BACKEND_D3D12)
    case Backend::D3D12:
      return evi_make_d3d12_context();
#endif
    default:
      fprintf(
          stderr,
          "Backend '%s' is not compiled into this build.\n",
          backendName(backend));
      return nullptr;
  }
}

#ifdef RIVE_CANVAS
static rive::ore::Context* oreOf(rive::gpu::RenderContext* rc)
{
  return rc == nullptr ? nullptr : rc->ore();
}

void* GraphicsContext::oreContextPtr() { return oreOf(m_renderContext.get()); }

void GraphicsContext::beginOreFrame(Frame* frame)
{
  if (auto ore = oreOf(m_renderContext.get()))
  {
    const OreFrame f = frame != nullptr ? frame->oreFrame() : OreFrame{};
    ore->beginFrame(
        {.externalCommandBuffer = f.commandBuffer,
         .safeFrameNumber = f.safeFrameNumber,
         .currentFrameNumber = f.currentFrameNumber});
  }
}

void GraphicsContext::endOreFrame()
{
  if (auto ore = oreOf(m_renderContext.get()))
  {
    ore->endFrame();
  }
}

void GraphicsContext::waitForOreGPU()
{
  // Playback is the thread in Ore under deferred, so it goes quiet first.
  if (m_deferred != nullptr)
  {
    m_deferred->drain();
  }
  if (auto ore = oreOf(m_renderContext.get()))
  {
    ore->waitForGPU();
  }
}
#else
void* GraphicsContext::oreContextPtr() { return nullptr; }
void GraphicsContext::beginOreFrame(Frame*) {}
void GraphicsContext::endOreFrame() {}
void GraphicsContext::waitForOreGPU() {}
#endif

} // namespace evi
