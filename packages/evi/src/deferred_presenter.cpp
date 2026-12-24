#include "evi/deferred_presenter.hpp"
#include "evi/host_time.hpp"
#include "evi/window.hpp"
#include "rive/renderer/render_context.hpp"
#include "rive/renderer/render_canvas.hpp"
#include "rive/renderer/render_context_impl.hpp"
#include "rive/renderer/scoped_autorelease_pool.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>
#if defined(__APPLE__)
#include <pthread.h>
#endif

namespace evi
{
namespace
{
// Frames one window may run ahead of playback by when unpaced. Two keeps the
// GPU fed without letting the UI thread record into a future the user cannot
// see.
constexpr size_t kMaxQueuedPerTarget = 2;

bool pacedByDefault()
{
  const char* paced = getenv("EVI_DEFERRED_PACED");
  return paced == nullptr || strcmp(paced, "0") != 0;
}

bool names(
    const std::vector<DeferredPresenter::PresentTarget>& targets,
    const Window* window)
{
  for (const auto& target : targets)
  {
    if (target.window == window)
    {
      return true;
    }
  }
  return false;
}

#ifdef RIVE_CANVAS
// Opens a canvas the way a window opens, render mode included.
class CanvasFrame : public Frame
{
public:
  explicit CanvasFrame(rive::gpu::RenderCanvas* canvas) : m_canvas(canvas) {}

  rive::gpu::RenderTarget* renderTarget() override
  {
    return m_canvas->renderTarget();
  }
  uint32_t width() const override { return m_canvas->width(); }
  uint32_t height() const override { return m_canvas->height(); }

private:
  rive::gpu::RenderCanvas* m_canvas;
};
#endif

} // namespace

// Presents one recorded frame across every window it names. Windows replay
// strictly one at a time: the previous window's Rive frame flushes and
// presents before the next one's drawable is acquired.
//
// A recorded 2D canvas, and the Ore it samples, replay ahead of every window
// in command buffers of their own. Other Ore replays in the first window frame
// to open.
class DeferredPresenter::Sink : public rive::cmd::DeferredFrameSink
{
public:
  Sink(
      DeferredPresenter* presenter,
      const std::vector<DeferredPresenter::PresentTarget>& targets,
      bool& sawUnknownTarget)
      : m_presenter(presenter)
      , m_rc(presenter->m_renderContext)
      , m_targets(targets)
      , m_sawUnknownTarget(sawUnknownTarget)
  {}

  rive::Factory* factory() override { return m_rc; }
  rive::gpu::RenderContext* renderContext() override { return m_rc; }

  rive::Renderer* beginScreenFrame(uint64_t target) override
  {
    present();
    auto it = std::find_if(
        m_targets.begin(),
        m_targets.end(),
        [target](const auto& t) { return t.target == target; });
    if (it == m_targets.end())
    {
      // The window closed between record and replay; its draws go
      // nowhere rather than into another window's drawable.
      m_sawUnknownTarget = true;
      return nullptr;
    }
    if (std::find(m_presented.begin(), m_presented.end(), target) !=
        m_presented.end())
    {
      fprintf(
          stderr,
          "evi deferred: window target %llu reopened within one "
          "frame, its later draws are dropped\n",
          static_cast<unsigned long long>(target));
      return nullptr;
    }
    m_frame = m_presenter->beginFrame(it->window);
    if (m_frame == nullptr)
    {
      return nullptr;
    }
    m_window = it->window;
    m_presented.push_back(target);
    if (FILE* log = m_presenter->m_latencyLog)
    {
      m_times = std::make_shared<Times>();
      m_times->recorded = it->recordedAt;
      m_times->submitted = it->submittedAt;
      m_times->taken = m_takenAt;
      m_times->begun = hostTime();
      m_frame->onPresented([log, times = m_times](double shown) {
        fprintf(
            log,
            "%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f\n",
            times->recorded,
            times->submitted,
            times->taken,
            times->begun,
            times->drawn,
            times->presented,
            shown);
      });
    }
    return m_frame->beginRiveFrame(m_rc, it->clearColor, it->mode);
  }

  uint64_t defaultScreenTarget() override
  {
    return m_targets.empty() ? 0 : m_targets.front().target;
  }

#ifdef RIVE_CANVAS
  // Ahead of every window no frame is open, and Ore has to own its command
  // buffer, as Metal's does.
  void beginOreFrame() override
  {
    const OreFrame f = m_frame != nullptr ? m_frame->oreFrame() : OreFrame{};
    oreContext()->beginFrame(
        {.externalCommandBuffer = f.commandBuffer,
         .safeFrameNumber = f.safeFrameNumber,
         .currentFrameNumber = f.currentFrameNumber});
  }
  void endOreFrame() override { oreContext()->endFrame(); }
  void afterOreFrame() override { m_rc->impl()->scrubStateAfterOre(); }

