#if defined(EVI_BACKEND_D3D12)

#include "d3d12_frame.h"
#include "rive/renderer/d3d12/render_context_d3d12_impl.hpp"
#include "rive/renderer/d3d/d3d.hpp"

namespace evi
{

class OffscreenD3D12Window : public Window
{
public:
  OffscreenD3D12Window(
      D3D12GraphicsContext* gc,
      const OffscreenWindowDesc& desc)
      : m_gc(gc)
      , m_width(desc.width)
      , m_height(desc.height)
  {
    auto* device = gc->device();

    // Render target texture (DEFAULT heap).
    D3D12_HEAP_PROPERTIES rtHeap = {};
    rtHeap.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC rtDesc = {};
    rtDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rtDesc.Width = m_width;
    rtDesc.Height = m_height;
    rtDesc.DepthOrArraySize = 1;
    rtDesc.MipLevels = 1;
    rtDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    rtDesc.SampleDesc.Count = 1;
    rtDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    rtDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET |
                   D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

    device->CreateCommittedResource(
        &rtHeap,
        D3D12_HEAP_FLAG_NONE,
        &rtDesc,
        D3D12_RESOURCE_STATE_COMMON,
        nullptr,
        IID_PPV_ARGS(m_rtTexture.GetAddressOf()));

    // Compute footprint for readback buffer sizing.
    device->GetCopyableFootprints(
        &rtDesc,
        0,
        1,
        0,
        &m_rtFootprint,
        nullptr,
        nullptr,
        &m_readbackBufferBytes);

    // Readback buffer (READBACK heap).
    D3D12_HEAP_PROPERTIES rbHeap = {};
    rbHeap.Type = D3D12_HEAP_TYPE_READBACK;

    D3D12_RESOURCE_DESC rbDesc = {};
    rbDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rbDesc.Width = m_readbackBufferBytes;
    rbDesc.Height = 1;
    rbDesc.DepthOrArraySize = 1;
    rbDesc.MipLevels = 1;
    rbDesc.Format = DXGI_FORMAT_UNKNOWN;
    rbDesc.SampleDesc.Count = 1;
    rbDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rbDesc.Flags = D3D12_RESOURCE_FLAG_NONE;

    device->CreateCommittedResource(
        &rbHeap,
        D3D12_HEAP_FLAG_NONE,
        &rbDesc,
        D3D12_RESOURCE_STATE_COPY_DEST,
        nullptr,
        IID_PPV_ARGS(m_readbackBuffer.GetAddressOf()));

    // Command allocator + list for Rive rendering.
    device->CreateCommandAllocator(
        D3D12_COMMAND_LIST_TYPE_DIRECT,
        IID_PPV_ARGS(m_cmdAllocator.GetAddressOf()));
    device->CreateCommandList(
        0,
        D3D12_COMMAND_LIST_TYPE_DIRECT,
        m_cmdAllocator.Get(),
        nullptr,
        IID_PPV_ARGS(m_cmdList.GetAddressOf()));
    m_cmdList->Close();

    // Fence for CPU sync on readback.
    device->CreateFence(
        0,
        D3D12_FENCE_FLAG_NONE,
        IID_PPV_ARGS(m_fence.GetAddressOf()));
    m_fenceEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);

    // Rive render target bound to the RT texture.
    auto* impl = m_gc->renderContext()
                     ->static_impl_cast<rive::gpu::RenderContextD3D12Impl>();
    m_riveRenderTarget = impl->makeRenderTarget(m_width, m_height);
    static_cast<rive::gpu::RenderTargetD3D12*>(m_riveRenderTarget.get())
        ->setTargetTexture(m_rtTexture);
  }

  ~OffscreenD3D12Window() override
  {
    waitForGpu();
    if (m_fenceEvent)
      CloseHandle(m_fenceEvent);
  }

  bool isOffscreen() const override { return true; }
  TargetFormat targetFormat() const override { return {true, false}; }
  uint32_t width() const override { return m_width; }
  uint32_t height() const override { return m_height; }

  Frame* beginFrame() override
  {
    waitForGpu();
    m_cmdAllocator->Reset();
    m_cmdList->Reset(m_cmdAllocator.Get(), nullptr);
    m_currentFrame = std::make_unique<D3D12Frame>(
        m_gc,
        m_riveRenderTarget,
        m_cmdList.Get(),
        m_width,
        m_height);
    return m_currentFrame.get();
  }

