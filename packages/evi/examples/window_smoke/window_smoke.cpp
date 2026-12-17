#include "evi/app.hpp"

#include <cstdio>

// Opens a window and clears it, so CI can prove the platform layer on a
// virtual display without depending on what the runner's GL can compile.
class WindowSmoke : public evi::App
{
public:
  void onCreate(evi::GraphicsContext* gc, evi::Window* window) override
  {
    App::onCreate(gc, window);
    std::printf(
        "window %ux%u @%.2fx\n",
        window->width(),
        window->height(),
        window->dpiScale());
  }

  void onDraw(evi::Window* window, evi::Frame* frame, double) override
  {
    if (frame == nullptr)
    {
      return;
    }
    graphics()->renderContext()->beginFrame({
        .renderTargetWidth = frame->width(),
        .renderTargetHeight = frame->height(),
        .loadAction = rive::gpu::LoadAction::clear,
        .clearColor = 0xFF335577,
    });
  }
};

EVI_APP(WindowSmoke)
