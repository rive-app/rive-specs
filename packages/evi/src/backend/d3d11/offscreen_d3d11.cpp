#if defined(EVI_BACKEND_D3D11)

#include "graphics_context_d3d11.h"
#include "rive/renderer/d3d11/render_context_d3d_impl.hpp"
#include "rive/renderer/d3d/d3d.hpp"

namespace evi
{

class OffscreenD3D11Frame : public Frame
{
public:
  OffscreenD3D11Frame(
      rive::rcp<rive::gpu::RenderTarget> rt,
      uint32_t w,
      uint32_t h)
      : m_renderTarget(std::move(rt))
      , m_width(w)
      , m_height(h)
  {}

  rive::gpu::RenderTarget* renderTarget() override
  {
    return m_renderTarget.get();
  }
  uint32_t width() const override { return m_width; }
  uint32_t height() const override { return m_height; }

private:
  rive::rcp<rive::gpu::RenderTarget> m_renderTarget;
  uint32_t m_width;
  uint32_t m_height;
};

class OffscreenD3D11Window : public Window
{
public:
  OffscreenD3D11Window(
      D3D11GraphicsContext* gc,
      const OffscreenWindowDesc& desc)
      : m_gc(gc)
      , m_width(desc.width)
      , m_height(desc.height)
  {
    auto* device = gc->device();

    // Render target texture.
    D3D11_TEXTURE2D_DESC rtDesc = {};
    rtDesc.Width = m_width;
    rtDesc.Height = m_height;
    rtDesc.MipLevels = 1;
    rtDesc.ArraySize = 1;
    rtDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    rtDesc.SampleDesc.Count = 1;
    rtDesc.Usage = D3D11_USAGE_DEFAULT;
    rtDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE |
                       D3D11_BIND_UNORDERED_ACCESS;
    device->CreateTexture2D(&rtDesc, nullptr, m_rtTexture.GetAddressOf());

    // Staging texture for CPU readback.
    D3D11_TEXTURE2D_DESC stagingDesc = rtDesc;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.BindFlags = 0;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    device->CreateTexture2D(
        &stagingDesc,
        nullptr,
        m_stagingTexture.GetAddressOf());

    // Rive render target bound to the RT texture.
    auto* impl = m_gc->renderContext()
                     ->static_impl_cast<rive::gpu::RenderContextD3DImpl>();
    m_riveRenderTarget = impl->makeRenderTarget(m_width, m_height);
    static_cast<rive::gpu::RenderTargetD3D*>(m_riveRenderTarget.get())
        ->setTargetTexture(m_rtTexture);
  }

  bool isOffscreen() const override { return true; }
  TargetFormat targetFormat() const override { return {true, false}; }
  uint32_t width() const override { return m_width; }
  uint32_t height() const override { return m_height; }

  Frame* beginFrame() override
  {
    m_currentFrame = std::make_unique<OffscreenD3D11Frame>(
        m_riveRenderTarget,
        m_width,
        m_height);
    return m_currentFrame.get();
  }

  void endFrame(Frame* frame) override
  {
    // D3D11 is immediate-mode — flush commits the frame's work to the
    // device context synchronously.
    m_gc->renderContext()->flush({.renderTarget = frame->renderTarget()});

    // Copy render target to staging for CPU readback.
    m_gc->immediateContext()->CopyResource(
        m_stagingTexture.Get(),
        m_rtTexture.Get());
    m_readbackPending = true;
    m_currentFrame.reset();
  }

  bool readPixels(uint8_t* dst, size_t dstSize) override
  {
    if (!m_readbackPending || dstSize < requiredReadbackBytes())
      return false;

    D3D11_MAPPED_SUBRESOURCE mapped = {};
    HRESULT hr = m_gc->immediateContext()->Map(
        m_stagingTexture.Get(),
        0,
        D3D11_MAP_READ,
        0,
        &mapped);
    if (FAILED(hr))
      return false;

    const uint8_t* src = static_cast<const uint8_t*>(mapped.pData);
    const uint32_t dstRowBytes = m_width * 4;
    for (uint32_t y = 0; y < m_height; ++y)
    {
      memcpy(dst + y * dstRowBytes, src + y * mapped.RowPitch, dstRowBytes);
    }
    m_gc->immediateContext()->Unmap(m_stagingTexture.Get(), 0);
    return true;
  }

  size_t requiredReadbackBytes() const override
  {
    return size_t(m_width) * m_height * 4;
  }

private:
  D3D11GraphicsContext* m_gc;
  ComPtr<ID3D11Texture2D> m_rtTexture;
  ComPtr<ID3D11Texture2D> m_stagingTexture;
  rive::rcp<rive::gpu::RenderTarget> m_riveRenderTarget;
  std::unique_ptr<OffscreenD3D11Frame> m_currentFrame;
  uint32_t m_width;
  uint32_t m_height;
  bool m_readbackPending = false;
};

std::unique_ptr<Window> D3D11GraphicsContext::createOffscreenWindow(
    const OffscreenWindowDesc& desc)
{
  return std::make_unique<OffscreenD3D11Window>(this, desc);
}

} // namespace evi

#endif // EVI_BACKEND_D3D11
