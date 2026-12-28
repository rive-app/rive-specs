#ifndef _RIVE_CLI_DEFERRED_DISPLAY_HPP_
#define _RIVE_CLI_DEFERRED_DISPLAY_HPP_

#ifdef RIVE_CANVAS

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace evi
{
class GraphicsContext;
class Window;
class Frame;
} // namespace evi

#include "rive/refcnt.hpp"
#include "rive/xr/xr_presenter.hpp"

namespace rive
{
class Factory;
class Renderer;
} // namespace rive

namespace rive::ore::cmd
{
struct OreCapture;
}

namespace rive::cli
{

class LatencyProbe;

// Owns the process-wide DeferredSession the file records into and the render
// thread that replays snapshots to the evi window. The main thread records and
// queues; the render thread acquires the drawable, replays, and presents, so
// nextDrawable's vsync wait never blocks recording.
//
// Fully pimpl'd: the cmd layer compiles rtti-off like the runtime, and rive-cli
// TUs compile rtti-on for Luau Analysis, so only deferred_display.cpp may
// instantiate session types.
class DeferredDisplay
{
public:
  // inlineReplay records and replays on the calling thread, for platforms
  // with no second thread to hand the frame to.
  DeferredDisplay(
      evi::GraphicsContext* graphics,
      evi::Window* window,
      bool inlineReplay);
  ~DeferredDisplay();

  // The session as import factory, so file resources and scripted GPU work
  // record instead of touching the device.
  rive::Factory* importFactory();

  // The session's persistent recorder for the window's render target.
  rive::Renderer* screenRenderer();

  // Waits up to seconds for room in the queue and says whether there is
  // any, so the caller can skip recording a frame instead of blocking in
  // endRecordAndSubmit: the render thread can sit a second in nextDrawable
  // when the window is covered. Zero only checks.
  bool waitForSlot(double seconds);

  // Whether the render thread takes its drawable before a frame is
  // recorded: a free slot then means the display wants a frame now, and
  // waiting about a refresh for one is the normal case.
  bool paced() const;

  bool hasRecordedPasses() const;

  // A headset for every display made after this to show through, null for
  // none. Set before the display is made.
  static void setXRPresenter(XRPresenter* presenter);
  static XRPresenter* xrPresenter();
  // Whether there is a headset, real or simulated: the caller then owes
  // each recorded frame the artboard's xrDraw.
  bool hasXR() const;
  // True when a session started, ended, or gained or lost attention since the
  // last call. Call it after beginRecord, which latches the headset.
  bool pollXRSession();

  // Where the wearer points on the panel, in window pixels, and whether they
  // press. False when nothing points at it.
  bool headsetPanelPointer(float point[2], bool* pressed) const;

  // Whether RIVE_XR_VIEWS has the window stand in for a headset. The caller
  // then owes each recorded frame the artboard's xrDraw.
  bool simulatesXR() const;
  // Call before another file's scripts init so the headset forgets what the
  // last file asked.
  void resetXRForFile();
  // Turns a point of the window, in pixels, into the point of the 2D content
  // the simulated panel shows there. False where the panel is not.
  bool simulatedPanelPoint(float point[2]) const;
  // The mouse is the simulated headset's one input source: where it is, in
  // window pixels, and whether its button is down.
  void setSimulatedPointer(float x, float y);
  void setSimulatedSelect(bool pressed);

  // Frame boundary on the recording side. beginRecord opens the session
  // window; endRecordAndSubmit snapshots and queues the frame, blocking
  // while the queue is full so a recorded frame is never dropped.
  void beginRecord();
  void endRecordAndSubmit();

  // Blocks until every queued frame has replayed. Required before tearing
  // down a file whose resources the queued frames still reference.
  void drain();

  // Who hears what replay could not do, on the recording thread as a frame
  // begins and after a drain.
  void onReplayFailure(std::function<void(const std::string&)> handler);

  // Stamps every frame queued from here on through the probe's stages.
  // Threaded replay only.
  void setLatencyProbe(std::shared_ptr<LatencyProbe> probe);

  // Records one frame against its own render target and replays it into
  // window cleared to clearColor, leaving the pixels there for readback.
  // Drains first, then replays on the calling thread, because the replay
  // borrows the render context the display thread otherwise owns. `views`
  // shows the frame as the simulated headset would, when one has a session.
  bool capture(
      evi::Window* window,
      uint32_t clearColor,
      const std::function<void(rive::Renderer*)>& record,
      bool views = false);

  // Follows the GPU work of every frame from here on, so one can be
  // captured. Call before the first frame.
  void followGpuFrames();
  // Hands `done` the GPU work of the next frame replayed, with what it
  // takes to recreate everything live when it began, on the thread that
  // replays it. False where frames are not followed.
  bool captureNextGpuFrame(
      std::function<void(rive::ore::cmd::OreCapture)> done);

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

// Embedded hosts render before opening their UI frame, then composite the
// resulting image. Keeps canvas replay out of the host's active Rive frame.
// Under a window that records its frames, playback does that rendering,
// ahead of the frame that composites it.
class DeferredPreview
{
public:
  // `splice` asks for no canvas where the window records its frames: what is
  // recorded goes into the window's own stream, drawn where the window draws
  // it.
  explicit DeferredPreview(evi::GraphicsContext*, bool splice = false);
  ~DeferredPreview();
  // Whether it got that.
  bool spliced() const;
  // Spliced: whether present() has a frame's draws to give the window still,
  // which it has until the window draws the frame before.
  bool takes() const;
  rive::Factory* importFactory();
  void render(
      evi::Frame*,
      uint32_t width,
      uint32_t height,
      const std::function<void(rive::Renderer&)>& draw);
  // The two halves of render, for a scene on a thread of its own. That
  // thread records, and is the only one to use importFactory; the host's
  // thread presents what was recorded since it last did, and returns how
  // many of record's frames that was. Each surface is a picture of its own.
  // Spliced, a record draws in points, `scale` pixels each, and every
  // surface's goes in the one frame endFrame() closes.
  void record(
      uint32_t width,
      uint32_t height,
      const std::function<void(rive::Renderer&)>& draw,
      uint32_t surface = 0,
      float scale = 1);
  void endFrame();
  size_t present(evi::Frame*);
  // Takes what was recorded outside a frame, on the recording thread. It
  // holds no draws, so the canvas keeps its picture.
  void flush();
  // Ends the recording on the thread that made it, for a preview that is
  // destroyed on another.
  void endRecording();
  void draw(
      rive::Renderer&,
      float x,
      float y,
      float width,
      float height,
      uint32_t surface = 0);

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

} // namespace rive::cli

#endif // RIVE_CANVAS
#endif
