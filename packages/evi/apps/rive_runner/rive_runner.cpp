#include "evi/app.hpp"
#include "evi/screenshot.hpp"
#include "rive/file.hpp"
#include "rive/artboard.hpp"
#include "rive/animation/linear_animation_instance.hpp"
#include "rive/animation/state_machine_instance.hpp"
#include "rive/renderer/rive_renderer.hpp"
#ifdef WITH_RIVE_SCRIPTING
#include "rive/lua/scripting_vm.hpp"
#include "rive/lua/rive_lua_libs.hpp"
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

using namespace evi;
using namespace rive;

class RiveRunner : public App
{
public:
  bool onArgs(Span<const char*> args) override
  {
    for (size_t i = 0; i < args.size(); ++i)
    {
      if (strncmp(args[i], "--riv=", 6) == 0)
      {
        m_rivPath = args[i] + 6;
      }
      else if (strcmp(args[i], "--headless") == 0)
      {
        m_headless = true;
      }
      else if (strncmp(args[i], "--out-dir=", 10) == 0)
      {
        m_outDir = args[i] + 10;
      }
      else if (strncmp(args[i], "--frames=", 9) == 0)
      {
        m_frameCount = static_cast<uint32_t>(atoi(args[i] + 9));
      }
      else if (strncmp(args[i], "--fps=", 6) == 0)
      {
        m_fps = static_cast<float>(atof(args[i] + 6));
      }
      else if (strncmp(args[i], "--viewport=", 11) == 0)
      {
        if (sscanf(args[i] + 11, "%ux%u", &m_vpWidth, &m_vpHeight) != 2)
        {
          fprintf(stderr, "Invalid viewport: %s\n", args[i]);
          return false;
        }
      }
      else if (strncmp(args[i], "--rivs-dir=", 11) == 0)
      {
        m_rivsDir = args[i] + 11;
      }
      else if (strcmp(args[i], "--help") == 0)
      {
        printf("rive_runner flags:\n"
               "  --riv=<path>          single .riv file\n"
               "  --rivs-dir=<path>     batch-render every .riv in dir\n"
               "                        (each riv gets N sequential PNGs;"
               " implies --headless)\n"
               "  --headless            render offscreen, emit PNGs\n"
               "  --out-dir=<path>      output directory for PNGs\n"
               "  --frames=<N>          frames per riv (default 15)\n"
               "  --fps=<F>             playback fps (default 60)\n"
               "  --viewport=WxH        viewport size (default 512x512)\n");
        return false; // Exit after help.
      }
    }

    if (!m_rivsDir.empty())
    {
      // Batch mode implies headless; frame sequence args don't apply.
      m_headless = true;
    }
    if (m_headless && m_rivPath.empty() && m_rivsDir.empty())
    {
      fprintf(
          stderr,
          "rive_runner --headless requires --riv=<path> or "
          "--rivs-dir=<path>\n");
      return false;
    }
    return true;
  }

  void onCreate(GraphicsContext* gc, Window* primaryWindow) override
  {
    App::onCreate(gc, primaryWindow);

    // In batch mode, per-riv loading happens inside runBatch.
    if (!m_rivPath.empty() && m_rivsDir.empty())
    {
      loadRiv();
    }
  }

