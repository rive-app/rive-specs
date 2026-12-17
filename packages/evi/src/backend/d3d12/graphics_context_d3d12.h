#ifndef _EVI_GRAPHICS_CONTEXT_D3D12_H_
#define _EVI_GRAPHICS_CONTEXT_D3D12_H_

#if defined(EVI_BACKEND_D3D12)

#include "evi/graphics_context.hpp"
#include <d3d12.h>
#include <dxgi1_4.h>
#include <memory>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace evi
{

class D3D12GraphicsContext : public GraphicsContext
{
public:
  D3D12GraphicsContext(
      ComPtr<ID3D12Device> device,
      ComPtr<ID3D12CommandQueue> queue,
      ComPtr<IDXGIFactory4> factory);

  Backend backend() const override { return Backend::D3D12; }

  std::unique_ptr<Window> createWindow(const WindowDesc& desc) override;
  std::unique_ptr<Window> createOffscreenWindow(
      const OffscreenWindowDesc& desc) override;

  std::unique_ptr<Window> createWindowWithHWND(
      HWND hwnd,
      uint32_t width,
      uint32_t height);

  ID3D12Device* device() const { return m_device.Get(); }
  ID3D12CommandQueue* commandQueue() const { return m_commandQueue.Get(); }
  IDXGIFactory4* dxgiFactory() const { return m_dxgiFactory.Get(); }

  // Resource lifetime tracking for the render context's resource manager,
  // which every window on this context shares. It must count submissions,
  // not frames of any one window: an offscreen capture and the swap chain
  // both submit here, so a number taken from either one's private fence
  // would mark the other's in-flight work safe to recycle.
  //
  // One queue means one order, so a single fence describes all of it.
  // A window frame reserves its number when it opens, flushes with it, and
  // signals it after ExecuteCommandLists.
  uint64_t reserveSubmission() { return ++m_submissionNumber; }

  uint64_t completedSubmission() const
  {
    // A removed device reports UINT64_MAX; clamp so the caller cannot
    // hand the manager a 'safe' number ahead of anything reserved.
    const uint64_t completed = m_submissionFence->GetCompletedValue();
    return completed < m_submissionNumber ? completed : m_submissionNumber;
  }

  void signalSubmission(uint64_t submission)
  {
    m_commandQueue->Signal(m_submissionFence.Get(), submission);
  }

private:
  ComPtr<ID3D12Device> m_device;
  ComPtr<ID3D12CommandQueue> m_commandQueue;
  ComPtr<IDXGIFactory4> m_dxgiFactory;
  ComPtr<ID3D12Fence> m_submissionFence;
  uint64_t m_submissionNumber = 0;
};

} // namespace evi

#endif // EVI_BACKEND_D3D12
#endif
