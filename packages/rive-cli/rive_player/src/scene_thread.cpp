#ifdef RIVE_CANVAS

#include "rive_cli/player/scene_thread.hpp"
#include "rive_cli/player/deferred_display.hpp"

#include "evi/graphics_context.hpp"
#include "rive/animation/state_machine_instance.hpp"
#include "rive/async/job_pool.hpp"
#include "rive/async/work_pool.hpp"
#include "rive/renderer/scoped_autorelease_pool.hpp"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#if defined(__APPLE__)
#include <pthread.h>
#endif

namespace rive::cli
{
namespace
{
// Takes the scene's lines on its thread and gives them out on the sink's.
class QueuedLog : public LogSink
{
public:
  void appendSystem(const std::string& message) override
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_lines.push_back({true, {}, 0, message, false});
  }

  void appendConsole(
      const std::string& script,
      uint32_t line,
      const std::string& message,
      bool isError) override
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_lines.push_back({false, script, line, message, isError});
  }

  void flush(LogSink& sink)
  {
    std::vector<Line> lines;
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      lines.swap(m_lines);
    }
    for (const Line& line : lines)
    {
      if (line.system)
        sink.appendSystem(line.message);
      else
        sink.appendConsole(line.script, line.line, line.message, line.isError);
    }
  }

private:
  struct Line
  {
    bool system;
    std::string script;
    uint32_t line;
    std::string message;
    bool isError;
  };
  std::mutex m_mutex;
  std::vector<Line> m_lines;
};

// A surface's place in `slots`, made on the way.
template <typename T> T& slot(std::vector<T>& slots, uint32_t surface)
{
  if (slots.size() <= surface)
    slots.resize(surface + 1);
  return slots[surface];
}
} // namespace

struct SceneThread::Impl
{
  using Task = std::function<void(SceneView&)>;
  // A debugger's scripts are slow, and some run on with no budget.
  static constexpr std::chrono::milliseconds kPatience{16};
  // How long a window's frame waits for a spliced one it asked for.
  static constexpr std::chrono::milliseconds kCatchUp{6};

  // The frame the showing thread wants next. One at most waits: asked again
  // before the scene gets to it, the time adds up and the newer box wins.
  struct Wanted
  {
    bool pending = false;
    AABB box;
    float scale = 1;
    double elapsed = 0;
  };
  // What a surface draws in place of the scene, and whether that just
  // changed.
  struct Staged
  {
    std::shared_ptr<Stage> stage;
    bool fresh = false;
  };

  Impl(
      evi::GraphicsContext* gc,
      LogSink& sink,
      Companion* companion,
      const char* name,
      bool splice)
      : graphics(gc)
      , sink(sink)
      , companion(companion)
      , name(name)
      , preview(gc, splice)
      , thread(LaneThread::start([this] { loop(); }))
  {}

  void end()
  {
    Companion* last;
    {
      std::lock_guard<std::mutex> lock(mutex);
      stop = true;
      last = companion;
    }
    work.notify_all();
    if (last != nullptr)
      last->release();
    thread.join();
  }

  // On the scene's thread.
  void accompany(SceneView& scene, Companion* next)
  {
    if (companion != nullptr)
    {
      companion->leave(scene);
      companion->detach();
    }
    {
      std::lock_guard<std::mutex> lock(mutex);
      companion = next;
    }
    if (next != nullptr)
      next->attach(scene);
  }

  // Waits for `done`, short of `limit`. False when it gave up, which with a
  // companion is past kPatience at most, and at once on a thread it holds.
  template <typename Done>
  bool await(
      std::unique_lock<std::mutex>& lock,
      std::optional<std::chrono::milliseconds> limit,
      Done done)
  {
    if (companion == nullptr)
    {
      if (limit)
        return idle.wait_for(lock, *limit, done);
      idle.wait(lock, done);
      return true;
    }
    const auto end = std::chrono::steady_clock::now() +
                     std::min(limit.value_or(kPatience), kPatience);
    while (!done())
    {
      if (companion->holding() || std::chrono::steady_clock::now() >= end)
        return false;
      // The companion does not say when it starts to hold.
      idle.wait_for(lock, std::chrono::milliseconds(4));
    }
    return true;
  }

