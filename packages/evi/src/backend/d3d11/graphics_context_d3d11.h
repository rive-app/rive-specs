#ifndef _EVI_GRAPHICS_CONTEXT_D3D11_H_
#define _EVI_GRAPHICS_CONTEXT_D3D11_H_

#if defined(EVI_BACKEND_D3D11)

#include "evi/graphics_context.hpp"
#include <d3d11.h>
#include <dxgi1_2.h>
#include <memory>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace evi
{

class D3D11GraphicsContext : public GraphicsContext
{
public:
  D3D11GraphicsContext(
      ComPtr<ID3D11Device> device,
      ComPtr<ID3D11DeviceContext> immediateContext,
      ComPtr<IDXGIFactory2> factory);

  Backend backend() const override { return Backend::D3D11; }

  std::unique_ptr<Window> createWindow(const WindowDesc& desc) override;
  std::unique_ptr<Window> createOffscreenWindow(
      const OffscreenWindowDesc& desc) override;

  /// Called by the platform layer after HWND is created.
  std::unique_ptr<Window> createWindowWithHWND(
      HWND hwnd,
      uint32_t width,
      uint32_t height);

  ID3D11Device* device() const { return m_device.Get(); }
  ID3D11DeviceContext* immediateContext() const
  {
    return m_immediateContext.Get();
  }
  IDXGIFactory2* dxgiFactory() const { return m_dxgiFactory.Get(); }

#ifdef RIVE_CANVAS
#endif

private:
  ComPtr<ID3D11Device> m_device;
  ComPtr<ID3D11DeviceContext> m_immediateContext;
  ComPtr<IDXGIFactory2> m_dxgiFactory;
};

} // namespace evi

#endif // EVI_BACKEND_D3D11
#endif
