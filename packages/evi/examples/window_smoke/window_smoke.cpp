#include "evi/app.hpp"
#include "evi/clipboard.hpp"

#include <cstdio>
#include <optional>

// Opens a window and clears it, so CI can prove the platform layer on a
// virtual display without depending on what the runner's GL can compile.
// drag_test.py and drag_test.ps1 read what it prints.
class WindowSmoke : public evi::App
{
public:
  void onCreate(evi::GraphicsContext* gc, evi::Window* window) override
  {
    App::onCreate(gc, window);
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    window->setTitle("evi smoke");
    std::printf(
        "window %ux%u @%.2fx\n",
        window->width(),
        window->height(),
        window->dpiScale());
  }

  // Only the right half takes files, so a refusal can be tried too.
  bool acceptsFileDrop(evi::Window* window, float x, float) override
  {
    const bool accepts = x * window->dpiScale() >= window->width() / 2;
    if (m_accepts != accepts)
    {
      m_accepts = accepts;
      std::printf(accepts ? "accepts\n" : "refuses\n");
    }
    return accepts;
  }

  void onFileDrop(evi::Window*, const evi::FileDropEvent& event) override
  {
    std::printf("drop %.0f %.0f %s\n", event.x, event.y, event.filename);
  }

  void onFileDragEnd(evi::Window*) override
  {
    m_accepts.reset();
    std::printf("drag end\n");
  }

  void onKeyDown(evi::Window*, const evi::KeyboardEvent& event) override
  {
    if (event.key == evi::KeyCode::V)
    {
      std::printf("pasted %zu\n", evi::clipboardText().size());
    }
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

private:
  std::optional<bool> m_accepts;
};

EVI_APP(WindowSmoke)
