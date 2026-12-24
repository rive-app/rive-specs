#if defined(EVI_BACKEND_D3D12)

#include "d3d12_frame.h"
#include "../dxgi_frame_latency.h"
#include "../dxgi_present_times.h"
#include "rive/renderer/d3d12/render_context_d3d12_impl.hpp"
#include "rive/renderer/d3d/d3d.hpp"
#include "../hwnd_util.h"
#ifdef RIVE_CANVAS
#include "rive/renderer/ore/ore_context.hpp"
#include <atomic>
#endif

static constexpr uint32_t FRAME_COUNT = 2;

namespace evi
{

// --------------------------------------------------------------------------
// D3D12 Window
// --------------------------------------------------------------------------
class D3D12Window : public Window
{
public:
  D3D12Window(
      HWND hwnd,
      D3D12GraphicsContext* gc,
      ComPtr<IDXGISwapChain3> swapChain,
      uint32_t w,
      uint32_t h)
      : m_hwnd(hwnd)
      , m_gc(gc)
      , m_swapChain(std::move(swapChain))
      , m_width(w)
      , m_height(h)
  {
    auto* device = gc->device();

    // Create command allocators and command list for each frame.
    for (uint32_t i = 0; i < FRAME_COUNT; ++i)
    {
      device->CreateCommandAllocator(
          D3D12_COMMAND_LIST_TYPE_DIRECT,
          IID_PPV_ARGS(m_cmdAllocators[i].GetAddressOf()));
    }
    device->CreateCommandList(
        0,
        D3D12_COMMAND_LIST_TYPE_DIRECT,
        m_cmdAllocators[0].Get(),
        nullptr,
        IID_PPV_ARGS(m_cmdList.GetAddressOf()));
    m_cmdList->Close();

    // Create fence.
    device->CreateFence(
        0,
        D3D12_FENCE_FLAG_NONE,
        IID_PPV_ARGS(m_fence.GetAddressOf()));
    m_fenceEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);

    m_latency.attach(m_swapChain.Get());
    createRenderTargets();
  }

  ~D3D12Window()
  {
    waitForGpu();
    if (m_fenceEvent)
      CloseHandle(m_fenceEvent);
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
    if ((w != m_width || h != m_height) && w > 0 && h > 0)
    {
      waitForGpu();
      m_width = w;
      m_height = h;
      // Every back-buffer reference must be gone or ResizeBuffers fails
      // with DXGI_ERROR_INVALID_CALL. Dropping the rcp is not enough:
      // the textures are manager-owned, so the last release only moves
      // them to purgatory.
      for (uint32_t i = 0; i < FRAME_COUNT; ++i)
      {
        if (m_riveRenderTargets[i] != nullptr)
        {
          static_cast<rive::gpu::RenderTargetD3D12*>(
              m_riveRenderTargets[i].get())
              ->releaseTexturesImmediately();
        }
        m_riveRenderTargets[i].reset();
        m_backBuffers[i].Reset();
      }
      VERIFY_OK(m_swapChain->ResizeBuffers(
          FRAME_COUNT,
          w,
          h,
          DXGI_FORMAT_UNKNOWN,
          DxgiFrameLatency::kSwapChainFlags));
      createRenderTargets();
    }
  }

  Frame* beginFrame() override
  {
    // A frame deferred playback took and never drew left the list open,
    // and an open list cannot be reset.
    if (m_currentFrame != nullptr)
    {
      m_cmdList->Close();
      m_currentFrame.reset();
    }
    resizeSurface();
    m_latency.await();
    m_presentTimes.poll(m_swapChain.Get());

    m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();

    // Wait for the previous frame on this allocator to finish.
    if (m_fence->GetCompletedValue() < m_fenceValues[m_frameIndex])
    {
      m_fence->SetEventOnCompletion(m_fenceValues[m_frameIndex], m_fenceEvent);
      WaitForSingleObject(m_fenceEvent, INFINITE);
    }

    m_cmdAllocators[m_frameIndex]->Reset();
    m_cmdList->Reset(m_cmdAllocators[m_frameIndex].Get(), nullptr);

    // Transition back buffer to render target.
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = m_backBuffers[m_frameIndex].Get();
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    m_cmdList->ResourceBarrier(1, &barrier);

    m_currentFrame = std::make_unique<D3D12Frame>(
        m_gc,
        m_riveRenderTargets[m_frameIndex],
        m_cmdList.Get(),
        m_width,
        m_height);
    return m_currentFrame.get();
  }