  void onDraw(Window* window, Frame* frame, double elapsed) override
  {
    auto* rc = graphics()->renderContext();

    if (m_headless && !m_headlessDone && !m_rivsDir.empty())
    {
      runBatch(window);
      return;
    }

    if (m_headless && !m_headlessDone && m_artboard)
    {
      // Headless mode: frame==nullptr signals "go" from the platform.
      // The app drives its own beginFrame/endFrame loop.
      runHeadless(window);
      return;
    }

    if (!frame)
      return; // Headless done or no frame to draw.

    // Scripted drawCanvas() pre-pass before the Rive renderer consumes
    // the canvas texture. See renderFrameSequence for the headless
    // analogue — same reason.
    if (m_artboard)
    {
      advanceOne(elapsed);
      if (graphics()->oreContextPtr() != nullptr)
      {
        graphics()->beginOreFrame(frame);
        m_artboard->drawCanvases();
        graphics()->endOreFrame();
      }
    }

    // Interactive mode: draw current frame. Don't call rc->flush() —
    // Window::endFrame() owns the flush.
    rc->beginFrame({
        .renderTargetWidth = frame->width(),
        .renderTargetHeight = frame->height(),
        .loadAction = gpu::LoadAction::clear,
        .clearColor = 0xFF222222,
    });

    if (m_artboard)
    {
      auto renderer = std::make_unique<RiveRenderer>(rc);
      auto viewTransform = computeAlignment(
          Fit::contain,
          Alignment::center,
          AABB(0, 0, (float)frame->width(), (float)frame->height()),
          m_artboard->bounds());
      renderer->transform(viewTransform);
      m_artboard->draw(renderer.get());
    }
  }

  void onFileDrop(Window* window, const FileDropEvent& event) override
  {
    m_rivPath = event.filename;
    loadRiv();
  }

private:
  void loadRiv()
  {
    std::ifstream file(m_rivPath, std::ios::binary | std::ios::ate);
    if (!file.is_open())
    {
      fprintf(stderr, "Failed to open: %s\n", m_rivPath.c_str());
      return;
    }
    auto size = file.tellg();
    file.seekg(0, std::ios::beg);
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    file.read(reinterpret_cast<char*>(bytes.data()), size);

    auto result = File::import(
        Span<const uint8_t>(bytes.data(), bytes.size()),
        graphics()->factory());
    if (result == nullptr)
    {
      fprintf(stderr, "Failed to import .riv: %s\n", m_rivPath.c_str());
      return;
    }

    m_file = std::move(result);

#ifdef WITH_RIVE_SCRIPTING
    // Wire the RenderContext into the ScriptingContext so Lua scripts
    // that call context:gpuCanvas() can reach the GPU. The context
    // resolves the Ore context itself via Factory::ore().
    if (auto* vm = m_file->scriptingVM())
    {
      if (auto* ctx = vm->context())
      {
        ctx->setRenderContext(graphics()->renderContext());
      }
    }
#endif

    m_artboard = m_file->artboardDefault();
    if (m_artboard)
    {
      m_sm = m_artboard->defaultStateMachine();
      if (!m_sm && m_artboard->animationCount() > 0)
      {
        m_animation = m_artboard->animationAt(0);
      }
    }
    fprintf(
        stderr,
        "Loaded: %s (sm=%s, anim=%s)\n",
        m_rivPath.c_str(),
        m_sm ? "yes" : "no",
        m_animation ? m_animation->name().c_str() : "none");
  }

