#ifdef RIVE_CANVAS

#include "rive_cli/player/deferred_display.hpp"
#include "rive_cli/player/latency_probe.hpp"
#include "simulated_xr.hpp"

#include "evi/deferred_presenter.hpp"
#include "evi/graphics_context.hpp"
#include "evi/host_time.hpp"
#include "evi/window.hpp"
#include "rive/renderer/cmd/deferred_host.hpp"
#include "rive/renderer/cmd/deferred_replayer.hpp"
#include "rive/renderer/cmd/deferred_session.hpp"
#include "rive/renderer/cmd/stream_splice.hpp"
#include "rive/renderer/cmd/threaded_scene.hpp"
#include "rive/renderer/render_context.hpp"
#include "rive/renderer/render_canvas.hpp"
#include "rive/renderer/render_context_impl.hpp"
#include "rive/renderer/rive_renderer.hpp"
#include "rive/renderer/scoped_autorelease_pool.hpp"
#include "rive/xr/xr_host.hpp"

#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <utility>
#include <vector>
#include <thread>

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

namespace rive::cli
{
namespace
{

XRPresenter* g_presenter = nullptr;

// Recorded frames the producer may run ahead of the render thread. Beyond
// this the producer blocks, which is the back-pressure that keeps latency
// bounded. RIVE_DEFERRED_QUEUE_DEPTH overrides it, for measuring.
constexpr size_t kMaxQueuedFrames = 2;
// A headset's frame is recorded for one display time, so a second waiting
// behind it would only show late.
constexpr size_t kMaxQueuedHeadsetFrames = 1;

size_t maxQueuedFrames()
{
  if (const char* depth = getenv("RIVE_DEFERRED_QUEUE_DEPTH"))
  {
    long value = strtol(depth, nullptr, 10);
    if (value >= 1 && value <= 8)
    {
      return (size_t)value;
    }
  }
  return g_presenter != nullptr ? kMaxQueuedHeadsetFrames : kMaxQueuedFrames;
}

// Paced by default on Metal on macOS, the one place this has been measured:
// there it cuts pointer to screen from about 120 ms to about 55-60, and a
// heavy scene still holds 60 fps with the layer's third drawable. Not on
// iOS, whose windows report no refresh interval for SceneView to step by.
// RIVE_DEFERRED_PACED=0 or 1 overrides it either way. Never with a headset,
// whose runtime paces the recording itself.
bool pacedFor(evi::GraphicsContext* graphics)
{
  if (g_presenter != nullptr)
  {
    return false;
  }
  if (const char* paced = getenv("RIVE_DEFERRED_PACED"))
  {
    return strcmp(paced, "0") != 0;
  }
#if defined(__APPLE__) && TARGET_OS_IPHONE
  return false;
#else
  return graphics->backend() == evi::Backend::Metal;
#endif
}

// The frame's own command buffer and serials, so canvases skip a submit and
// wait of their own. Empty where the backend submits each flush itself.
gpu::RenderContext::FlushResources canvasFlushOf(evi::Frame* frame)
{
  if (frame == nullptr || frame->riveCommandBuffer() == nullptr)
  {
    return {};
  }
  const evi::OreFrame f = frame->oreFrame();
  return {
      .externalCommandBuffer = frame->riveCommandBuffer(),
      .currentFrameNumber = f.currentFrameNumber,
      .safeFrameNumber = f.safeFrameNumber};
}

// Nonzero means mixed factory recording or a replay bug.
void warnDroppedDraws(uint32_t dropped)
{
  static int drops = 0;
  if (dropped != 0 && drops < 16)
  {
    drops++;
    fprintf(
        stderr,
        "rive deferred: %u draws dropped (mixed "
        "factories or replay bug)\n",
        dropped);
  }
}

// How many views RIVE_XR_VIEWS asks the window to stand in for, none unset.
uint32_t simulatedViewCount()
{
  const char* views = getenv("RIVE_XR_VIEWS");
  long count = views != nullptr ? strtol(views, nullptr, 10) : 0;
  return count == 1 || count == 2 ? (uint32_t)count : 0;
}

// What the simulated headset shows for one recorded frame. Taken when the
// frame is recorded, since the render thread shows it later.
struct SimulatedFrame
{
  bool opaque = false;
  uint32_t viewCount = 0;
  XRViewState views[2];
  XRPanelState panel;
  cmd::XRPanelPointers pointers;
};

constexpr uint32_t kEyeSize = 1024;
constexpr ore::TextureFormat kEyeDepthFormat = ore::TextureFormat::depth32float;

// Stands in for a headset with passthrough: a head at standing height that
// looks slowly from side to side.
class SimulatedXRHost : public XRHost
{
public:
  explicit SimulatedXRHost(uint32_t viewCount) : m_viewCount(viewCount)
  {
    // RIVE_XR_POINTER=x,y or x,y,down puts the mouse there from the start,
    // for a picture taken with no one at the window.
    if (const char* pointer = getenv("RIVE_XR_POINTER"))
    {
      char pressed[8] = "";
      if (sscanf(pointer, "%f,%f,%7s", &m_pointer[0], &m_pointer[1], pressed) >=
          2)
      {
        m_select = strcmp(pressed, "down") == 0;
      }
    }
  }

  // The mouse stands in for a controller: `x` and `y` in window pixels.
  void setPointer(float x, float y)
  {
    m_pointer[0] = x;
    m_pointer[1] = y;
  }
  void setSelect(bool pressed) { m_select = pressed; }

  // `width` and `height` are of what shows the frame.
  void latch(float width, float height)
  {
    m_frameId++;
    m_time = evi::hostTime();
    m_latchedNearZ = nearZ();
    m_latchedFarZ = farZ();

    // It aims out of whichever eye it is over, and has no ray elsewhere.
    m_input = {};
    m_input.kind = XRInputState::Kind::controller;
    m_input.handedness = XRInputState::Handedness::right;
    m_input.select = m_select ? 1.0f : 0.0f;
    for (uint32_t i = 0; i < viewCount(); i++)
    {
      const EyeCell cell = eyeCell(width, height, m_viewCount, i);
      const float x = (m_pointer[0] - cell.x) / cell.size;
      const float y = (m_pointer[1] - cell.y) / cell.size;
      if (x >= 0 && x <= 1 && y >= 0 && y <= 1)
      {
        const Pose aim = sightThrough(view(i), x, y);
        m_input.hasAim = m_input.hasGrip = true;
        memcpy(m_input.aimPosition, aim.position, sizeof(aim.position));
        memcpy(
            m_input.aimOrientation,
            aim.orientation,
            sizeof(aim.orientation));
        memcpy(m_input.gripPosition, aim.position, sizeof(aim.position));
        memcpy(
            m_input.gripOrientation,
            aim.orientation,
            sizeof(aim.orientation));
        break;
      }
    }

    cmd::xrPlacePanel(panel(), *this, m_placement);
  }

  SimulatedFrame frame(float aspect) const
  {
    SimulatedFrame frame;
    frame.opaque = m_opaque;
    frame.viewCount = viewCount();
    for (uint32_t i = 0; i < frame.viewCount; i++)
    {
      frame.views[i] = view(i);
    }
    frame.panel = cmd::xrWorldPanel(*this, aspect);
    frame.pointers.latch(frame.panel, *this);
    return frame;
  }

  // A session starts after the file's init, as a real one starts some time
  // after load, and takes what scripts asked for. False when one is running.
  bool beginSession()
  {
    if (m_running)
    {
      return false;
    }
    m_running = true;
    m_placement = {};
    m_opaque = preferredBlendMode() == BlendMode::opaque;
    m_space = preferredSpace().value_or(Space::floor);
    return true;
  }

  void endSession()
  {
    m_running = false;
    m_opaque = false;
    m_space = Space::floor;
    clearPreferences();
  }