  void endFrame(Frame* frame) override
  {
    auto* d3dFrame = static_cast<D3D12Frame*>(frame);

    // Without these the resource manager stays pinned at its initial
    // (1, 0) and every released resource sits in purgatory for the
    // process lifetime. They come from the context, not this window's
    // fence, because offscreen windows submit to the same queue and
    // share the same manager.
    m_gc->renderContext()->flush(
        {.renderTarget = d3dFrame->renderTarget(),
         .externalCommandBuffer = d3dFrame->riveCommandBuffer(),
         .currentFrameNumber = d3dFrame->submission(),
         .safeFrameNumber = d3dFrame->safeSubmission()});

    // NOTE: after Ore returns, the host's descriptor heaps and root
    // signature are clobbered. We don't need them for the transition
    // barrier below, so this is safe.

    // Transition back buffer to present.
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = m_backBuffers[m_frameIndex].Get();
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    m_cmdList->ResourceBarrier(1, &barrier);

    m_cmdList->Close();

    ID3D12CommandList* cmdLists[] = {m_cmdList.Get()};
    m_gc->commandQueue()->ExecuteCommandLists(1, cmdLists);
    m_gc->signalSubmission(d3dFrame->submission());

    m_swapChain->Present(1, 0);
    m_latency.presented();
    m_presentTimes.presented(m_swapChain.Get(), d3dFrame->takePresented());

    // Signal fence.
    ++m_fenceValue;
    m_fenceValues[m_frameIndex] = m_fenceValue;
    m_gc->commandQueue()->Signal(m_fence.Get(), m_fenceValue);

    m_currentFrame.reset();
  }

private:
  void createRenderTargets()
  {
    auto* impl = m_gc->renderContext()
                     ->static_impl_cast<rive::gpu::RenderContextD3D12Impl>();
    for (uint32_t i = 0; i < FRAME_COUNT; ++i)
    {
      // GetAddressOf would overwrite the raw pointer without releasing
      // it, leaking a back-buffer reference per resize.
      VERIFY_OK(m_swapChain->GetBuffer(
          i,
          IID_PPV_ARGS(m_backBuffers[i].ReleaseAndGetAddressOf())));
      m_riveRenderTargets[i] = impl->makeRenderTarget(m_width, m_height);
      static_cast<rive::gpu::RenderTargetD3D12*>(m_riveRenderTargets[i].get())
          ->setTargetTexture(m_backBuffers[i]);
    }
  }

  void waitForGpu()
  {
    ++m_fenceValue;
    m_gc->commandQueue()->Signal(m_fence.Get(), m_fenceValue);
    m_fence->SetEventOnCompletion(m_fenceValue, m_fenceEvent);
    WaitForSingleObject(m_fenceEvent, INFINITE);
  }

  HWND m_hwnd;
  D3D12GraphicsContext* m_gc;
  ComPtr<IDXGISwapChain3> m_swapChain;
  ComPtr<ID3D12CommandAllocator> m_cmdAllocators[FRAME_COUNT];
  ComPtr<ID3D12GraphicsCommandList> m_cmdList;
  ComPtr<ID3D12Resource> m_backBuffers[FRAME_COUNT];
  rive::rcp<rive::gpu::RenderTarget> m_riveRenderTargets[FRAME_COUNT];
  ComPtr<ID3D12Fence> m_fence;
  HANDLE m_fenceEvent = nullptr;
  uint64_t m_fenceValue = 0;
  uint64_t m_fenceValues[FRAME_COUNT] = {};
  uint32_t m_frameIndex = 0;
  std::unique_ptr<D3D12Frame> m_currentFrame;
  DxgiFrameLatency m_latency;
  DxgiPresentTimes m_presentTimes;
  // Recording reads the size from another thread while a resize writes it.
  std::atomic<uint32_t> m_width;
  std::atomic<uint32_t> m_height;
};