  rive::Renderer* beginCanvasContent(
      rive::gpu::RenderCanvas* canvas,
      uint32_t clearColor) override
  {
    // A frame whose windows all closed still renders: a scene may keep the
    // canvas and draw it elsewhere.
    const RenderMode mode = m_targets.empty() ? RenderMode::Default
                                              : m_targets.front().mode;
    m_canvas = std::make_unique<CanvasFrame>(canvas);
    return m_canvas->beginRiveFrame(m_rc, clearColor, mode);
  }

  void endCanvasContent() override
  {
    if (m_canvas == nullptr)
    {
      return;
    }
    rive::gpu::RenderContext::FlushResources flush{};
    flush.renderTarget = m_canvas->renderTarget();
    flush.externalCommandBuffer = m_rc->impl()->makeCommandBuffer();
    m_rc->flush(flush);
    m_rc->impl()->commitCommandBuffer(flush.externalCommandBuffer);
    m_canvas.reset();
  }
#endif

  // endFrame owns the flush, the present and the commit, exactly as it does
  // in immediate mode; only the thread it runs on has moved.
  void present()
  {
    if (m_window == nullptr)
    {
      return;
    }
    if (m_times != nullptr)
    {
      m_times->drawn = hostTime();
    }
    m_window->endFrame(m_frame);
    if (m_times != nullptr)
    {
      m_times->presented = hostTime();
    }
    m_times.reset();
    m_window = nullptr;
    m_frame = nullptr;
  }

private:
  // A window frame's way to the display, for the latency log.
  struct Times
  {
    double recorded = 0;
    double submitted = 0;
    double taken = 0;
    double begun = 0;
    double drawn = 0;
    double presented = 0;
  };
  std::shared_ptr<Times> m_times;
  const double m_takenAt = hostTime();
  DeferredPresenter* m_presenter;
  rive::gpu::RenderContext* m_rc;
  const std::vector<DeferredPresenter::PresentTarget>& m_targets;
  bool& m_sawUnknownTarget;
  Window* m_window = nullptr;
  Frame* m_frame = nullptr;
  std::vector<uint64_t> m_presented;
#ifdef RIVE_CANVAS
  std::unique_ptr<CanvasFrame> m_canvas;
#endif
};

// A frame that carries no drawable: draws record into the session and the
// playback thread opens the real one. Sizes come from the window so layout
// reads the same numbers immediate mode would give it.
class DeferredPresenter::RecordFrame : public Frame
{
public:
  RecordFrame(
      rive::cmd::DeferredSession* session,
      DeferredPresenter::TargetState* state)
      : m_session(session)
      , m_state(state)
  {}

  void sample()
  {
    m_width = m_state->window->width();
    m_height = m_state->window->height();
  }

  rive::gpu::RenderTarget* renderTarget() override { return nullptr; }
  uint32_t width() const override { return m_width; }
  uint32_t height() const override { return m_height; }

  rive::Renderer* beginRiveFrame(
      rive::gpu::RenderContext*,
      uint32_t clearColor,
      RenderMode mode) override
  {
    m_state->clearColor = clearColor;
    m_state->mode = mode;
    return m_session->screenRenderer(m_state->target);
  }

private:
  rive::cmd::DeferredSession* m_session;
  DeferredPresenter::TargetState* m_state;
  uint32_t m_width = 0;
  uint32_t m_height = 0;
};

// Scripts pick shaders and features by what the device replaying them offers.
// Known from the start, since the session answers caps as it is built.
static rive::ore::ReplayCaps replayCaps(rive::gpu::RenderContext* rc)
{
#ifdef RIVE_CANVAS
  if (auto* ore = rc->ore())
  {
    return rive::ore::ReplayCaps::from(*ore);
  }
#endif
  return {};
}

DeferredPresenter::DeferredPresenter(rive::gpu::RenderContext* rc)
    : m_renderContext(rc)
    , m_session(replayCaps(rc))
    , m_paced(pacedByDefault())
{
  m_session.bindRenderContext(rc);
  if (const char* path = getenv("EVI_DEFERRED_LATENCY"))
  {
    m_latencyLog = fopen(path, "w");
  }
  if (m_latencyLog != nullptr)
  {
    // A run is often ended from outside, which would lose what is buffered.
    setvbuf(m_latencyLog, nullptr, _IONBF, 0);
    fprintf(
        m_latencyLog,
        "recorded,submitted,taken,begun,drawn,presented,shown\n");
  }
  m_thread = std::thread([this]() { playbackLoop(); });
}

DeferredPresenter::~DeferredPresenter()
{
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_stop = true;
  }
  m_hasWork.notify_all();
  m_thread.join();
  if (m_latencyLog != nullptr)
  {
    fclose(m_latencyLog);
  }
}

