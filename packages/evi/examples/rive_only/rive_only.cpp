#include "evi/app.hpp"
#include "rive/renderer/rive_renderer.hpp"
#include "rive/math/raw_path.hpp"

using namespace rive;
using namespace evi;

class RiveOnly : public evi::App
{
public:
  void onCreate(GraphicsContext* gc, Window* primaryWindow) override
  {
    App::onCreate(gc, primaryWindow);
  }

  void onDraw(Window* window, Frame* frame, double elapsed) override
  {
    if (frame == nullptr)
    {
      // No drawable this tick; the app still gets to advance state.
      return;
    }
    auto* rc = graphics()->renderContext();

    rc->beginFrame({
        .renderTargetWidth = frame->width(),
        .renderTargetHeight = frame->height(),
        .loadAction = gpu::LoadAction::clear,
        .clearColor = 0xFF335577,
    });

    auto renderer = std::make_unique<RiveRenderer>(rc);
    auto path = rc->makeEmptyRenderPath();
    auto paint = rc->makeRenderPaint();
    RawPath rawPath;
    rawPath.addOval(AABB(50, 50, 250, 250));
    path->addRawPath(rawPath);
    renderer->drawPath(path.get(), paint.get());

    // Don't call rc->flush() — Window::endFrame() owns the flush
    // so it can control the command buffer lifecycle.
  }
};

EVI_APP(RiveOnly);