  SessionState sessionState() const override
  {
    return m_running ? SessionState::focused : SessionState::none;
  }
  BlendMode blendMode() const override
  {
    return m_opaque ? BlendMode::opaque : BlendMode::alphaBlend;
  }
  Space space() const override { return m_space; }
  uint32_t frameId() const override { return m_frameId; }
  double displayTime() const override { return m_time; }
  uint32_t viewCount() const override { return m_running ? m_viewCount : 0; }
  uint32_t eyeCount() const { return m_viewCount; }
  // Listed only while it points somewhere, as a real host lists a hand.
  uint32_t inputCount() const override
  {
    return m_running && m_input.hasAim ? 1 : 0;
  }
  XRInputState input(uint32_t) const override { return m_input; }

  XRViewState view(uint32_t index) const override
  {
    constexpr float kHalfEyeDistance = 0.032f;
    constexpr float kHalfFov = 0.7854f;
    const bool stereo = m_viewCount == 2;
    const float side = !stereo ? 0 : index == 0 ? -1.0f : 1.0f;
    const Pose head = this->head();
    const float fromHead[3] = {side * kHalfEyeDistance, 0, 0};
    XRViewState view;
    view.eye = !stereo      ? XRViewState::Eye::none
               : index == 0 ? XRViewState::Eye::left
                            : XRViewState::Eye::right;
    head.toParent(fromHead, view.position);
    memcpy(view.orientation, head.orientation, sizeof(view.orientation));
    view.fovLeft = view.fovDown = -kHalfFov;
    view.fovRight = view.fovUp = kHalfFov;
    view.nearZ = m_latchedNearZ;
    view.farZ = m_latchedFarZ;
    return view;
  }

private:
  float headHeight() const { return m_space == Space::floor ? 1.6f : 0; }
  Pose head() const
  {
    const float yaw = 0.5f * sinf((float)m_time * 0.4f);
    return {{0, headHeight(), 0}, {0, sinf(yaw * 0.5f), 0, cosf(yaw * 0.5f)}};
  }

  uint32_t m_viewCount;
  float m_pointer[2] = {-1, -1};
  bool m_select = false;
  XRInputState m_input;
  bool m_running = false;
  cmd::XRPanelPlacement m_placement;
  bool m_opaque = false;
  Space m_space = Space::floor;
  uint32_t m_frameId = 0;
  double m_time = 0;
  float m_latchedNearZ = 0.1f;
  float m_latchedFarZ = 1000;
};

// Has a headset open and close its own frame around the replay of ours.
struct HeadsetReplay
{
  HeadsetReplay()
  {
    if (g_presenter != nullptr)
    {
      g_presenter->beginReplay();
    }
  }
  ~HeadsetReplay()
  {
    if (g_presenter != nullptr)
    {
      g_presenter->endReplay();
    }
  }
};

// The images the simulated views draw into. Made on first use by whichever
// thread replays, since only it may reach the device.
struct EyeImages
{
  uint32_t count = 0;
  rcp<gpu::RenderCanvas> color[2];
  rcp<ore::TextureView> depth[2];
  // Both views as one image and its depth, where the device has multiview.
  // After a pass draws it each layer is copied to its view's own image.
  rcp<ore::TextureView> layers;
  rcp<ore::TextureView> layersDepth;
  // A bit for each view the last copy of the layers reached.
  uint32_t copied = 0;
  // The file's 2D content, and whether a frame has drawn it yet.
  rcp<gpu::RenderCanvas> panel;
  bool panelDrawn = false;
  // A bit for each view that has ever been drawn into.
  uint32_t everDrawn = 0;
  cmd::XRPanelMesh panelMesh;
  cmd::XRPanelCursor cursor;
  // An eye's square, and what shows behind a view: black or a gray room.
  rcp<RenderPath> square;
  rcp<RenderPaint> black;
  rcp<RenderPaint> room;

  gpu::RenderCanvas* ensurePanel(
      evi::GraphicsContext* graphics,
      uint32_t width,
      uint32_t height)
  {
    if (panel == nullptr || panel->width() != width ||
        panel->height() != height)
    {
      panel = graphics->renderContext()->makeRenderCanvas(width, height);
      panelDrawn = false;
    }
    return panel.get();
  }

  void ensureDrawing(Factory* factory)
  {
    if (square != nullptr)
    {
      return;
    }
    RawPath path;
    path.addRect({0, 0, (float)kEyeSize, (float)kEyeSize});
    square = factory->makeRenderPath(path, FillRule::nonZero);
    black = factory->makeRenderPaint();
    black->color(0xFF000000);
    room = factory->makeRenderPaint();
    room->color(0xFF5A6670);
  }

  bool ensure(evi::GraphicsContext* graphics, uint32_t slot)
  {
    if (slot >= count)
    {
      return false;
    }
    if (color[slot] == nullptr)
    {
      color[slot] = graphics->renderContext()->makeRenderCanvas(
          kEyeSize,
          kEyeSize);
    }
    auto* ore = static_cast<ore::Context*>(graphics->oreContextPtr());
    if (depth[slot] == nullptr && ore != nullptr)
    {
      ore::TextureDesc desc{};
      desc.width = kEyeSize;
      desc.height = kEyeSize;
      desc.format = kEyeDepthFormat;
      desc.renderTarget = true;
      desc.numMipmaps = 1;
      desc.label = "simulated_eye_depth";
      if (auto texture = ore->makeTexture(desc))
      {
        ore::TextureViewDesc view{};
        view.texture = texture.get();
        view.mipCount = 1;
        view.layerCount = 1;
        depth[slot] = ore->makeTextureView(view);
      }
    }
    return color[slot] != nullptr;
  }

  rcp<ore::TextureView> ensureLayers(
      evi::GraphicsContext* graphics,
      bool isDepth)
  {
    auto* ore = static_cast<ore::Context*>(graphics->oreContextPtr());
    rcp<ore::TextureView>& view = isDepth ? layersDepth : layers;
    if (view == nullptr && ore != nullptr && count == 2)
    {
      ore::TextureDesc desc{};
      desc.width = kEyeSize;
      desc.height = kEyeSize;
      desc.depthOrArrayLayers = count;
      desc.type = ore::TextureType::array2D;
      desc.format = isDepth ? kEyeDepthFormat : ore->canvasTargetFormat();
      desc.renderTarget = true;
      desc.numMipmaps = 1;
      desc.label = isDepth ? "simulated_eyes_depth" : "simulated_eyes";
      if (auto texture = ore->makeTexture(desc))
      {
        ore::TextureViewDesc viewDesc{};
        viewDesc.texture = texture.get();
        viewDesc.dimension = ore::TextureViewDimension::array2D;
        viewDesc.mipCount = 1;
        viewDesc.layerCount = count;
        view = ore->makeTextureView(viewDesc);
      }
    }
    return view;
  }
};

// Replays one deferred frame against the evi window. The runtime's
// HostFrameSink owns the ore brackets and canvas content; this only opens the
// platform screen frame and leaves it open for present(), which hands it back
// to Window::endFrame for the flush and the drawable present.
class WindowFrameSink : public cmd::HostFrameSink
{
public:
  WindowFrameSink(
      evi::GraphicsContext* graphics,
      evi::Window* window,
      bool replayOre,
      EyeImages* eyes,
      const SimulatedFrame& shown,
      XRPresenter* presenter,
      uint64_t target = 0,
      uint32_t clearColor = 0xFF1D1D1D)
      : cmd::HostFrameSink(/*clear=*/true, clearColor, target, replayOre)
      , m_graphics(graphics)
      , m_window(window)
      , m_presenter(presenter)
      , m_eyes(eyes)
      , m_shown(shown)
      , m_target(target)
      , m_clearColor(clearColor)
  {
    switch (graphics->renderMode())
    {
      case evi::RenderMode::Default:
        break;
      case evi::RenderMode::Atomics:
        m_screenMode.disableRasterOrdering = true;
        break;
      case evi::RenderMode::Clockwise:
        m_screenMode.clockwiseFillOverride = true;
        break;
      case evi::RenderMode::MSAA:
        m_screenMode.msaaSampleCount = 4;
        break;
      case evi::RenderMode::Inkbleed:
        m_screenMode.enableInkbleed = true;
        break;
    }
  }