  // The task's place in line, which finished reaches once it has run.
  uint64_t enqueue(Task task)
  {
    uint64_t serial;
    {
      std::lock_guard<std::mutex> lock(mutex);
      tasks.push_back(std::move(task));
      serial = ++posted;
    }
    work.notify_one();
    return serial;
  }

  void loop()
  {
#if defined(__APPLE__)
    pthread_setname_np(name);
#endif
    play();
    staged.clear();
    // After the scene, whose resources the recording holds.
    preview.endRecording();
    if (companion != nullptr)
      companion->detach();
  }

  void play()
  {
    // A poll runs the work it finds and its callbacks, and the showing
    // thread polls too: this scene's work stays in a pool of this thread's.
    rive_useThreadWorkPool();
    // Before the scene, whose callback sets it.
    bool replaced = false;
    SceneView scene(log, /*forceInlineReplay=*/true);
    if (companion != nullptr)
      companion->attach(scene);
    scene.onCreate(graphics, nullptr, preview.importFactory());
    scene.setCursorCallback([this](evi::CursorShape shape) {
      std::lock_guard<std::mutex> lock(mutex);
      state.cursor = shape;
    });
    scene.setSceneChangedCallback([&replaced] { replaced = true; });
    for (;;)
    {
      // Scene code can leave autoreleased objects, and this thread has no
      // run loop to drain them.
      gpu::ScopedAutoreleasePool pool;
      std::deque<Task> ready;
      std::vector<Wanted> frame;
      uint64_t taken, frames;
      std::chrono::steady_clock::time_point woke;
      bool flushing;
      {
        std::unique_lock<std::mutex> lock(mutex);
        idle.notify_all();
        work.wait(lock, [this] {
          return stop || drain || flush || !tasks.empty() || wants;
        });
        // What was posted still runs, since run() may be waiting on it.
        if (stop && tasks.empty())
          return;
        ready.swap(tasks);
        taken = posted;
        frames = asked;
        woke = std::chrono::steady_clock::now();
        frame.swap(wanted);
        wants = false;
        flushing = std::exchange(flush, false);
        drain = false;
      }
      if (companion != nullptr)
        companion->turn(scene);
      for (Task& task : ready)
        task(scene);
      // Time asked of the scene before it was replaced was the old one's.
      if (std::exchange(replaced, false))
        slot(staged, 0).fresh = true;
      for (uint32_t surface = 0; surface < staged.size(); surface++)
      {
        if (!std::exchange(staged[surface].fresh, false))
          continue;
        if (surface < frame.size())
          frame[surface].elapsed = 0;
        // A panel's surface shows again once the panel there now asks.
        if (surface != 0 && surface < shown.size())
          shown[surface].pending = false;
        std::lock_guard<std::mutex> lock(mutex);
        if (surface < wanted.size())
          wanted[surface].elapsed = 0;
      }
      bool recording = false;
      for (uint32_t surface = 0; surface < frame.size(); surface++)
      {
        if (!frame[surface].pending)
          continue;
        recording = true;
        slot(shown, surface) = frame[surface];
      }
      for (uint32_t surface = 0; recording && surface < shown.size(); surface++)
      {
        const bool asked = surface < frame.size() && frame[surface].pending;
        // Spliced, one frame holds every surface's draws, so a surface that
        // changed has the others drawn again as they are.
        if (!asked && !(preview.spliced() && shown[surface].pending))
          continue;
        if (!asked)
          shown[surface].elapsed = 0;
        record(scene, surface, shown[surface], frames);
      }
      if (recording)
        preview.endFrame();
      else if (flushing)
        preview.flush();
      scene.drainConsole();
      State told;
      told.transform = scene.embeddedTransform();
      told.wantsKeyboard = scene.expectsKeyboard();
      // Before the lock: a stage may block to answer.
      if (!staged.empty() && staged[0].stage)
        staged[0].stage->tell(told);
      std::lock_guard<std::mutex> lock(mutex);
      state.transform = told.transform;
      state.wantsKeyboard = told.wantsKeyboard;
      finished = taken;
      drawn = frames;
      // A turn this short is worth the showing thread's wait again.
      if (recording && std::chrono::steady_clock::now() - woke <= kCatchUp)
        late = false;
    }
  }

