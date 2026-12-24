#if defined(EVI_BACKEND_D3D11)

#include "graphics_context_d3d11.h"
#include "rive/renderer/d3d11/render_context_d3d_impl.hpp"
#include "rive/renderer/d3d/d3d.hpp"
#include "../hwnd_util.h"
#include "../dxgi_frame_latency.h"
#include "../dxgi_present_times.h"
#ifdef RIVE_CANVAS
#include "rive/renderer/ore/ore_context.hpp"
#include <atomic>
#endif

namespace evi
{

// --------------------------------------------------------------------------
// D3D11 Frame
// --------------------------------------------------------------------------
class D3D11Frame : public Frame
{
public:
  D3D11Frame(rive::rcp<rive::gpu::RenderTarget> rt, uint32_t w, uint32_t h)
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

  void onPresented(std::function<void(double)> handler) override
  {
    m_presented = std::move(handler);
  }
  std::function<void(double)> takePresented() { return std::move(m_presented); }

private:
  rive::rcp<rive::gpu::RenderTarget> m_renderTarget;
  uint32_t m_width;
  uint32_t m_height;
  std::function<void(double)> m_presented;
};

// --------------------------------------------------------------------------
// D3D11 Window
// --------------------------------------------------------------------------
class D3D11Window : public Window
{
public:
  D3D11Window(
      HWND hwnd,
      D3D11GraphicsContext* gc,
      ComPtr<IDXGISwapChain1> swapChain,
      uint32_t w,
      uint32_t h)
      : m_hwnd(hwnd)
      , m_gc(gc)
      , m_swapChain(std::move(swapChain))
      , m_width(w)
      , m_height(h)
  {
    m_latency.attach(m_swapChain.Get());
    createRenderTarget();
  }

  void* nativeHandle() const override { return (void*)m_hwnd; }
  void setTitle(const char* title) override { setHwndTitle(m_hwnd, title); }
  TargetFormat targetFormat() const override { return {true, false}; }
  uint32_t width() const override { return m_width; }
  uint32_t height() const override { return m_height; }

  float dpiScale() const override
  {
    UINT dpi = GetDpiForWindow(m_hwnd);
    return static_cast<float>(dpi) / 96.0f;
  }

  void setSize(uint32_t width, uint32_t height) override
  {
    // beginFrame notices the new client rect and resizes the swapchain.
    resizeHwndClient(m_hwnd, width, height, dpiScale());
  }

  void resizeSurface() override
  {
    RECT rect;
    GetClientRect(m_hwnd, &rect);
    uint32_t w = static_cast<uint32_t>(rect.right - rect.left);
    uint32_t h = static_cast<uint32_t>(rect.bottom - rect.top);
    // A minimized window reports a 0x0 client rect, and ResizeBuffers
    // with 0 means "use the client size" -- also 0, which fails.
    if ((w != m_width || h != m_height) && w > 0 && h > 0)
    {
      m_width = w;
      m_height = h;
      // ResizeBuffers fails while any back-buffer reference survives,
      // and views still bound to the pipeline count as references even
      // once the render target is gone.
      m_riveRenderTarget.reset();
      m_gc->immediateContext()->ClearState();
      m_gc->immediateContext()->Flush();
      VERIFY_OK(m_swapChain->ResizeBuffers(
          0,
          w,
          h,
          DXGI_FORMAT_UNKNOWN,
          DxgiFrameLatency::kSwapChainFlags));
      createRenderTarget();
    }
  }

  Frame* beginFrame() override
  {
    resizeSurface();
    m_latency.await();
    m_presentTimes.poll(m_swapChain.Get());
    m_currentFrame = std::make_unique<D3D11Frame>(
        m_riveRenderTarget,
        m_width,
        m_height);
    return m_currentFrame.get();
  }

  void endFrame(Frame* frame) override
  {
    auto* rc = m_gc->renderContext();
    rc->flush({.renderTarget = frame->renderTarget()});
    m_swapChain->Present(1, 0);
    m_latency.presented();
    m_presentTimes.presented(
        m_swapChain.Get(),
        static_cast<D3D11Frame*>(frame)->takePresented());
    m_currentFrame.reset();
  }

private:
  void createRenderTarget()
  {
    ComPtr<ID3D11Texture2D> backBuffer;
    VERIFY_OK(m_swapChain->GetBuffer(
        0,
        IID_PPV_ARGS(backBuffer.ReleaseAndGetAddressOf())));
    auto* impl = m_gc->renderContext()
                     ->static_impl_cast<rive::gpu::RenderContextD3DImpl>();
    m_riveRenderTarget = impl->makeRenderTarget(m_width, m_height);
    static_cast<rive::gpu::RenderTargetD3D*>(m_riveRenderTarget.get())
        ->setTargetTexture(backBuffer);
  }