  gpu::RenderContext* renderContext() override
  {
    return m_graphics->renderContext();
  }

  // Ore replays before the screen frame opens, but it records into the same
  // list the window submits, so the window frame has to be open by then.
  // Guard on m_screenRenderer rather than m_frame below: the frame may
  // already be open, and skipping renderContext()->beginFrame would leave
  // the screen with no frame to draw into.
  ore::Context::FrameDescriptor oreFrame() override
  {
    evi::Frame* frame = ensureWindowFrame();
    const evi::OreFrame f = frame != nullptr ? frame->oreFrame()
                                             : evi::OreFrame{};
    return {
        .externalCommandBuffer = f.commandBuffer,
        .safeFrameNumber = f.safeFrameNumber,
        .currentFrameNumber = f.currentFrameNumber};
  }

  gpu::RenderContext::FlushResources canvasFlushResources() override
  {
    return canvasFlushOf(ensureWindowFrame());
  }

  // Ore needs the window frame's command list, which a minimized or lost
  // swapchain never hands out.
  bool canOpenOreFrameEarly() override
  {
    return ensureWindowFrame() != nullptr;
  }

  gpu::RenderTarget* targetRenderTarget() override
  {
    evi::Frame* frame = ensureWindowFrame();
    if (frame == nullptr)
    {
      return nullptr;
    }
    if (gpu::RenderTarget* panel = headsetPanel())
    {
      return panel;
    }
    return simulating() ? panelCanvas()->renderTarget() : frame->renderTarget();
  }

  Renderer* beginScreen(uint64_t, bool clear, uint32_t color) override
  {
    if (m_screenRenderer == nullptr)
    {
      if (ensureWindowFrame() == nullptr)
      {
        return nullptr;
      }
      // A simulated headset shows the 2D content on its panel, which is
      // an image of its own with nothing behind it.
      beginFrame(clear, simulating() ? 0 : color);
    }
    return m_screenRenderer.get();
  }

  gpu::RenderTarget* outputRenderTarget(uint32_t slot) override
  {
    if (g_presenter != nullptr)
    {
      return m_presenter != nullptr ? m_presenter->viewTarget(slot) : nullptr;
    }
    return m_eyes->ensure(m_graphics, slot)
               ? m_eyes->color[slot]->renderTarget()
               : nullptr;
  }

  rcp<ore::TextureView> outputColorView(uint32_t slot) override
  {
    if (g_presenter != nullptr)
    {
      return m_presenter != nullptr ? m_presenter->viewLayers(slot) : nullptr;
    }
    if (slot != m_eyes->count)
    {
      return nullptr;
    }
    m_layersTaken = true;
    return m_eyes->ensureLayers(m_graphics, false);
  }

  // Each layer of the image of both views goes to its view's own for the
  // window to compose. Here, since Vulkan copies only inside the frame.
  void endOreFrame() override
  {
    if (std::exchange(m_layersTaken, false) && m_eyes->layers != nullptr)
    {
      auto* ore = static_cast<ore::Context*>(m_graphics->oreContextPtr());
      m_eyes->copied = 0;
      for (uint32_t i = 0; i < m_eyes->count; i++)
      {
        if (m_eyes->ensure(m_graphics, i) && ore->copyLayerToCanvas(
                                                 m_eyes->layers->texture(),
                                                 i,
                                                 m_eyes->color[i].get()))
        {
          m_eyes->copied |= 1u << i;
        }
      }
    }
    cmd::HostFrameSink::endOreFrame();
  }

  rcp<ore::TextureView> outputDepthView(uint32_t slot) override
  {
    if (g_presenter != nullptr)
    {
      return m_presenter != nullptr ? m_presenter->viewDepth(slot) : nullptr;
    }
    if (slot == m_eyes->count)
    {
      return m_eyes->ensureLayers(m_graphics, true);
    }
    return m_eyes->ensure(m_graphics, slot) ? m_eyes->depth[slot] : nullptr;
  }

  // Composes the simulated headset over the window: each view over black or
  // a gray room, then the panel. Does nothing while no session is simulated.
  void showEyes(uint32_t drawn, bool held)
  {
    // A multiview pass drew the simulated views as one image, and
    // endOreFrame copied each layer to its view's own.
    const uint32_t both = 1u << m_eyes->count;
    if (m_presenter == nullptr && (drawn & both) != 0)
    {
      drawn = (drawn & ~both) | m_eyes->copied;
    }
    // Views a late lane left alone still hold what it last drew.
    m_eyes->everDrawn |= drawn;
    const uint32_t kept = held ? m_eyes->everDrawn : 0;
    if (m_presenter != nullptr)
    {
      if (ensureWindowFrame() != nullptr)
      {
        presentViews(drawn, kept, held);
      }
      return;
    }
    if (!simulating() || ensureWindowFrame() == nullptr)
    {
      return;
    }
    if (began())
    {
      drawCursors();
      m_activeCanvas = panelCanvas();
      endCanvasContent();
      m_eyes->panelDrawn = true;
    }
    beginFrame(true, m_clearColor);
    m_eyes->ensureDrawing(renderContext());
    for (uint32_t i = 0; i < m_shown.viewCount; i++)
    {
      const EyeCell cell = eyeCell(
          (float)m_frame->width(),
          (float)m_frame->height(),
          m_shown.viewCount,
          i);
      m_screenRenderer->save();
      m_screenRenderer->translate(cell.x, cell.y);
      m_screenRenderer->scale(cell.size / kEyeSize, cell.size / kEyeSize);
      m_screenRenderer->clipPath(m_eyes->square.get());
      m_screenRenderer->drawPath(
          m_eyes->square.get(),
          (m_shown.opaque ? m_eyes->black : m_eyes->room).get());
      if (((drawn | kept) & (1u << i)) != 0)
      {
        m_screenRenderer->drawImage(
            m_eyes->color[i]->renderImage(),
            ImageSampler::LinearClamp(),
            BlendMode::srcOver,
            1);
      }
      if (m_eyes->panelDrawn)
      {
        m_eyes->panelMesh.draw(
            m_screenRenderer.get(),
            renderContext(),
            m_eyes->panel->renderImage(),
            PanelSight(m_shown.panel, m_shown.views[i]),
            (float)kEyeSize,
            (float)kEyeSize,
            i);
      }
      m_screenRenderer->restore();
    }
    // The window has its picture even when the frame had no 2D content.
    if (!began())
    {
      beginScreenFrame(m_target);
    }
  }

  void present()
  {
    if (m_undrawn)
    {
      m_window->endFrameUndrawn(m_frame);
    }
    else
    {
      m_window->endFrame(m_frame);
    }
  }

  // Whether the window frame is open and has to be closed.
  bool owesPresent() const { return began() || m_undrawn; }

  // Stamps the frame's drawable with the probe and has the window report
  // when it is shown.
  void setLatencyProbe(LatencyProbe* probe, uint64_t frame)
  {
    m_probe = probe;
    m_probeFrame = frame;
  }

  // Draws into a window frame the render thread opened before the frame
  // was recorded, at `acquiredAt`, instead of opening one on first use.
  void adoptWindowFrame(evi::Frame* frame, double acquiredAt)
  {
    m_frame = frame;
    if (m_frame != nullptr)
    {
      noteFrame(acquiredAt);
    }
  }

private:
  // The image a real headset's own compositor shows the panel from, asked
  // for once a frame. Null with no such headset.
  gpu::RenderTarget* headsetPanel()
  {
    if (!m_headsetPanelAsked && m_presenter != nullptr && simulating() &&
        ensureWindowFrame() != nullptr)
    {
      m_headsetPanelAsked = true;
      m_headsetPanel = m_presenter->panelTarget(
          m_frame->width(),
          m_frame->height());
    }
    return m_headsetPanel;
  }

