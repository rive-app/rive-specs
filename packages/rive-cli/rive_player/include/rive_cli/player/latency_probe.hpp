#ifndef _RIVE_CLI_LATENCY_PROBE_HPP_
#define _RIVE_CLI_LATENCY_PROBE_HPP_

#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace rive::cli
{

// Measures how long pointer input takes to reach the screen. Each pointer
// event is stamped as it arrives, and the next frame recorded after it
// carries it. The frame is stamped at each stage on its way out: recording
// starts, it is queued, the render thread picks it up, gets a drawable,
// commits, and the display shows it. One CSV row per event, plus one per
// frame that carried none, all in evi::hostTime() seconds, so any split of
// the stages can be worked out afterwards.
//
//   RIVE_LATENCY_PROBE=<file.csv>   turns it on
//   RIVE_LATENCY_PROBE_SYNTH=<hz>   also feeds a circling pointer at that
//                                   rate, so runs can share the same input
//
// pointerEvent, takeSynthetic and frameSubmitted run on the UI thread;
// replayStarted, drawableAcquired and committed on the render thread; a
// presented handler wherever the backend reports from.
class LatencyProbe : public std::enable_shared_from_this<LatencyProbe>
{
public:
  // Null unless RIVE_LATENCY_PROBE names a file it can write.
  static std::shared_ptr<LatencyProbe> fromEnvironment();

  LatencyProbe(FILE* out, double synthHz);
  ~LatencyProbe();

  // A pointer event reached the scene. Zero means the platform gave no
  // time, so the probe stamps it now.
  void pointerEvent(double timestamp);

  // A synthetic move, at the time it was due, at a fraction of the window's
  // width and height.
  struct SyntheticMove
  {
    double timestamp;
    float x;
    float y;
  };
  // Every synthetic move that fell due since the last call. Empty unless
  // RIVE_LATENCY_PROBE_SYNTH is set.
  std::vector<SyntheticMove> takeSynthetic();

  // The scene advanced by `seconds`, recorded or not; the next frame
  // queued carries the sum, which is how far its animation moved.
  void sceneAdvanced(double seconds);

  // A recorded frame was queued for the render thread, carrying every event
  // since the last one. Returns the id the other stages name it by.
  uint64_t frameSubmitted(double recordStart);
  void replayStarted(uint64_t frame);
  // At `when`, or now if zero: a paced render thread takes its drawable
  // before the frame it draws exists.
  void drawableAcquired(uint64_t frame, double when = 0);
  void committed(uint64_t frame);
  // For Frame::onPresented. Holds the probe alive until it is called.
  std::function<void(double)> presentedHandler(uint64_t frame);
  // The frame never reached a drawable, so it will never be shown.
  void abandoned(uint64_t frame);

  // Flushes the file and prints a summary. For the scene's teardown: frames
  // still on their way out can hold the probe past process exit.
  void finish();

private:
  struct FrameStages
  {
    std::vector<double> events;
    double advance = 0;
    double record = 0;
    double submit = 0;
    double replay = 0;
    double drawable = 0;
    double commit = 0;
  };

  void presented(uint64_t frame, double when);
  void writeRow(uint64_t id, const FrameStages&, double event, double shown);

  std::mutex m_mutex;
  FILE* m_out;
  std::vector<double> m_pending;
  std::map<uint64_t, FrameStages> m_frames;
  uint64_t m_nextFrame = 1;
  uint32_t m_unflushed = 0;
  std::vector<double> m_latencies;
  uint32_t m_dropped = 0;
  // Scene time since the last queued frame, and over the whole run.
  double m_pendingAdvance = 0;
  double m_advanced = 0;
  double m_firstSubmit = 0;
  double m_lastSubmit = 0;
  // Advances over 1/30 s in one call, where scripts that clamp their step
  // (pew's does) start losing time.
  uint32_t m_bigSteps = 0;
  double m_bigStepExcess = 0;
  uint32_t m_submitted = 0;

  double m_synthInterval = 0;
  double m_synthNext = 0;
  double m_synthStart = 0;
};

} // namespace rive::cli
#endif