// --------------------------------------------------------------------------
// D3D12GraphicsContext implementation
// --------------------------------------------------------------------------
D3D12GraphicsContext::D3D12GraphicsContext(
    ComPtr<ID3D12Device> device,
    ComPtr<ID3D12CommandQueue> queue,
    ComPtr<IDXGIFactory4> factory)
    : m_device(std::move(device))
    , m_commandQueue(std::move(queue))
    , m_dxgiFactory(std::move(factory))
{
  VERIFY_OK(m_device->CreateFence(
      0,
      D3D12_FENCE_FLAG_NONE,
      IID_PPV_ARGS(m_submissionFence.GetAddressOf())));

  // MakeContext needs a command list to construct static buffers. Create a
  // transient direct allocator + list, run MakeContext, then close and
  // execute it so the uploads land before any rendering.
  ComPtr<ID3D12CommandAllocator> initAllocator;
  m_device->CreateCommandAllocator(
      D3D12_COMMAND_LIST_TYPE_DIRECT,
      IID_PPV_ARGS(initAllocator.GetAddressOf()));
  ComPtr<ID3D12GraphicsCommandList> initCmdList;
  m_device->CreateCommandList(
      0,
      D3D12_COMMAND_LIST_TYPE_DIRECT,
      initAllocator.Get(),
      nullptr,
      IID_PPV_ARGS(initCmdList.GetAddressOf()));

  rive::gpu::D3DContextOptions options;
  m_renderContext = rive::gpu::RenderContextD3D12Impl::MakeContext(
      m_device,
      initCmdList.Get(),
      options);
  m_renderContext->static_impl_cast<rive::gpu::RenderContextD3D12Impl>()
      ->setCommandQueue(m_commandQueue.Get());

  initCmdList->Close();
  ID3D12CommandList* lists[] = {initCmdList.Get()};
  m_commandQueue->ExecuteCommandLists(1, lists);

  // Wait for the init work to complete before destroying the transient
  // allocator/list.
  ComPtr<ID3D12Fence> initFence;
  m_device->CreateFence(
      0,
      D3D12_FENCE_FLAG_NONE,
      IID_PPV_ARGS(initFence.GetAddressOf()));
  m_commandQueue->Signal(initFence.Get(), 1);
  if (initFence->GetCompletedValue() < 1)
  {
    HANDLE ev = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    initFence->SetEventOnCompletion(1, ev);
    WaitForSingleObject(ev, INFINITE);
    CloseHandle(ev);
  }
}

std::unique_ptr<Window> D3D12GraphicsContext::createWindow(const WindowDesc&)
{
  return nullptr;
}

std::unique_ptr<Window> D3D12GraphicsContext::createWindowWithHWND(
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
  swapDesc.BufferCount = FRAME_COUNT;
  swapDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  swapDesc.Flags = DxgiFrameLatency::kSwapChainFlags;

  ComPtr<IDXGISwapChain1> swapChain1;
  m_dxgiFactory->CreateSwapChainForHwnd(
      m_commandQueue.Get(),
      hwnd,
      &swapDesc,
      nullptr,
      nullptr,
      swapChain1.GetAddressOf());
  // Disable Alt+Enter fullscreen.
  m_dxgiFactory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);

  ComPtr<IDXGISwapChain3> swapChain3;
  swapChain1.As(&swapChain3);

  return std::make_unique<D3D12Window>(
      hwnd,
      this,
      std::move(swapChain3),
      width,
      height);
}

} // namespace evi

std::unique_ptr<evi::GraphicsContext> evi_make_d3d12_context()
{
  ComPtr<IDXGIFactory4> factory;
  UINT dxgiFlags = 0;
#if defined(_DEBUG) || defined(DEBUG)
  ComPtr<ID3D12Debug> debug;
  if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(debug.GetAddressOf()))))
  {
    debug->EnableDebugLayer();
    dxgiFlags = DXGI_CREATE_FACTORY_DEBUG;
  }
#endif
  CreateDXGIFactory2(dxgiFlags, IID_PPV_ARGS(factory.GetAddressOf()));

  ComPtr<ID3D12Device> device;
  HRESULT hr = D3D12CreateDevice(
      nullptr,
      D3D_FEATURE_LEVEL_11_0,
      IID_PPV_ARGS(device.GetAddressOf()));
  if (FAILED(hr))
  {
    fprintf(stderr, "D3D12CreateDevice failed: 0x%08lx\n", hr);
    return nullptr;
  }

  D3D12_COMMAND_QUEUE_DESC queueDesc = {};
  queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
  ComPtr<ID3D12CommandQueue> queue;
  device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(queue.GetAddressOf()));

  return std::make_unique<evi::D3D12GraphicsContext>(
      std::move(device),
      std::move(queue),
      std::move(factory));
}

#endif // EVI_BACKEND_D3D12