  void record(
      SceneView& scene,
      uint32_t surface,
      const Wanted& frame,
      uint64_t serial)
  {
    Stage* stage = surface < staged.size() ? staged[surface].stage.get()
                                           : nullptr;
    // Only the first surface has the scene to draw.
    if (stage == nullptr && surface != 0)
      return;
    const auto width = static_cast<uint32_t>(
        std::ceil(frame.box.width() * frame.scale));
    const auto height = static_cast<uint32_t>(
        std::ceil(frame.box.height() * frame.scale));
    if (width == 0 || height == 0)
      return;
    preview.record(
        width,
        height,
        [&](Renderer& renderer) {
          renderer.save();
          // Spliced, the window's own scale is what it is drawn under.
          if (!preview.spliced())
            renderer.scale(frame.scale, frame.scale);
          renderer.translate(-frame.box.minX, -frame.box.minY);
          Picture picture{serial, frame.box};
          if (stage)
            picture.told = stage->draw(renderer, frame.box, frame.elapsed);
          else
            scene.drawInto(
                renderer,
                nullptr,
                frame.box,
                frame.scale,
                frame.elapsed);
          renderer.restore();
          // Ahead of its record, so whoever takes that finds this.
          std::lock_guard<std::mutex> lock(mutex);
          pictures.push_back({surface, std::move(picture)});
        },
        surface,
        frame.scale);
  }

  // On the showing thread: spliced, the window's frame waits a little for the
  // frames asked up to `serial`, so they land in the frame that asked.
  void waitFor(std::unique_lock<std::mutex>& lock, uint64_t serial)
  {
    // One that was late is not waited for again until it is on time.
    if (drawn >= serial)
      late = false;
    else if (!late)
      late = !await(lock, kCatchUp, [&] { return drawn >= serial; });
  }

  // Ahead of the first picture a window's frame draws, for what was asked
  // with no wait since.
  void catchUp()
  {
    if (!preview.takes())
      return;
    {
      std::unique_lock<std::mutex> lock(mutex);
      waitFor(lock, asked);
    }
    present(nullptr);
  }

  // On the showing thread: hands on what was recorded, and with each record
  // its picture.
  void present(evi::Frame* frame)
  {
    size_t records = preview.present(frame);
    std::lock_guard<std::mutex> lock(mutex);
    for (; records > 0; --records)
    {
      auto& [surface, picture] = pictures.front();
      slot(handed, surface) = std::move(picture);
      pictures.pop_front();
    }
  }

  evi::GraphicsContext* graphics;
  LogSink& sink;
  // The scene thread's to change, under the mutex for the other to read.
  Companion* companion;
  const char* name;
  QueuedLog log;
  // Recorded into on the scene's thread, presented on the showing one.
  DeferredPreview preview;
  // The scene thread's own, by surface: what each draws, and the frame last
  // asked of it.
  std::vector<Staged> staged;
  std::vector<Wanted> shown;

  std::mutex mutex;
  std::condition_variable work, idle;
  std::deque<Task> tasks;
  // How many tasks were ever posted, and how many of them have run.
  uint64_t posted = 0, finished = 0;
  // By surface, and whether any of them is pending.
  std::vector<Wanted> wanted;
  bool wants = false;
  State state;
  // Asked by the showing thread: drain the scene's console, and take what a
  // scene that is not shown has recorded.
  bool drain = false, flush = false;
  // How many frames were ever asked for, and how many of them are drawn.
  uint64_t asked = 0, drawn = 0;
  // The frames recorded and yet to be handed on, each with its surface, and
  // the last that was of each surface.
  std::deque<std::pair<uint32_t, Picture>> pictures;
  std::vector<Picture> handed;
  // Under the mutex: a spliced frame the showing thread waited for came too
  // late.
  bool late = false;
  bool stop = false;
  // Last, so the thread starts with everything above made.
  LaneThread thread;
};