  void endFrame(Frame* frame) override
  {
    auto* d3dFrame = static_cast<D3D12Frame*>(frame);

    // Shared with the on-screen windows: same queue, same resource
    // manager, so this submission has to take its place in the same
    // ordering or a swap-chain flush could recycle what it still reads.
    m_gc->renderContext()->flush(
        {.renderTarget = d3dFrame->renderTarget(),
         .externalCommandBuffer = d3dFrame->riveCommandBuffer(),
         .currentFrameNumber = d3dFrame->submission(),
         .safeFrameNumber = d3dFrame->safeSubmission()});

    // NOTE: Ore clobbered descriptor heaps and root signature on the CL.
    // Our only post-flush work is a copy (doesn't need either), so the
    // rebind isn't required here.

    // Transition RT → copy source, then copy to readback buffer.
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = m_rtTexture.Get();
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    m_cmdList->ResourceBarrier(1, &barrier);

    D3D12_TEXTURE_COPY_LOCATION srcLoc = {};
    srcLoc.pResource = m_rtTexture.Get();
    srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    srcLoc.SubresourceIndex = 0;

    D3D12_TEXTURE_COPY_LOCATION dstLoc = {};
    dstLoc.pResource = m_readbackBuffer.Get();
    dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dstLoc.PlacedFootprint = m_rtFootprint;

    m_cmdList->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

    // Transition RT back to common so it can be rendered into next frame.
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
    m_cmdList->ResourceBarrier(1, &barrier);

    m_cmdList->Close();
    ID3D12CommandList* lists[] = {m_cmdList.Get()};
    m_gc->commandQueue()->ExecuteCommandLists(1, lists);
    m_gc->signalSubmission(d3dFrame->submission());

    ++m_fenceValue;
    m_gc->commandQueue()->Signal(m_fence.Get(), m_fenceValue);
    m_readbackPending = true;
    m_currentFrame.reset();
  }

  bool readPixels(uint8_t* dst, size_t dstSize) override
  {
    if (!m_readbackPending || dstSize < requiredReadbackBytes())
      return false;

    waitForGpu();

    D3D12_RANGE readRange = {0, size_t(m_readbackBufferBytes)};
    void* mapped = nullptr;
    if (FAILED(m_readbackBuffer->Map(0, &readRange, &mapped)))
      return false;

    const uint8_t* src = static_cast<const uint8_t*>(mapped);
    const uint32_t dstRowBytes = m_width * 4;
    const uint32_t srcRowPitch = m_rtFootprint.Footprint.RowPitch;
    for (uint32_t y = 0; y < m_height; ++y)
    {
      memcpy(dst + y * dstRowBytes, src + y * srcRowPitch, dstRowBytes);
    }

    D3D12_RANGE writeRange = {0, 0};
    m_readbackBuffer->Unmap(0, &writeRange);
    return true;
  }

  size_t requiredReadbackBytes() const override
  {
    return size_t(m_width) * m_height * 4;
  }

private:
  void waitForGpu()
  {
    if (m_fenceValue == 0)
      return;
    if (m_fence->GetCompletedValue() < m_fenceValue)
    {
      m_fence->SetEventOnCompletion(m_fenceValue, m_fenceEvent);
      WaitForSingleObject(m_fenceEvent, INFINITE);
    }
  }

  D3D12GraphicsContext* m_gc;
  ComPtr<ID3D12Resource> m_rtTexture;
  ComPtr<ID3D12Resource> m_readbackBuffer;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT m_rtFootprint = {};
  UINT64 m_readbackBufferBytes = 0;
  ComPtr<ID3D12CommandAllocator> m_cmdAllocator;
  ComPtr<ID3D12GraphicsCommandList> m_cmdList;
  ComPtr<ID3D12Fence> m_fence;
  HANDLE m_fenceEvent = nullptr;
  uint64_t m_fenceValue = 0;
  rive::rcp<rive::gpu::RenderTarget> m_riveRenderTarget;
  std::unique_ptr<D3D12Frame> m_currentFrame;
  uint32_t m_width;
  uint32_t m_height;
  bool m_readbackPending = false;
};

std::unique_ptr<Window> D3D12GraphicsContext::createOffscreenWindow(
    const OffscreenWindowDesc& desc)
{
  return std::make_unique<OffscreenD3D12Window>(this, desc);
}

} // namespace evi

#endif // EVI_BACKEND_D3D12