  // The host's mark for every hand pointing at the panel, into its image.
  void drawCursors()
  {
    for (const cmd::XRPanelPointer& pointer : m_shown.pointers.all)
    {
      m_eyes->cursor.draw(
          m_screenRenderer.get(),
          renderContext(),
          m_shown.panel,
          pointer,
          (float)m_frame->width(),
          (float)m_frame->height());
    }
  }

  // With a real headset: the 2D content, drawn into the panel's image, is
  // laid into each of the headset's own views, which the headset then shows.
  void presentViews(uint32_t drawn, uint32_t kept, bool held)
  {
    // Asked for only once there is 2D content to put in it: an image taken
    // and left empty would still be shown.
    gpu::RenderTarget* own = simulating() && began() ? headsetPanel() : nullptr;
    if (simulating() && began())
    {
      drawCursors();
      if (own != nullptr)
      {
        gpu::RenderContext::FlushResources flush = canvasFlushResources();
        flush.renderTarget = own;
        renderContext()->flush(flush);
        m_screenRenderer.reset();
        m_eyes->panelDrawn = false;
      }
      else
      {
        m_activeCanvas = panelCanvas();
        endCanvasContent();
        m_eyes->panelDrawn = true;
      }
    }
    m_presenter->showPanel(m_shown.panel, own != nullptr);
    uint32_t width = 0;
    uint32_t height = 0;
    m_presenter->viewSize(&width, &height);
    for (uint32_t i = 0; i < m_shown.viewCount && m_eyes->panelDrawn; i++)
    {
      // Asked for only when there is something to draw into it: a view
      // taken and left empty would still be shown.
      const cmd::XRPanelSight sight(m_shown.panel, m_shown.views[i]);
      gpu::RenderTarget* view = sight.shown() ? m_presenter->viewTarget(i)
                                              : nullptr;
      if (view == nullptr)
      {
        continue;
      }
      // A view no script drew shows nothing behind the panel.
      const bool keep = ((drawn | kept) & (1u << i)) != 0;
      renderContext()->beginFrame({
          .renderTargetWidth = width,
          .renderTargetHeight = height,
          .loadAction = keep ? gpu::LoadAction::preserveRenderTarget
                             : gpu::LoadAction::clear,
          .clearColor = 0,
          .msaaSampleCount = m_screenMode.msaaSampleCount,
          .enableInkbleed = m_screenMode.enableInkbleed,
          .disableRasterOrdering = m_screenMode.disableRasterOrdering,
          .clockwiseFillOverride = m_screenMode.clockwiseFillOverride,
      });
      RiveRenderer renderer(renderContext());
      m_eyes->panelMesh.draw(
          &renderer,
          renderContext(),
          m_eyes->panel->renderImage(),
          sight,
          (float)width,
          (float)height,
          i);
      gpu::RenderContext::FlushResources flush = canvasFlushResources();
      flush.renderTarget = view;
      renderContext()->flush(flush);
      drawn |= 1u << i;
    }
    // The window's own frame still has to be submitted: it carries the
    // commands for everything above. Nobody sees its picture.
    if (m_screenRenderer == nullptr || simulating())
    {
      m_undrawn = m_window->canEndFrameUndrawn();
      if (!m_undrawn)
      {
        beginFrame(true, m_clearColor);
      }
    }
    if (!began() && !m_undrawn)
    {
      beginScreenFrame(m_target);
    }
    m_presenter->finish(drawn, m_frame->riveCommandBuffer(), held);
  }

  bool simulating() const { return m_shown.viewCount != 0; }

  gpu::RenderCanvas* panelCanvas()
  {
    gpu::RenderCanvas* panel = m_eyes->ensurePanel(
        m_graphics,
        m_frame->width(),
        m_frame->height());
    renderContext()->impl()->ensureCanvasBacking(panel);
    return panel;
  }

  void beginFrame(bool clear, uint32_t color)
  {
    renderContext()->beginFrame({
        .renderTargetWidth = m_frame->width(),
        .renderTargetHeight = m_frame->height(),
        .loadAction = clear ? gpu::LoadAction::clear
                            : gpu::LoadAction::preserveRenderTarget,
        .clearColor = color,
        .msaaSampleCount = m_screenMode.msaaSampleCount,
        .enableInkbleed = m_screenMode.enableInkbleed,
        .disableRasterOrdering = m_screenMode.disableRasterOrdering,
        .clockwiseFillOverride = m_screenMode.clockwiseFillOverride,
    });
    m_screenRenderer = std::make_unique<RiveRenderer>(renderContext());
  }

  evi::Frame* ensureWindowFrame()
  {
    if (m_frame == nullptr)
    {
      m_frame = m_window->beginFrame();
      if (m_frame != nullptr)
      {
        noteFrame(0);
      }
    }
    return m_frame;
  }

  void noteFrame(double acquiredAt)
  {
    if (m_probe != nullptr)
    {
      m_probe->drawableAcquired(m_probeFrame, acquiredAt);
      m_frame->onPresented(m_probe->presentedHandler(m_probeFrame));
    }
  }

  evi::GraphicsContext* m_graphics;
  evi::Window* m_window;
  EyeImages* m_eyes;
  SimulatedFrame m_shown;
  uint64_t m_target;
  uint32_t m_clearColor;
  bool m_undrawn = false;
  // Null for a picture taken beside a real headset, which is drawn flat.
  XRPresenter* m_presenter;
  gpu::RenderTarget* m_headsetPanel = nullptr;
  bool m_headsetPanelAsked = false;
  // The image of both views was handed to this frame's passes.
  bool m_layersTaken = false;
  evi::Frame* m_frame = nullptr;
  LatencyProbe* m_probe = nullptr;
  uint64_t m_probeFrame = 0;
  std::unique_ptr<RiveRenderer> m_screenRenderer;
};

} // namespace

// The session records against the real context's capabilities. evi has one by
// the time a display exists, but tolerate its absence the way the other hosts
// do rather than assume.
static ore::ReplayCaps oreCapsOf(evi::GraphicsContext* graphics)
{
  auto* real = static_cast<ore::Context*>(graphics->oreContextPtr());
  return real != nullptr ? ore::ReplayCaps::from(*real) : ore::ReplayCaps{};
}

// What scripts see of the window they may draw into under our content.
// `onPanel` is for a simulated session, whose host target is the panel's
// image and not the window.
static ore::Context::TargetDesc targetDescOf(
    evi::Window* window,
    bool onPanel = false)
{
  evi::Window::TargetFormat format = window->targetFormat();
  if (!format.exposed)
  {
    return {};
  }
  return ore::Context::TargetDesc::color8(
      window->width(),
      window->height(),
      format.bgra && !onPanel);
}

struct DeferredDisplay::Impl
{
  Impl(evi::GraphicsContext* graphics, evi::Window* window, bool inlineReplay)
      : graphics(graphics)
      , window(window)
      , session(oreCapsOf(graphics))
      , inlineReplay(inlineReplay)
  {
    session.bindRenderContext(graphics->renderContext());
    session.acquireScreenTarget(); // claims target 0 for the window
    // Declared before import too, so a script's init already sees it.
    session.oreContext().setTarget(targetDescOf(window));
    if (g_presenter != nullptr)
    {
      session.setXRHost(g_presenter->host());
    }
    if (xr != nullptr)
    {
      eyes.count = xr->eyeCount();
      auto* real = static_cast<ore::Context*>(graphics->oreContextPtr());
      const ore::Context::OutputDesc eye{
          {kEyeSize,
           kEyeSize,
           real != nullptr ? real->canvasTargetFormat()
                           : ore::TextureFormat::rgba8unorm,
           1},
          real != nullptr,
          kEyeDepthFormat};
      ore::Context::OutputDesc descs[3] = {eye, eye, eye};
      const bool multiview = eyes.count == 2 && real != nullptr &&
                             real->features().multiview;
      descs[2].color.layers = 2;
      session.oreContext().setOutputs(
          {descs, eyes.count + (multiview ? 1 : 0)});
      session.setXRHost(xr.get());
    }
    if (inlineReplay)
    {
      host.bindSession(&session);
    }
    else
    {
      thread = std::thread([this] { renderLoop(); });
    }
  }

