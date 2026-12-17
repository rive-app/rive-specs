#ifndef _EVI_GRAPHICS_CONTEXT_METAL_H_
#define _EVI_GRAPHICS_CONTEXT_METAL_H_

#if defined(EVI_BACKEND_METAL)

#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include "evi/graphics_context.hpp"
#include <memory>

namespace evi
{

class MetalGraphicsContext : public GraphicsContext
{
public:
  MetalGraphicsContext(id<MTLDevice> device, id<MTLCommandQueue> queue);
  ~MetalGraphicsContext() override;

  Backend backend() const override { return Backend::Metal; }

  std::unique_ptr<Window> createWindow(const WindowDesc& desc) override;
  std::unique_ptr<Window> createOffscreenWindow(
      const OffscreenWindowDesc& desc) override;

  /// Called by the platform layer after NSWindow + CAMetalLayer are set up.
  /// nsWindow is the NSWindow* backing the layer (nullptr for layers
  /// without a window); used for setTitle/nativeHandle.
  std::unique_ptr<Window> createWindowWithLayer(
      CAMetalLayer* layer,
      void* nsWindow = nullptr);

  id<MTLDevice> device() const { return m_device; }
  id<MTLCommandQueue> queue() const { return m_queue; }

#ifdef RIVE_CANVAS
  /// The Ore context for GPU scripting. Owned by the RenderContext, which
  /// creates it lazily on first access. Scripts that call
  /// context:gpuCanvas() need this.
#endif

private:
  id<MTLDevice> m_device;
  id<MTLCommandQueue> m_queue;
};

} // namespace evi

#endif // EVI_BACKEND_METAL
#endif
