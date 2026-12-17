#include "evi/window.hpp"
#include "rive/renderer/rive_renderer.hpp"

namespace evi
{

Frame::Frame() = default;
Frame::~Frame() = default;

rive::Renderer* Frame::beginRiveFrame(
    rive::gpu::RenderContext* rc,
    uint32_t clearColor,
    RenderMode mode)
{
  if (rc == nullptr)
  {
    return nullptr;
  }
  rive::gpu::RenderContext::FrameDescriptor frame{
      .renderTargetWidth = width(),
      .renderTargetHeight = height(),
      .loadAction = rive::gpu::LoadAction::clear,
      .clearColor = clearColor,
  };
  switch (mode)
  {
    case RenderMode::Default:
      break;
    case RenderMode::Atomics:
      frame.disableRasterOrdering = true;
      break;
    case RenderMode::Clockwise:
      frame.clockwiseFillOverride = true;
      break;
    case RenderMode::MSAA:
      frame.msaaSampleCount = 4;
      break;
    case RenderMode::Inkbleed:
      frame.enableInkbleed = true;
      break;
  }
  rc->beginFrame(frame);
  m_riveRenderer = std::make_unique<rive::RiveRenderer>(rc);
  return m_riveRenderer.get();
}

} // namespace evi