  ~Impl()
  {
    if (!thread.joinable())
    {
      return;
    }
    {
      std::unique_lock<std::mutex> lock(mutex);
      shutdown = true;
    }
    queueChanged.notify_all();
    thread.join();
  }

  static std::unique_ptr<SimulatedXRHost> makeSimulatedHost()
  {
    const uint32_t views = g_presenter == nullptr ? simulatedViewCount() : 0;
    return views != 0 ? std::make_unique<SimulatedXRHost>(views) : nullptr;
  }

  // Latches the simulated headset for a frame `target` will show. `views`
  // false records the frame flat, as for a picture of the artboard alone.
  ore::Context::TargetDesc latchViews(
      evi::Window* target,
      bool views = true,
      bool headset = true)
  {
    shown = {};
    if (g_presenter != nullptr && headset)
    {
      g_presenter->latch();
      // Every view has an image of the same size, with depth.
      const uint32_t count = g_presenter->host()->viewCount();
      uint32_t width = 0;
      uint32_t height = 0;
      g_presenter->viewSize(&width, &height);
      if (count != presentedViews)
      {
        presentedViews = count;
        ore::Context::OutputDesc view;
        view.color = {width, height, ore::TextureFormat::rgba8unorm, 1};
        view.hasDepth = true;
        view.depthFormat = kEyeDepthFormat;
        std::vector<ore::Context::OutputDesc> views(count, view);
        if (count != 0 && g_presenter->multiview())
        {
          view.color.layers = count;
          views.push_back(view);
        }
        session.oreContext().setOutputs(views);
        presentedPanelPlaced = {};
      }
      // What the sink needs to lay the panel into the views: it is the
      // window's shape, since the window is its surface.
      if (count != 0)
      {
        XRHost* host = g_presenter->host();
        cmd::xrPlacePanel(host->panel(), *host, presentedPanelPlaced);
        shown.viewCount = std::min(count, 2u);
        for (uint32_t i = 0; i < shown.viewCount; i++)
        {
          shown.views[i] = host->view(i);
        }
        shown.panel = cmd::xrWorldPanel(
            *host,
            (float)std::max(1u, target->width()) /
                (float)std::max(1u, target->height()));
        presentedPointers.latch(shown.panel, *host);
        shown.pointers = presentedPointers;
      }
    }
    if (xr != nullptr)
    {
      // The simulated session starts with the first frame after a file's
      // init, taking what its scripts asked for.
      if (views)
      {
        xr->beginSession();
      }
      const float width = (float)std::max(1u, target->width());
      const float height = (float)std::max(1u, target->height());
      xr->latch(width, height);
      if (views)
      {
        shown = xr->frame(width / height);
      }
    }
    return targetDescOf(target, shown.viewCount != 0);
  }

  // The simulated headset as the frame being recorded sees it.
  SimulatedFrame shown;
  // How many views the real headset's session had declared, and whether
  // SceneView has been told of it.
  uint32_t presentedViews = 0;
  cmd::XRPanelPlacement presentedPanelPlaced;
  // Kept between frames: which hand the panel's pointer events follow.
  cmd::XRPanelPointers presentedPointers;
  bool toldOfSession = false;
  XRHost::SessionState toldOfState = XRHost::SessionState::none;

  // A recorded frame on its way to the render thread, with the probe that
  // stamps it, if any, so the render thread never reads the display's own.
  struct Queued
  {
    cmd::DeferredFrame frame;
    SimulatedFrame simulated;
    std::shared_ptr<LatencyProbe> probe;
    uint64_t probeFrame = 0;
  };

  void submit(Queued job)
  {
    std::unique_lock<std::mutex> lock(mutex);
    queueChanged.wait(lock, [this] {
      return queue.size() < maxQueued || shutdown;
    });
    if (shutdown)
    {
      return;
    }
    queue.push_back(std::move(job));
    // Paced, one recording per drawable: the next waits for the next one,
    // or it would sit in the queue a refresh with stale input.
    if (paced)
    {
      drawableHeld = false;
    }
    queueChanged.notify_all();
  }

  bool waitForSlot(double seconds)
  {
    std::unique_lock<std::mutex> lock(mutex);
    // Asking for a slot is the UI thread done with whatever it drained
    // for, so a paced render thread may take a drawable again.
    if (paused)
    {
      paused = false;
      queueChanged.notify_all();
    }
    return queueChanged.wait_for(
        lock,
        std::chrono::duration<double>(seconds),
        [this] {
          return shutdown ||
                 (queue.size() < maxQueued && (!paced || drawableHeld));
        });
  }

  // Paced, this also has the render thread let go of the drawable it holds
  // and take no other until the next waitForSlot, so the caller may use the
  // window and the render context as if nothing else did.
  void drain()
  {
    std::unique_lock<std::mutex> lock(mutex);
    if (paced)
    {
      paused = true;
      queueChanged.notify_all();
    }
    queueChanged.wait(lock, [this] {
      return queue.empty() && !replaying && !holding;
    });
  }

  // Resources created in an earlier frame live in the replayer's resident
  // table, so every replay of this session's stream, capture included, has
  // to go through the same one.
  cmd::DeferredReplayer& replayer()
  {
    return inlineReplay ? host.replayer() : threadedReplayer;
  }

  void renderLoop()
  {
    cmd::DeferredReplayer& replayer = threadedReplayer;
    for (;;)
    {
      // Paced, the drawable comes first and only then may the UI thread
      // record, so a frame's input is read once there is somewhere to show
      // it and nothing waits in between. This pool holds the drawable from
      // here to its present.
      gpu::ScopedAutoreleasePool heldPool;
      evi::Frame* held = nullptr;
      double heldAt = 0;
      if (paced)
      {
        {
          std::unique_lock<std::mutex> lock(mutex);
          queueChanged.wait(lock, [this] { return shutdown || !paused; });
          if (shutdown && queue.empty())
          {
            return;
          }
          holding = true;
        }
        held = window->beginFrame();
        heldAt = evi::hostTime();
        std::unique_lock<std::mutex> lock(mutex);
        drawableHeld = true;
        queueChanged.notify_all();
      }

      cmd::DeferredFrame frame;
      SimulatedFrame simulated;
      std::shared_ptr<LatencyProbe> probe;
      uint64_t probeFrame = 0;
      {
        std::unique_lock<std::mutex> lock(mutex);
        queueChanged.wait(lock, [this] {
          return shutdown || !queue.empty() || (paced && paused);
        });
        if (queue.empty())
        {
          if (shutdown)
          {
            return; // shutdown with nothing left to replay
          }
          // A drain wants the window to itself. The held frame is never
          // presented; the window's next beginFrame releases it first.
          drawableHeld = false;
          holding = false;
          queueChanged.notify_all();
          continue;
        }
        Queued& job = queue.front();
        frame = std::move(job.frame);
        simulated = job.simulated;
        probe = std::move(job.probe);
        probeFrame = job.probeFrame;
        queue.pop_front();
        drawableHeld = false;
        replaying = true;
        queueChanged.notify_all();
      }
      if (probe != nullptr)
      {
        probe->replayStarted(probeFrame);
      }

      // Inner scope so the sink and the pool's autoreleased drawables
      // and command buffers are gone before drain() can return.
      {
        HeadsetReplay headset;
        // This thread has no run loop, so autoreleased objects only
        // drain here.
        gpu::ScopedAutoreleasePool pool;
        WindowFrameSink sink(
            graphics,
            window,
            /*replayOre=*/true,
            &eyes,
            simulated,
            g_presenter);
        sink.setLatencyProbe(probe.get(), probeFrame);
        if (held != nullptr)
        {
          sink.adoptWindowFrame(held, heldAt);
        }
        replayer.replayFrame(frame, sink);
        sink.showEyes(replayer.replayedOutputs(), replayer.outputsHeld());
        if (!sink.owesPresent())
        {
          // An empty frame (e.g. no artboard yet) still owes the
          // window its clear and present.
          sink.beginScreenFrame(0);
          if (!frame.commands.empty())
          {
            static int skips = 0;
            if (skips < 16)
            {
              skips++;
              fprintf(
                  stderr,
                  "rive deferred: replay did not reach the "
                  "screen (%zu command bytes)\n",
                  frame.commands.size());
            }
          }
        }
        if (sink.owesPresent())
        {
          // Stamped before present, which commits the frame and may have
          // it reported shown before it returns.
          if (probe != nullptr)
          {
            probe->committed(probeFrame);
          }
          sink.present();
        }
        else if (probe != nullptr)
        {
          probe->abandoned(probeFrame);
        }
        warnDroppedDraws(replayer.droppedDraws());
      }

      {
        std::unique_lock<std::mutex> lock(mutex);
        replaying = false;
        holding = false;
        queueChanged.notify_all();
      }
    }
  }