  // Output files are named "<stem>.NNN.png" so the runtime-tests diff
  // tooling keys candidates to goldens by filename.
  void renderFrameSequence(Window* window, const std::string& stem)
  {
    if (!window->isOffscreen())
    {
      fprintf(stderr, "renderFrameSequence requires an offscreen window\n");
      return;
    }

    auto* rc = graphics()->renderContext();
    const float dt = 1.0f / m_fps;

    for (uint32_t i = 0; i < m_frameCount; ++i)
    {
      // Frame 0: advance(0) to "wake up" the scene; later frames step
      // by dt. Matches runtime tests/goldens convention.
      advanceOne(i == 0 ? 0.0f : dt);

      auto* frame = window->beginFrame();
      if (!frame)
        break;

      rc->beginFrame({
          .renderTargetWidth = frame->width(),
          .renderTargetHeight = frame->height(),
          .loadAction = gpu::LoadAction::clear,
          .clearColor = 0xFFFFFFFF,
      });

      // Canvases paint before the Rive renderer draws, or scripted
      // scenes render as their background clear.
      if (graphics()->oreContextPtr() != nullptr)
      {
        graphics()->beginOreFrame(frame);
        m_artboard->drawCanvases();
        graphics()->endOreFrame();
      }

      auto renderer = std::make_unique<RiveRenderer>(rc);
      auto viewTransform = computeAlignment(
          Fit::cover,
          Alignment::center,
          AABB(0, 0, (float)frame->width(), (float)frame->height()),
          m_artboard->bounds());
      renderer->transform(viewTransform);
      m_artboard->draw(renderer.get());

      window->endFrame(frame);

      size_t bytes = window->requiredReadbackBytes();
      std::vector<uint8_t> pixels(bytes);
      if (!window->readPixels(pixels.data(), bytes))
        continue;

      char suffix[16];
      snprintf(suffix, sizeof(suffix), ".%03u.png", i);
      std::string path = m_outDir + "/" + stem + suffix;
      if (writePNG(
              path.c_str(),
              pixels.data(),
              window->width(),
              window->height()))
      {
        fprintf(
            stderr,
            "Wrote %s (%ux%u)\n",
            path.c_str(),
            window->width(),
            window->height());
      }
      else
      {
        fprintf(stderr, "Failed to write: %s\n", path.c_str());
      }
    }
  }

  void runHeadless(Window* window)
  {
    std::filesystem::path p(m_rivPath);
    renderFrameSequence(window, p.stem().string());
    fprintf(
        stderr,
        "Rendered %u frames to %s\n",
        m_frameCount,
        m_outDir.c_str());
    m_headlessDone = true;
  }

  // Batch mode: walk --rivs-dir and run the same frame-sequence loop per
  // riv, reusing the App + offscreen Window across rivs (reset artboard /
  // state machine per file). Each riv produces <stem>.000.png through
  // <stem>.NNN.png where NNN = --frames-1.
  void runBatch(Window* window)
  {
    if (!window->isOffscreen())
    {
      fprintf(stderr, "runBatch requires an offscreen window\n");
      return;
    }

    namespace fs = std::filesystem;
    std::vector<fs::path> rivs;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(m_rivsDir, ec))
    {
      if (entry.is_regular_file() && entry.path().extension() == ".riv")
        rivs.push_back(entry.path());
    }
    if (ec)
    {
      fprintf(
          stderr,
          "rivs-dir iteration failed: %s (%s)\n",
          m_rivsDir.c_str(),
          ec.message().c_str());
      m_headlessDone = true;
      return;
    }
    std::sort(rivs.begin(), rivs.end());

    for (const auto& rivPath : rivs)
    {
      m_rivPath = rivPath.string();
      loadRiv();
      if (!m_artboard)
      {
        fprintf(stderr, "skipping (no artboard): %s\n", rivPath.c_str());
        continue;
      }
      renderFrameSequence(window, rivPath.stem().string());
    }

    fprintf(
        stderr,
        "Batch rendered %zu rivs × %u frames to %s\n",
        rivs.size(),
        m_frameCount,
        m_outDir.c_str());

    m_headlessDone = true;
  }

  std::string m_rivPath;
  std::string m_rivsDir;
  std::string m_outDir = "./rive_runner_out";
  bool m_headless = false;
  bool m_headlessDone = false;
  uint32_t m_frameCount = 15;
  float m_fps = 60.0f;
  uint32_t m_vpWidth = 512;
  uint32_t m_vpHeight = 512;
  void advanceOne(float dt)
  {
    if (m_sm)
    {
      m_sm->advanceAndApply(dt);
    }
    else if (m_animation)
    {
      m_animation->advanceAndApply(dt);
    }
    else
    {
      m_artboard->advance(dt);
    }
  }

  rcp<File> m_file;
  std::unique_ptr<ArtboardInstance> m_artboard;
  std::unique_ptr<StateMachineInstance> m_sm;
  std::unique_ptr<LinearAnimationInstance> m_animation;
};

EVI_APP(RiveRunner);
