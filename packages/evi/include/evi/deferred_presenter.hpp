#ifndef _EVI_DEFERRED_PRESENTER_HPP_
#define _EVI_DEFERRED_PRESENTER_HPP_

#include "evi/backend.hpp"
#include "rive/renderer/cmd/deferred_replayer.hpp"
#include "rive/renderer/cmd/deferred_session.hpp"
#include <atomic>
#include <condition_variable>
#include <cstdio>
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
/// Paced, playback takes a window's drawable before the UI thread records
/// into it, so a frame's input is read once there is somewhere to show it.
/// Only a window's first frame, and its first after a drain, records ahead
/// of its drawable. EVI_DEFERRED_PACED=0 restores the queue, where the UI
/// thread records up to two frames ahead.
///
/// EVI_DEFERRED_LATENCY=<file.csv> writes a row per frame that reached a
/// display which says when, in evi::hostTime() seconds: when its recording
/// began and was submitted, when playback took it, had its drawable, had
/// replayed its draws and had presented, and when it was shown.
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
  /// The same, for what records another recorder's frames into it.
  rive::cmd::DeferredSession& session() { return m_session; }

  /// False while the window has nowhere to show a frame, and then playback
  /// wakes the main thread once it has. Callers skip the window's tick
  /// before recording anything: the stream is stateful, so an already
  /// recorded frame can never be dropped.
  bool canAccept(Window* window);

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

  /// Waits out every queued and in flight frame, keeping the targets, and
  /// forgets every drawable held for a recording. For callers about to
  /// mutate a live surface, such as a resize.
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
    // For the latency log.
    double recordedAt;
    double submittedAt;
  };

private:
  class RecordFrame;
  class Sink;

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
    double recordedAt = 0;
    std::unique_ptr<RecordFrame> frame;
  };

  // A drawable playback took ahead of the window's recording. A null frame
  // is a window that had none to give, whose recording still has to replay.
  struct Hold
  {
    Window* window;
    Frame* frame;
    // A submitted recording is on its way to this drawable.
    bool claimed = false;
  };

  TargetState* stateFor(Window* window);
  void submit();
  void playbackLoop();
  void hold(Window* window);
  // Leaves a drawable its recording never opened to the window's next one.
  // True where there was one.
  bool unclaim(const std::vector<PresentTarget>& targets);
  void wakeLoop();
  void replay(Submission& job);
  // The drawable held for the window, or a new one where none was.
  Frame* beginFrame(Window* window);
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
  bool m_wakeWhenFree = false;
  const bool m_paced;
  // Windows the UI thread wants a drawable for, oldest first.
  std::vector<Window*> m_wanted;
  std::vector<Hold> m_held;
  // Windows given a frame ahead since the last drain, which wait on a
  // drawable from then on.
  std::vector<Window*> m_started;
  Window* m_acquiring = nullptr;
  std::atomic<void (*)()> m_wake{nullptr};
  // Playback thread only; caps the dropped draw complaint.
  uint32_t m_dropReports = 0;
  bool m_stop = false;
  // Null unless EVI_DEFERRED_LATENCY names a file.
  FILE* m_latencyLog = nullptr;
  std::thread m_thread;
};

} // namespace evi
#endif