  evi::GraphicsContext* graphics;
  evi::Window* window;
  // Null unless the window stands in for a headset.
  std::unique_ptr<SimulatedXRHost> xr = makeSimulatedHost();
  // Whichever thread replays owns these.
  EyeImages eyes;
  cmd::DeferredSession session;
  // Set when the platform has no second thread to replay on (the browser);
  // record and replay then share the frame callback.
  bool inlineReplay;
  cmd::DeferredInlineHost host;
  cmd::DeferredReplayer threadedReplayer;
  std::unique_ptr<ore::cmd::OreCaptureTap> gpuTap;

  // UI thread only; each queued frame carries its own copy.
  std::shared_ptr<LatencyProbe> probe;
  double recordStart = 0;

  std::mutex mutex;
  std::condition_variable queueChanged;
  std::deque<Queued> queue;
  const size_t maxQueued = maxQueuedFrames();
  // Paced: the render thread takes the window's drawable before the UI
  // thread may record into it (see pacedFor).
  const bool paced = pacedFor(graphics);
  // The render thread holds a drawable the UI thread may record for.
  bool drawableHeld = false;
  // The render thread is taking or holding a window frame.
  bool holding = false;
  // drain() asked the render thread to hold nothing until the next slot.
  bool paused = false;
  bool replaying = false;
  bool shutdown = false;
  std::thread thread;
};

DeferredDisplay::DeferredDisplay(
    evi::GraphicsContext* graphics,
    evi::Window* window,
    bool inlineReplay)
    : m_impl(std::make_unique<Impl>(graphics, window, inlineReplay))
{}

DeferredDisplay::~DeferredDisplay() = default;

Factory* DeferredDisplay::importFactory() { return &m_impl->session; }

Renderer* DeferredDisplay::screenRenderer()
{
  return m_impl->inlineReplay ? m_impl->host.screenRenderer()
                              : m_impl->session.screenRenderer(0);
}

bool DeferredDisplay::waitForSlot(double seconds)
{
  return m_impl->inlineReplay || m_impl->waitForSlot(seconds);
}

bool DeferredDisplay::hasRecordedPasses() const
{
  return !m_impl->session.oreSegments().empty();
}

bool DeferredDisplay::paced() const
{
  return !m_impl->inlineReplay && m_impl->paced;
}

void DeferredDisplay::setXRPresenter(XRPresenter* presenter)
{
  g_presenter = presenter;
}

XRPresenter* DeferredDisplay::xrPresenter() { return g_presenter; }

bool DeferredDisplay::hasXR() const
{
  return m_impl->xr != nullptr || g_presenter != nullptr;
}

bool DeferredDisplay::pollXRSession()
{
  XRHost* host = g_presenter != nullptr ? g_presenter->host()
                                        : m_impl->xr.get();
  if (host == nullptr)
  {
    return false;
  }
  // A session is one with views, and how much of it the wearer has is news
  // too.
  const bool running = host->viewCount() != 0;
  const XRHost::SessionState state = host->sessionState();
  const bool changed = running != m_impl->toldOfSession ||
                       (running && state != m_impl->toldOfState);
  m_impl->toldOfSession = running;
  m_impl->toldOfState = state;
  return changed;
}

bool DeferredDisplay::headsetPanelPointer(float point[2], bool* pressed) const
{
  const cmd::XRPanelPointer pointer = m_impl->shown.pointers.events();
  if (g_presenter == nullptr || !pointer.over)
  {
    return false;
  }
  point[0] = pointer.x * (float)m_impl->window->width();
  point[1] = pointer.y * (float)m_impl->window->height();
  *pressed = pointer.pressed;
  return true;
}

bool DeferredDisplay::simulatesXR() const { return m_impl->xr != nullptr; }

bool DeferredDisplay::simulatedPanelPoint(float point[2]) const
{
  const SimulatedFrame& shown = m_impl->shown;
  return windowToPanel(
      shown.panel,
      shown.views,
      shown.viewCount,
      (float)m_impl->window->width(),
      (float)m_impl->window->height(),
      point);
}

void DeferredDisplay::setSimulatedPointer(float x, float y)
{
  if (m_impl->xr != nullptr)
  {
    m_impl->xr->setPointer(x, y);
  }
}

void DeferredDisplay::setSimulatedSelect(bool pressed)
{
  if (m_impl->xr != nullptr)
  {
    m_impl->xr->setSelect(pressed);
  }
}

void DeferredDisplay::resetXRForFile()
{
  if (m_impl->xr != nullptr)
  {
    m_impl->xr->endSession();
  }
  if (g_presenter != nullptr)
  {
    g_presenter->host()->clearPreferences();
    g_presenter->fileChanged();
    m_impl->presentedPanelPlaced = {};
  }
}

void DeferredDisplay::beginRecord()
{
  const ore::Context::TargetDesc target = m_impl->latchViews(m_impl->window);
  if (m_impl->inlineReplay)
  {
    m_impl->host.beginRecord(/*clear=*/true, 0xFF1D1D1D, target);
    return;
  }
  if (m_impl->probe != nullptr)
  {
    m_impl->recordStart = evi::hostTime();
  }
  m_impl->session.beginTargetFrame(0);
  m_impl->session.oreContext().setTarget(target);
  m_impl->session.recordOreReplayMarker();
}

void DeferredDisplay::endRecordAndSubmit()
{
  if (m_impl->inlineReplay)
  {
    HeadsetReplay headset;
    WindowFrameSink sink(
        m_impl->graphics,
        m_impl->window,
        m_impl->host.replayOre(),
        &m_impl->eyes,
        m_impl->shown,
        g_presenter);
    cmd::DeferredReplayer& replayer = m_impl->host.replayer();
    m_impl->host.replayInline(sink, [&sink, &replayer] {
      sink.showEyes(replayer.replayedOutputs(), replayer.outputsHeld());
      sink.present();
    });
    return;
  }
  if (!m_impl->session.endTargetFrame(0) ||
      !m_impl->session.recordedThisFrame())
  {
    return;
  }
  Impl::Queued job{
      .frame = cmd::takeFrame(m_impl->session),
      .simulated = m_impl->shown};
  if (m_impl->probe != nullptr)
  {
    job.probe = m_impl->probe;
    job.probeFrame = m_impl->probe->frameSubmitted(m_impl->recordStart);
  }
  if (g_presenter != nullptr)
  {
    g_presenter->frameQueued();
  }
  m_impl->submit(std::move(job));
}

void DeferredDisplay::drain()
{
  if (!m_impl->inlineReplay)
  {
    m_impl->drain();
  }
  m_impl->session.oreContext().reportReplayFailures();
}

void DeferredDisplay::onReplayFailure(
    std::function<void(const std::string&)> handler)
{
  m_impl->session.oreContext().onReplayFailure(std::move(handler));
}

void DeferredDisplay::setLatencyProbe(std::shared_ptr<LatencyProbe> probe)
{
  if (!m_impl->inlineReplay)
  {
    m_impl->probe = std::move(probe);
  }
}

void DeferredDisplay::followGpuFrames()
{
  m_impl->gpuTap = std::make_unique<ore::cmd::OreCaptureTap>();
  m_impl->replayer().setOreCaptureTap(m_impl->gpuTap.get());
}

bool DeferredDisplay::captureNextGpuFrame(
    std::function<void(ore::cmd::OreCapture)> done)
{
  if (m_impl->gpuTap == nullptr)
  {
    return false;
  }
  m_impl->gpuTap->request(std::move(done));
  return true;
}

bool DeferredDisplay::capture(
    evi::Window* window,
    uint32_t clearColor,
    const std::function<void(Renderer*)>& record,
    bool views)
{
  drain();

  // A target of its own, so the capture's segments never mix with the
  // window's and the sink presents only what it recorded.
  const ore::Context::TargetDesc desc = m_impl->latchViews(
      window,
      views,
      /*headset=*/false);
  uint64_t target = m_impl->session.acquireScreenTarget();
  m_impl->session.beginTargetFrame(target);
  m_impl->session.oreContext().setTarget(desc);
  m_impl->session.recordOreReplayMarker();
  record(m_impl->session.screenRenderer(target));
  bool recorded = m_impl->session.endTargetFrame(target) &&
                  m_impl->session.recordedThisFrame();

  bool captured = false;
  if (recorded)
  {
    WindowFrameSink sink(
        m_impl->graphics,
        window,
        /*replayOre=*/true,
        &m_impl->eyes,
        m_impl->shown,
        /*presenter=*/nullptr,
        target,
        clearColor);
    m_impl->replayer().replayFrame(cmd::takeFrame(m_impl->session), sink);
    sink.showEyes(
        m_impl->replayer().replayedOutputs(),
        m_impl->replayer().outputsHeld());
    captured = sink.began();
    if (captured)
    {
      sink.present();
    }
  }
  m_impl->session.releaseScreenTarget(target);
  m_impl->session.oreContext().reportReplayFailures();
  return captured;
}

namespace
{
class PreviewFrameSink : public cmd::HostFrameSink
{
public:
  PreviewFrameSink(
      evi::GraphicsContext* graphics,
      evi::Frame* frame,
      gpu::RenderCanvas* canvas,
      bool replayOre)
      : HostFrameSink(true, 0, 0, replayOre)
      , m_graphics(graphics)
      , m_frame(frame)
      , m_canvas(canvas)
  {}
  gpu::RenderContext* renderContext() override
  {
    return m_graphics->renderContext();
  }
  ore::Context::FrameDescriptor oreFrame() override
  {
    const auto f = m_frame != nullptr ? m_frame->oreFrame() : evi::OreFrame{};
    return {
        .externalCommandBuffer = f.commandBuffer,
        .safeFrameNumber = f.safeFrameNumber,
        .currentFrameNumber = f.currentFrameNumber};
  }
  gpu::RenderContext::FlushResources canvasFlushResources() override
  {
    return canvasFlushOf(m_frame);
  }
  gpu::RenderTarget* targetRenderTarget() override
  {
    return m_canvas->renderTarget();
  }
  Renderer* beginScreen(uint64_t, bool clear, uint32_t color) override
  {
    m_activeCanvas = m_canvas;
    renderContext()->beginFrame({
        .renderTargetWidth = m_canvas->width(),
        .renderTargetHeight = m_canvas->height(),
        .loadAction = clear ? gpu::LoadAction::clear
                            : gpu::LoadAction::preserveRenderTarget,
        .clearColor = color,
    });
    m_renderer = std::make_unique<RiveRenderer>(renderContext());
    return m_renderer.get();
  }

private:
  evi::GraphicsContext* m_graphics;
  evi::Frame* m_frame;
  gpu::RenderCanvas* m_canvas;
  std::unique_ptr<RiveRenderer> m_renderer;
};

// Replays one recorded preview frame into its canvas. With no frame, as on
// the thread that plays a window back, the canvas and Ore submit command
// buffers of their own. `drawn` is false for what was recorded outside a
// frame: it replays for the resources it makes and holds no draws, so the
// canvas keeps its picture.
void replayPreview(
    evi::GraphicsContext* graphics,
    evi::Frame* frame,
    cmd::DeferredReplayer& replayer,
    const cmd::DeferredFrame& recorded,
    bool drawn,
    gpu::RenderCanvas* canvas)
{
  graphics->renderContext()->impl()->ensureCanvasBacking(canvas);
  PreviewFrameSink sink(graphics, frame, canvas, recorded.replaysOre);
  replayer.replayFrame(recorded, sink);
  // A frame that drew nothing still clears, or the host would composite the
  // scene before it.
  if (drawn && !sink.began())
    sink.beginScreenFrame(0);
  if (sink.began())
    sink.endCanvasContent();
  warnDroppedDraws(replayer.droppedDraws());
}

// Under a window that records only playback may reach the device, so the
// window's session mints the canvas and playback backs it.
rcp<gpu::RenderCanvas> makeCanvas(
    evi::GraphicsContext* graphics,
    uint32_t width,
    uint32_t height)
{
  if (graphics->deferredPresenter() != nullptr)
    return graphics->factory()->canvasContentHost()->makeContentCanvas(
        width,
        height);
  return graphics->renderContext()->makeRenderCanvas(width, height);
}

// A preview frame for the thread that plays a window back, ahead of that
// window's own frame.
class PreviewPass : public evi::DeferredPrePass
{
public:
  PreviewPass(
      evi::GraphicsContext* graphics,
      std::shared_ptr<cmd::DeferredReplayer> replayer,
      cmd::DeferredFrame recorded,
      bool drawn,
      rcp<gpu::RenderCanvas> canvas)
      : m_graphics(graphics)
      , m_replayer(std::move(replayer))
      , m_recorded(std::move(recorded))
      , m_drawn(drawn)
      , m_canvas(std::move(canvas))
  {}