SceneThread::SceneThread(
    evi::GraphicsContext* gc,
    LogSink& sink,
    Companion* companion,
    const char* name,
    bool splice)
    : m_impl(std::make_unique<Impl>(gc, sink, companion, name, splice))
{}

bool SceneThread::spliced() const { return m_impl->preview.spliced(); }

// With m_impl still set: the thread's last tasks post to it as it ends.
SceneThread::~SceneThread() { m_impl->end(); }

void SceneThread::accompany(Companion* companion)
{
  auto& p = *m_impl;
  Companion* last;
  {
    std::lock_guard<std::mutex> lock(p.mutex);
    last = p.companion;
  }
  // A thread it held would never get to the change.
  if (last != nullptr)
    last->release();
  run([&p, companion](SceneView& scene) { p.accompany(scene, companion); });
}

void SceneThread::post(std::function<void(SceneView&)> work)
{
  m_impl->enqueue(std::move(work));
}

uint64_t SceneThread::stage(std::shared_ptr<Stage> stage, uint32_t surface)
{
  auto* impl = m_impl.get();
  impl->enqueue([impl, surface, stage = std::move(stage)](SceneView&) mutable {
    slot(impl->staged, surface) = {std::move(stage), true};
  });
  std::lock_guard<std::mutex> lock(impl->mutex);
  return impl->asked + 1;
}

void SceneThread::run(const std::function<void(SceneView&)>& work)
{
  auto& p = *m_impl;
  const uint64_t serial = p.enqueue(work);
  std::unique_lock<std::mutex> lock(p.mutex);
  p.idle.wait(lock, [&] { return p.finished >= serial; });
}

bool SceneThread::settle(std::optional<std::chrono::milliseconds> limit)
{
  auto& p = *m_impl;
  std::unique_lock<std::mutex> lock(p.mutex);
  const uint64_t serial = p.posted;
  return p.await(lock, limit, [&] { return p.finished >= serial; });
}

void SceneThread::render(
    evi::Frame* frame,
    const AABB& box,
    float scale,
    double elapsed,
    bool shown,
    uint32_t surface)
{
  if (frame == nullptr)
    return;
  auto& p = *m_impl;
  {
    std::unique_lock<std::mutex> lock(p.mutex);
    auto& wanted = slot(p.wanted, surface);
    wanted.pending = true;
    wanted.box = box;
    wanted.scale = scale;
    wanted.elapsed += elapsed;
    p.wants = true;
    const uint64_t mine = ++p.asked;
    p.work.notify_one();
    // An immediate window replays in its own frame, so it waits for the
    // scene's, and for no more of the tasks that go on after it.
    if (shown && p.graphics->deferredPresenter() == nullptr)
      p.await(lock, std::nullopt, [&] { return p.drawn >= mine; });
    else if (shown && p.preview.takes())
      p.waitFor(lock, mine);
  }
  p.present(frame);
}

void SceneThread::present(evi::Frame* frame)
{
  if (frame == nullptr)
    return;
  {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->flush = true;
  }
  m_impl->work.notify_one();
  m_impl->present(frame);
}

SceneThread::Picture SceneThread::handed(uint32_t surface) const
{
  std::lock_guard<std::mutex> lock(m_impl->mutex);
  return surface < m_impl->handed.size() ? m_impl->handed[surface] : Picture{};
}

void SceneThread::draw(
    Renderer& renderer,
    float x,
    float y,
    float width,
    float height,
    uint32_t surface)
{
  m_impl->catchUp();
  m_impl->preview.draw(renderer, x, y, width, height, surface);
}

SceneThread::State SceneThread::state() const
{
  std::lock_guard<std::mutex> lock(m_impl->mutex);
  return m_impl->state;
}

void SceneThread::flushLog()
{
  {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->drain = true;
  }
  m_impl->work.notify_one();
  m_impl->log.flush(m_impl->sink);
}

} // namespace rive::cli

#endif // RIVE_CANVAS
