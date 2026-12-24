#ifndef _EVI_D3D12_FRAME_H_
#define _EVI_D3D12_FRAME_H_

// Internal header shared by the D3D12 swap chain and offscreen windows.

#if defined(EVI_BACKEND_D3D12)

#include "graphics_context_d3d12.h"
#include "rive/renderer/d3d12/render_context_d3d12_impl.hpp"
#include <functional>

namespace evi
{

class D3D12Frame : public Frame
{
public:
  D3D12Frame(
      D3D12GraphicsContext* gc,
      rive::rcp<rive::gpu::RenderTarget> rt,
      ID3D12GraphicsCommandList* cmdList,
      uint32_t w,
      uint32_t h)
      : m_gc(gc)
      , m_renderTarget(std::move(rt))
      , m_cmdList(cmdList)
      , m_riveCmdLists{nullptr, cmdList}
      , m_submission(gc->reserveSubmission())
      , m_width(w)
      , m_height(h)
  {}

  rive::gpu::RenderTarget* renderTarget() override
  {
    return m_renderTarget.get();
  }
  uint32_t width() const override { return m_width; }
  uint32_t height() const override { return m_height; }

  ID3D12GraphicsCommandList* cmdList() const { return m_cmdList; }

  /// The submission this frame's list becomes; the window signals it after
  /// ExecuteCommandLists.
  uint64_t submission() const { return m_submission; }
  uint64_t safeSubmission() const { return m_gc->completedSubmission(); }

  OreFrame oreFrame() const override
  {
    return {
        .commandBuffer = m_cmdList,
        .currentFrameNumber = m_submission,
        .safeFrameNumber = safeSubmission()};
  }

  // Null copy list: the impl records copies on the direct list too.
  void* riveCommandBuffer() override { return &m_riveCmdLists; }

  void onPresented(std::function<void(double)> handler) override
  {
    m_presented = std::move(handler);
  }
  std::function<void(double)> takePresented() { return std::move(m_presented); }

private:
  D3D12GraphicsContext* m_gc;
  rive::rcp<rive::gpu::RenderTarget> m_renderTarget;
  ID3D12GraphicsCommandList* m_cmdList;
  rive::gpu::RenderContextD3D12Impl::CommandLists m_riveCmdLists;
  uint64_t m_submission;
  uint32_t m_width;
  uint32_t m_height;
  std::function<void(double)> m_presented;
};

} // namespace evi

#endif // EVI_BACKEND_D3D12
#endif