  void run() override
  {
    replayPreview(
        m_graphics,
        nullptr,
        *m_replayer,
        m_recorded,
        m_drawn,
        m_canvas.get());
  }

private:
  evi::GraphicsContext* m_graphics;
  std::shared_ptr<cmd::DeferredReplayer> m_replayer;
  cmd::DeferredFrame m_recorded;
  bool m_drawn;
  rcp<gpu::RenderCanvas> m_canvas;
};
} // namespace

struct DeferredPreview::Impl
{
  struct Recorded
  {
    cmd::DeferredFrame frame;
    uint32_t width;
    uint32_t height;
    // False for what a flush took, which owes the canvas no frame.
    bool drawn;
    uint32_t surface;
  };
  struct Surface
  {
    rcp<gpu::RenderCanvas> canvas;
    bool ready = false;
  };
  Impl(evi::GraphicsContext* gc, bool splice)
      : graphics(gc)
      , caps(oreCapsOf(gc))
  {
#ifdef RIVE_SPLICED_SCENES
    auto* presenter = gc->deferredPresenter();
    if (!splice || presenter == nullptr)
      return;
    host = &presenter->session();
    caps = cmd::SplicedScene::capsOf(*host);
    offscreen = cmd::SplicedScene::offscreenOf(*host);
    stream = std::make_unique<cmd::SplicedStream>(*host);
#endif
  }
  ~Impl()
  {
    // Playback may be replaying into the canvas, out of the replayer.
    if (auto* presenter = graphics->deferredPresenter())
      presenter->drain();
#ifdef RIVE_SPLICED_SCENES
    if (stream)
      stream->release();
#endif
  }
  // A recording stays with the thread that starts it, so the first to ask
  // makes the session.
  cmd::DeferredSession& recording()
  {
    if (!session)
    {
      session = std::make_unique<cmd::DeferredSession>(caps);
#ifdef RIVE_SPLICED_SCENES
      if (host != nullptr)
      {
        // As a lane's: the window's session replays what this records.
        session->replaysOnHost(
            offscreen.canvases != 0,
            offscreen.layerMasks != 0);
        renderer = session->makeScreenRenderer();
        return *session;
      }
#endif
      session->bindRenderContext(graphics->renderContext());
      session->acquireScreenTarget();
    }
    return *session;
  }
  evi::GraphicsContext* graphics;
  ore::ReplayCaps caps;
  std::unique_ptr<cmd::DeferredSession> session;
#ifdef RIVE_SPLICED_SCENES
  struct Spliced
  {
    cmd::SplicedFrame frame;
    size_t records;
  };
  // The window's session, when what is recorded goes into its stream.
  cmd::DeferredSession* host = nullptr;
  cmd::SceneBody::Offscreen offscreen = {};
  // The recording thread's own: what it draws with, and the surfaces of the
  // frame it has open.
  std::unique_ptr<cmd::DeferredRenderer> renderer;
  std::vector<uint32_t> groups;
  // Ended and yet to be presented, in order. Under the mutex.
  std::vector<Spliced> frames;
  // The showing thread's own. The path is a unit square of the host's.
  std::unique_ptr<cmd::SplicedStream> stream;
  rcp<RenderPath> clip;
#endif
  // Recorded and yet to be presented, in order.
  std::mutex mutex;
  std::vector<Recorded> recorded;
  // The surface and size last recorded at, which a flush keeps.
  uint32_t width = 1, height = 1, surface = 0;
  // What replays the session's frames. Shared with the passes playback has
  // yet to run.
  std::shared_ptr<cmd::DeferredReplayer>
      replayer = std::make_shared<cmd::DeferredReplayer>();
  // The showing thread's own.
  std::vector<Surface> surfaces;
};

DeferredPreview::DeferredPreview(evi::GraphicsContext* gc, bool splice)
    : m_impl(std::make_unique<Impl>(gc, splice))
{}
DeferredPreview::~DeferredPreview() = default;

bool DeferredPreview::spliced() const
{
#ifdef RIVE_SPLICED_SCENES
  return m_impl->host != nullptr;
#else
  return false;
#endif
}

bool DeferredPreview::takes() const
{
#ifdef RIVE_SPLICED_SCENES
  return m_impl->host != nullptr && !m_impl->stream->drawn();
#else
  return false;
#endif
}
Factory* DeferredPreview::importFactory() { return &m_impl->recording(); }

void DeferredPreview::render(
    evi::Frame* frame,
    uint32_t width,
    uint32_t height,
    const std::function<void(Renderer&)>& draw)
{
  if (!frame || width == 0 || height == 0)
    return;
  record(width, height, draw);
  endFrame();
  present(frame);
}

void DeferredPreview::record(
    uint32_t width,
    uint32_t height,
    const std::function<void(Renderer&)>& draw,
    uint32_t surface,
    float scale)
{
  auto& p = *m_impl;
  auto& session = p.recording();
#ifdef RIVE_SPLICED_SCENES
  if (p.host != nullptr)
  {
    // A top level save to restore run is what tells a surface's draws from
    // the next one's.
    p.renderer->save();
    p.renderer->placeUnder(Mat2D::fromScale(scale, scale));
    draw(*p.renderer);
    p.renderer->restore();
    p.groups.push_back(surface);
    return;
  }
#endif
  session.oreContext().setTarget(
      ore::Context::TargetDesc::color8(width, height, false));
  session.recordOreReplayMarker();
  draw(*session.screenRenderer(0));
  p.width = width;
  p.height = height;
  p.surface = surface;
  Impl::Recorded taken{cmd::takeFrame(session), width, height, true, surface};
  std::lock_guard<std::mutex> lock(p.mutex);
  p.recorded.push_back(std::move(taken));
}

void DeferredPreview::endFrame()
{
#ifdef RIVE_SPLICED_SCENES
  auto& p = *m_impl;
  if (p.host == nullptr || p.groups.empty())
    return;
  Impl::Spliced taken{cmd::takeSplicedFrame(*p.session), p.groups.size()};
  taken.frame.groups = std::move(p.groups);
  p.groups.clear();
  std::lock_guard<std::mutex> lock(p.mutex);
  p.frames.push_back(std::move(taken));
#endif
}

void DeferredPreview::flush()
{
  auto& p = *m_impl;
  // Spliced, what was recorded outside a frame goes with the next: a frame
  // with no draws would take the window's picture away.
  if (spliced() || p.session == nullptr || !p.session->recordedThisFrame())
    return;
  Impl::Recorded
      taken{cmd::takeFrame(*p.session), p.width, p.height, false, p.surface};
  std::lock_guard<std::mutex> lock(p.mutex);
  p.recorded.push_back(std::move(taken));
}

void DeferredPreview::endRecording()
{
#ifdef RIVE_SPLICED_SCENES
  m_impl->renderer.reset();
#endif
  m_impl->session.reset();
}

size_t DeferredPreview::present(evi::Frame* frame)
{
  auto& p = *m_impl;
#ifdef RIVE_SPLICED_SCENES
  if (p.host != nullptr)
  {
    // A frame changes what the one before drew, so it waits for the window's
    // next once the window's frame holds draws of that one.
    if (p.stream->drawn())
      return 0;
    std::vector<Impl::Spliced> frames;
    {
      std::lock_guard<std::mutex> lock(p.mutex);
      frames.swap(p.frames);
    }
    size_t records = 0;
    for (const Impl::Spliced& next : frames)
    {
      p.stream->submit(next.frame);
      records += next.records;
    }
    return records;
  }
#endif
  std::vector<Impl::Recorded> recorded;
  {
    std::lock_guard<std::mutex> lock(p.mutex);
    recorded.swap(p.recorded);
  }
  auto* presenter = p.graphics->deferredPresenter();
  size_t records = 0;
  for (Impl::Recorded& next : recorded)
  {
    records += next.drawn;
    if (p.surfaces.size() <= next.surface)
      p.surfaces.resize(next.surface + 1);
    auto& [canvas, ready] = p.surfaces[next.surface];
    if (!canvas || canvas->width() != next.width ||
        canvas->height() != next.height)
    {
      // A size the device refuses keeps the canvas it had, or the smallest
      // one: every recorded frame has to replay, or the ones after it name
      // resources never made.
      auto made = makeCanvas(p.graphics, next.width, next.height);
      if (!made && !canvas)
        made = makeCanvas(p.graphics, 1, 1);
      if (made)
        canvas = std::move(made);
    }
    if (!canvas)
      continue;
    if (presenter != nullptr)
      presenter->addPrePass(std::make_unique<PreviewPass>(
          p.graphics,
          p.replayer,
          std::move(next.frame),
          next.drawn,
          canvas));
    else
      replayPreview(
          p.graphics,
          frame,
          *p.replayer,
          next.frame,
          next.drawn,
          canvas.get());
    // A canvas kept from another size is not the frame's picture.
    if (next.drawn)
      ready = canvas->width() == next.width && canvas->height() == next.height;
  }
  return records;
}

void DeferredPreview::draw(
    Renderer& renderer,
    float x,
    float y,
    float width,
    float height,
    uint32_t surface)
{
#ifdef RIVE_SPLICED_SCENES
  if (auto& p = *m_impl; p.host != nullptr)
  {
    if (width <= 0 || height <= 0)
      return;
    if (p.clip == nullptr)
    {
      RawPath square;
      square.addRect({0, 0, 1, 1});
      p.clip = p.host->makeRenderPath(square, FillRule::nonZero);
    }
    // Where it is asked and no larger, at the size it was drawn for.
    renderer.save();
    renderer.translate(x, y);
    renderer.scale(width, height);
    renderer.clipPath(p.clip.get());
    renderer.scale(1 / width, 1 / height);
    p.stream->draw(renderer, surface);
    renderer.restore();
    return;
  }
#endif
  if (surface >= m_impl->surfaces.size())
    return;
  const auto& [canvas, ready] = m_impl->surfaces[surface];
  if (!canvas || !ready)
    return;
  renderer.save();
  renderer.translate(x, y);
  renderer.scale(width / canvas->width(), height / canvas->height());
  renderer.drawImage(
      canvas->renderImage(),
      ImageSampler::LinearClamp(),
      BlendMode::srcOver,
      1);
  renderer.restore();
}

} // namespace rive::cli

#endif // RIVE_CANVAS