size_t DeferredPresenter::maxQueued() const
{
  size_t targets = std::max<size_t>(m_targets.size(), 1);
  return kMaxQueuedPerTarget * targets;
}

bool DeferredPresenter::canAccept(Window* window)
{
  std::lock_guard<std::mutex> lock(m_mutex);
  if (!m_paced)
  {
    bool free = m_inFlight < maxQueued();
    m_wakeWhenFree = m_wakeWhenFree || !free;
    return free;
  }
  for (const Hold& hold : m_held)
  {
    if (hold.window == window && !hold.claimed)
    {
      return true;
    }
  }
  if (std::find(m_started.begin(), m_started.end(), window) == m_started.end())
  {
    // Nothing is held after a drain, and a resize has to draw at once.
    m_started.push_back(window);
    return true;
  }
  if (m_acquiring != window &&
      std::find(m_wanted.begin(), m_wanted.end(), window) == m_wanted.end())
  {
    m_wanted.push_back(window);
    m_hasWork.notify_one();
  }
  return false;
}

DeferredPresenter::TargetState* DeferredPresenter::stateFor(Window* window)
{
  for (auto& state : m_targets)
  {
    if (state->window == window)
    {
      return state.get();
    }
  }
  auto state = std::make_unique<TargetState>();
  state->window = window;
  state->target = m_session.acquireScreenTarget();
  state->frame = std::make_unique<RecordFrame>(&m_session, state.get());
  m_targets.push_back(std::move(state));
  return m_targets.back().get();
}

Frame* DeferredPresenter::beginRecord(Window* window)
{
  TargetState* state = stateFor(window);
  state->frame->sample();
  state->recordedAt = hostTime();
  m_session.beginTargetFrame(state->target);
  return state->frame.get();
}

void DeferredPresenter::endRecord(Window* window)
{
  TargetState* state = stateFor(window);
  m_recording.push_back(
      {window,
       state->target,
       state->clearColor,
       state->mode,
       state->recordedAt,
       hostTime()});
  if (m_session.endTargetFrame(state->target))
  {
    submit();
  }
}

void DeferredPresenter::addPrePass(std::unique_ptr<DeferredPrePass> pass)
{
  m_passes.push_back(std::move(pass));
}

void DeferredPresenter::submit()
{
  if (!m_session.recordedThisFrame())
  {
    // Nothing drew, so every window keeps the frame it is already showing
    // and the passes wait for the next one.
    m_recording.clear();
    return;
  }
  Submission job;
  job.frame = rive::cmd::takeFrame(m_session);
  job.targets = std::move(m_recording);
  m_recording.clear();
  job.passes = std::move(m_passes);
  m_passes.clear();
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (Hold& hold : m_held)
    {
      hold.claimed = hold.claimed || names(job.targets, hold.window);
    }
    m_queue.push_back(std::move(job));
    m_inFlight++;
  }
  m_hasWork.notify_one();
}

void DeferredPresenter::drain()
{
  bool dropped;
  {
    std::unique_lock<std::mutex> lock(m_mutex);
    dropped = !m_wanted.empty();
    m_wanted.clear();
    m_idle.wait(lock, [this] {
      return m_queue.empty() && !m_replaying && m_acquiring == nullptr;
    });
    // A held frame is never presented; the window's next beginFrame
    // releases it first.
    m_held.clear();
    m_started.clear();
  }
  if (dropped)
  {
    // The UI thread may be waiting on the wake that request owed it.
    wakeLoop();
  }
}

