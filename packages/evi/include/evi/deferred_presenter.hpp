#ifndef _EVI_DEFERRED_PRESENTER_HPP_
#define _EVI_DEFERRED_PRESENTER_HPP_

#include "evi/backend.hpp"
#include "rive/renderer/cmd/deferred_replayer.hpp"
#include "rive/renderer/cmd/deferred_session.hpp"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace evi
{

class Frame;
class Window;

/// Work playback does ahead of the frame it was queued with, such as
/// rendering a texture that frame samples.
class DeferredPrePass
{
public:
  virtual ~DeferredPrePass() = default;

  /// Runs whether or not the window has a drawable, since a pass may carry a
  /// recording that cannot be dropped. Its work goes in command buffers of
  /// its own.
  virtual void run() = 0;
};

/// Splits window rendering in two. The UI thread records a window's draws into
/// the session; a playback thread acquires that window's drawable, replays the
/// recording into it, and presents. Recording touches no GPU, so input and
/// layout never wait on the swapchain.
///
/// One session per render context: windows are screen targets within it. The
/// platform loop opens and closes one window at a time, so each close submits
/// that window's frame on its own and the queue bound scales with the number
/// of targets sharing the session.
class DeferredPresenter
{
public:
  explicit DeferredPresenter(rive::gpu::RenderContext* rc);
  ~DeferredPresenter();

  /// Every resource a recorded draw names must come from here.
  rive::Factory* factory() { return &m_session; }

  /// False while playback is behind, and then playback wakes the main
  /// thread once it catches up. Callers skip the whole tick before recording
  /// anything: the stream is stateful, so an already recorded frame can
  /// never be dropped.
  bool canAccept() const;

  /// What playback calls, from its own thread, once it can take a frame
  /// canAccept refused: the platform loop's way to end its wait.
  void setWake(void (*wake)()) { m_wake = wake; }

  /// Opens this window's recording for the tick, registering it as a replay
  /// target on first sight. Null once the window is gone.
  Frame* beginRecord(Window* window);

  /// Closes the window's recording and submits it, since the platform loop
  /// leaves no other window's recording open across the call.
  void endRecord(Window* window);

  /// Queues work for playback to run before it replays the frame being
  /// recorded.
  void addPrePass(std::unique_ptr<DeferredPrePass> pass);

  /// Waits out every queued and in flight frame, keeping the targets. For
  /// callers about to mutate a live surface, such as a resize.
  void drain();

  /// Waits out any playback still naming the window, then forgets it.
  void removeWindow(Window* window);

  /// One window's slot in a recorded frame, as the playback thread sees it.
  struct PresentTarget
  {
    Window* window;
    uint64_t target;
    uint32_t clearColor;
    RenderMode mode;
  };

private:
  class RecordFrame;

  struct Submission
  {
    rive::cmd::DeferredFrame frame;
    std::vector<PresentTarget> targets;
    std::vector<std::unique_ptr<DeferredPrePass>> passes;
  };

  struct TargetState
  {
    Window* window = nullptr;
    uint64_t target = 0;
    uint32_t clearColor = 0;
    RenderMode mode = RenderMode::Default;
    std::unique_ptr<RecordFrame> frame;
  };

  TargetState* stateFor(Window* window);
  void submit();
  void playbackLoop();
  void replay(Submission& job);
  size_t maxQueued() const;

  rive::gpu::RenderContext* m_renderContext;
  rive::cmd::DeferredSession m_session;
  // Reused so replayed resources stay resident on the playback thread.
  rive::cmd::DeferredReplayer m_replayer;
  // UI thread only; the playback thread reads window pointers through the
  // per submission copies instead.
  std::vector<std::unique_ptr<TargetState>> m_targets;
  std::vector<PresentTarget> m_recording;
  std::vector<std::unique_ptr<DeferredPrePass>> m_passes;

  mutable std::mutex m_mutex;
  std::condition_variable m_hasWork;
  std::condition_variable m_idle;
  std::deque<Submission> m_queue;
  size_t m_inFlight = 0;
  bool m_replaying = false;
  mutable bool m_wakeWhenFree = false;
  std::atomic<void (*)()> m_wake{nullptr};
  // Playback thread only; caps the dropped draw complaint.
  uint32_t m_dropReports = 0;
  bool m_stop = false;
  std::thread m_thread;
};

} // namespace evi
#endif