  HWND m_hwnd;
  D3D11GraphicsContext* m_gc;
  ComPtr<IDXGISwapChain1> m_swapChain;
  rive::rcp<rive::gpu::RenderTarget> m_riveRenderTarget;
  std::unique_ptr<D3D11Frame> m_currentFrame;
  DxgiFrameLatency m_latency;
  DxgiPresentTimes m_presentTimes;
  // Recording reads the size from another thread while a resize writes it.
  std::atomic<uint32_t> m_width;
  std::atomic<uint32_t> m_height;
};

// --------------------------------------------------------------------------
// D3D11GraphicsContext implementation
// --------------------------------------------------------------------------
D3D11GraphicsContext::D3D11GraphicsContext(
    ComPtr<ID3D11Device> device,
    ComPtr<ID3D11DeviceContext> immediateContext,
    ComPtr<IDXGIFactory2> factory)
    : m_device(std::move(device))
    , m_immediateContext(std::move(immediateContext))
    , m_dxgiFactory(std::move(factory))
{
  rive::gpu::D3DContextOptions options;
  m_renderContext = rive::gpu::RenderContextD3DImpl::MakeContext(
      m_device,
      m_immediateContext,
      options);
}

std::unique_ptr<Window> D3D11GraphicsContext::createWindow(const WindowDesc&)
{
  return nullptr; // Platform layer calls createWindowWithHWND().
}

std::unique_ptr<Window> D3D11GraphicsContext::createWindowWithHWND(
    HWND hwnd,
    uint32_t width,
    uint32_t height)
{
  DXGI_SWAP_CHAIN_DESC1 swapDesc = {};
  swapDesc.Width = width;
  swapDesc.Height = height;
  swapDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  swapDesc.SampleDesc.Count = 1;
  swapDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  swapDesc.BufferCount = 2;
  swapDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  swapDesc.Flags = DxgiFrameLatency::kSwapChainFlags;

  ComPtr<IDXGISwapChain1> swapChain;
  m_dxgiFactory->CreateSwapChainForHwnd(
      m_device.Get(),
      hwnd,
      &swapDesc,
      nullptr,
      nullptr,
      swapChain.GetAddressOf());

  return std::make_unique<D3D11Window>(
      hwnd,
      this,
      std::move(swapChain),
      width,
      height);
}

} // namespace evi

std::unique_ptr<evi::GraphicsContext> evi_make_d3d11_context()
{
  UINT flags = 0;
#if defined(_DEBUG)
  flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  D3D_FEATURE_LEVEL featureLevel;

  // 11_1 has to be asked for by name, and compute shaders need it. A system
  // without the 11.1 runtime rejects the list, so it falls back to the default.
  static const D3D_FEATURE_LEVEL levels[] = {
      D3D_FEATURE_LEVEL_11_1,
      D3D_FEATURE_LEVEL_11_0,
      D3D_FEATURE_LEVEL_10_1,
      D3D_FEATURE_LEVEL_10_0,
      D3D_FEATURE_LEVEL_9_3,
      D3D_FEATURE_LEVEL_9_2,
      D3D_FEATURE_LEVEL_9_1};
  const UINT levelCount = sizeof(levels) / sizeof(levels[0]);
  HRESULT hr = E_INVALIDARG;
  for (int attempt = 0; attempt < 2 && hr == E_INVALIDARG; ++attempt)
  {
    hr = D3D11CreateDevice(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        flags,
        attempt == 0 ? levels : nullptr,
        attempt == 0 ? levelCount : 0,
        D3D11_SDK_VERSION,
        device.ReleaseAndGetAddressOf(),
        &featureLevel,
        context.ReleaseAndGetAddressOf());
  }
  if (FAILED(hr))
  {
    fprintf(stderr, "D3D11CreateDevice failed: 0x%08lx\n", hr);
    return nullptr;
  }

  ComPtr<IDXGIDevice> dxgiDevice;
  device.As(&dxgiDevice);

  ComPtr<IDXGIAdapter> adapter;
  dxgiDevice->GetAdapter(adapter.GetAddressOf());

  ComPtr<IDXGIFactory2> dxgiFactory;
  adapter->GetParent(IID_PPV_ARGS(dxgiFactory.GetAddressOf()));

  return std::make_unique<evi::D3D11GraphicsContext>(
      std::move(device),
      std::move(context),
      std::move(dxgiFactory));
}

#endif // EVI_BACKEND_D3D11