void DeferredPresenter::removeWindow(Window* window)
{
  {
    std::unique_lock<std::mutex> lock(m_mutex);
    for (auto& job : m_queue)
    {
      job.targets.erase(
          std::remove_if(
              job.targets.begin(),
              job.targets.end(),
              [window](const PresentTarget& t) { return t.window == window; }),
          job.targets.end());
    }
    m_wanted.erase(
        std::remove(m_wanted.begin(), m_wanted.end(), window),
        m_wanted.end());
    m_started.erase(
        std::remove(m_started.begin(), m_started.end(), window),
        m_started.end());
    // Queued frames no longer name it, so waiting out the one in flight is
    // enough to know playback is done with the surface.
    m_idle.wait(lock, [this, window] {
      return !m_replaying && m_acquiring != window;
    });
    m_held.erase(
        std::remove_if(
            m_held.begin(),
            m_held.end(),
            [window](const Hold& hold) { return hold.window == window; }),
        m_held.end());
  }
  for (size_t i = 0; i < m_targets.size(); i++)
  {
    if (m_targets[i]->window != window)
    {
      continue;
    }
    m_session.abandonTargetFrame(m_targets[i]->target);
    m_session.releaseScreenTarget(m_targets[i]->target);
    m_targets.erase(m_targets.begin() + i);
    break;
  }
  m_recording.erase(
      std::remove_if(
          m_recording.begin(),
          m_recording.end(),
          [window](const PresentTarget& t) { return t.window == window; }),
      m_recording.end());
}

void DeferredPresenter::playbackLoop()
{
#if defined(__APPLE__)
  pthread_setname_np("evi.deferred.playback");
#endif
  for (;;)
  {
    Submission job;
    Window* wanted = nullptr;
    {
      std::unique_lock<std::mutex> lock(m_mutex);
      m_hasWork.wait(lock, [this] {
        return m_stop || !m_queue.empty() || !m_wanted.empty();
      });
      if (m_stop)
      {
        // Teardown is under way, so whatever is queued would replay
        // into surfaces and a context already on their way out.
        m_queue.clear();
        m_inFlight = 0;
        lock.unlock();
        m_idle.notify_all();
        return;
      }
      // A recorded frame goes out before the next one's drawable is taken.
      if (m_queue.empty())
      {
        wanted = m_wanted.front();
        m_wanted.erase(m_wanted.begin());
        m_acquiring = wanted;
      }
      else
      {
        job = std::move(m_queue.front());
        m_queue.pop_front();
        m_replaying = true;
      }
    }
    if (wanted != nullptr)
    {
      hold(wanted);
      continue;
    }
    replay(job);
    bool wake;
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      m_replaying = false;
      m_inFlight--;
      wake = std::exchange(m_wakeWhenFree, false);
      wake = unclaim(job.targets) || wake;
    }
    m_idle.notify_all();
    if (wake)
    {
      wakeLoop();
    }
  }
}

bool DeferredPresenter::unclaim(const std::vector<PresentTarget>& targets)
{
  bool any = false;
  for (Hold& hold : m_held)
  {
    if (!hold.claimed || !names(targets, hold.window))
    {
      continue;
    }
    hold.claimed = false;
    m_wanted.erase(
        std::remove(m_wanted.begin(), m_wanted.end(), hold.window),
        m_wanted.end());
    any = true;
  }
  return any;
}

void DeferredPresenter::wakeLoop()
{
  if (void (*wake)() = m_wake.load(); wake != nullptr)
  {
    wake();
  }
}

void DeferredPresenter::hold(Window* window)
{
  Frame* frame;
  {
    // The frame keeps its drawable and command buffer past this pool.
    rive::gpu::ScopedAutoreleasePool pool;
    frame = window->beginFrame();
  }
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_acquiring = nullptr;
    m_held.push_back({.window = window, .frame = frame});
  }
  m_idle.notify_all();
  wakeLoop();
}

Frame* DeferredPresenter::beginFrame(Window* window)
{
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto it = m_held.begin(); it != m_held.end(); ++it)
    {
      if (it->window == window)
      {
        Frame* frame = it->frame;
        m_held.erase(it);
        return frame;
      }
    }
  }
  return window->beginFrame();
}

void DeferredPresenter::replay(Submission& job)
{
  // The playback thread has no run loop, so autoreleased drawables and
  // command buffers only drain here.
  rive::gpu::ScopedAutoreleasePool pool;
  for (auto& pass : job.passes)
  {
    pass->run();
  }
  // Freed here, where a pass's GPU resources may be let go.
  job.passes.clear();
  bool sawUnknownTarget = false;
  Sink sink(this, job.targets, sawUnknownTarget);
  m_replayer.replayFrame(job.frame, sink);
  sink.present();
  if (m_replayer.droppedDraws() != 0 && !sawUnknownTarget && m_dropReports < 16)
  {
    m_dropReports++;
    fprintf(
        stderr,
        "evi deferred: %u draws dropped at replay\n",
        m_replayer.droppedDraws());
  }
}

} // namespace evi
