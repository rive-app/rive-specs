#if defined(EVI_BACKEND_METAL)

#include "graphics_context_metal.h"
#include "rive/renderer/metal/render_context_metal_impl.h"

#import <Metal/Metal.h>

namespace evi
{

class OffscreenMetalFrame : public Frame
{
public:
  OffscreenMetalFrame(
      rive::rcp<rive::gpu::RenderTarget> rt,
      id<MTLCommandBuffer> cb,
      uint32_t w,
      uint32_t h)
      : m_renderTarget(std::move(rt))
      , m_commandBuffer(cb)
      , m_width(w)
      , m_height(h)
  {}

  rive::gpu::RenderTarget* renderTarget() override
  {
    return m_renderTarget.get();
  }
  uint32_t width() const override { return m_width; }
  uint32_t height() const override { return m_height; }
  id<MTLCommandBuffer> commandBuffer() const { return m_commandBuffer; }

private:
  rive::rcp<rive::gpu::RenderTarget> m_renderTarget;
  id<MTLCommandBuffer> m_commandBuffer;
  uint32_t m_width;
  uint32_t m_height;
};

class OffscreenMetalWindow : public Window
{
public:
  OffscreenMetalWindow(
      id<MTLDevice> device,
      id<MTLCommandQueue> queue,
      rive::gpu::RenderContext* rc,
      const OffscreenWindowDesc& desc)
      : m_device(device)
      , m_queue(queue)
      , m_rc(rc)
      , m_width(desc.width)
      , m_height(desc.height)
  {
    // Create the render target texture.
    MTLTextureDescriptor* texDesc = [MTLTextureDescriptor
        texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                     width:m_width
                                    height:m_height
                                 mipmapped:NO];
    texDesc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    texDesc.storageMode = MTLStorageModePrivate;
    m_texture = [device newTextureWithDescriptor:texDesc];

    // Create the staging buffer for readback.
    m_bytesPerRow = m_width * 4; // BGRA8
    size_t bufferSize = m_bytesPerRow * m_height;
    m_stagingBuffer = [device newBufferWithLength:bufferSize
                                          options:MTLResourceStorageModeShared];

    // Create the Rive render target.
    auto* impl = rc->static_impl_cast<rive::gpu::RenderContextMetalImpl>();
    m_riveRenderTarget = impl->makeRenderTarget(
        MTLPixelFormatBGRA8Unorm, m_width, m_height);
    static_cast<rive::gpu::RenderTargetMetal*>(m_riveRenderTarget.get())
        ->setTargetTexture(m_texture);
  }

  bool isOffscreen() const override { return true; }
  TargetFormat targetFormat() const override { return {true, true}; }
  uint32_t width() const override { return m_width; }
  uint32_t height() const override { return m_height; }

  Frame* beginFrame() override
  {
    id<MTLCommandBuffer> cb = [m_queue commandBuffer];
    m_currentFrame = std::make_unique<OffscreenMetalFrame>(
        m_riveRenderTarget, cb, m_width, m_height);
    return m_currentFrame.get();
  }

  void endFrame(Frame* frame) override
  {
    auto* mf = static_cast<OffscreenMetalFrame*>(frame);

    // Flush Rive rendering onto the frame's command buffer, then blit
    // the texture to the staging buffer for readback — all on the
    // same CB so ordering is guaranteed.
    m_rc->flush(
        {.renderTarget = mf->renderTarget(),
         .externalCommandBuffer = (__bridge void*)mf->commandBuffer()});

    id<MTLBlitCommandEncoder> blit = [mf->commandBuffer() blitCommandEncoder];
    [blit copyFromTexture:m_texture
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:MTLOriginMake(0, 0, 0)
                      sourceSize:MTLSizeMake(m_width, m_height, 1)
                        toBuffer:m_stagingBuffer
               destinationOffset:0
          destinationBytesPerRow:m_bytesPerRow
        destinationBytesPerImage:m_bytesPerRow * m_height];
    [blit endEncoding];

    [mf->commandBuffer() commit];
    m_lastCommandBuffer = mf->commandBuffer();
    m_currentFrame.reset();
  }

  bool readPixels(uint8_t* dst, size_t dstSize) override
  {
    if (!m_lastCommandBuffer || dstSize < requiredReadbackBytes())
      return false;

    [m_lastCommandBuffer waitUntilCompleted];

    // Copy from staging buffer, converting BGRA → RGBA a pixel at a
    // time with shifts instead of per-channel byte loads.
    const uint8_t* src = static_cast<const uint8_t*>(m_stagingBuffer.contents);
    for (uint32_t y = 0; y < m_height; ++y)
    {
      const uint32_t* row = reinterpret_cast<const uint32_t*>(
          src + y * m_bytesPerRow);
      uint32_t* dstRow = reinterpret_cast<uint32_t*>(dst + y * m_width * 4);
      for (uint32_t x = 0; x < m_width; ++x)
      {
        uint32_t bgra = row[x];
        dstRow[x] = (bgra & 0xFF00FF00) | ((bgra & 0x00FF0000) >> 16) |
                    ((bgra & 0x000000FF) << 16);
      }
    }
    return true;
  }

  size_t requiredReadbackBytes() const override
  {
    return m_width * m_height * 4;
  }

private:
  id<MTLDevice> m_device;
  id<MTLCommandQueue> m_queue;
  rive::gpu::RenderContext* m_rc;
  id<MTLTexture> m_texture;
  id<MTLBuffer> m_stagingBuffer;
  rive::rcp<rive::gpu::RenderTarget> m_riveRenderTarget;
  std::unique_ptr<OffscreenMetalFrame> m_currentFrame;
  id<MTLCommandBuffer> m_lastCommandBuffer;
  uint32_t m_width;
  uint32_t m_height;
  uint32_t m_bytesPerRow;
};

// --------------------------------------------------------------------------
// Wire into MetalGraphicsContext
// --------------------------------------------------------------------------
std::unique_ptr<Window> MetalGraphicsContext::createOffscreenWindow(
    const OffscreenWindowDesc& desc)
{
  return std::make_unique<OffscreenMetalWindow>(
      m_device, m_queue, m_renderContext.get(), desc);
}

} // namespace evi

#endif // EVI_BACKEND_METAL
