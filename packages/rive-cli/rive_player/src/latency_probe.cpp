#include "rive_cli/player/latency_probe.hpp"

#include "evi/host_time.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace rive::cli
{
namespace
{
// One lap of the synthetic pointer, in seconds.
constexpr double kSynthPeriod = 2.0;
// Rows written between flushes, so a run that is killed keeps most of them.
constexpr uint32_t kFlushEvery = 120;
// One advance longer than this is where scripts that clamp their step to
// 1/30 s start losing time.
constexpr double kBigStep = 1.0 / 30.0 + 0.0005;
} // namespace

std::shared_ptr<LatencyProbe> LatencyProbe::fromEnvironment()
{
  const char* path = getenv("RIVE_LATENCY_PROBE");
  if (path == nullptr || path[0] == '\0')
  {
    return nullptr;
  }
  FILE* out = fopen(path, "w");
  if (out == nullptr)
  {
    fprintf(stderr, "latency probe: cannot write %s\n", path);
    return nullptr;
  }
  double synthHz = 0;
  if (const char* hz = getenv("RIVE_LATENCY_PROBE_SYNTH"))
  {
    synthHz = std::max(0.0, strtod(hz, nullptr));
  }
  auto knob = [](const char* name) {
    const char* value = getenv(name);
    return value != nullptr ? value : "default";
  };
  fprintf(
      stderr,
      "latency probe: writing %s (queue depth %s, drawables %s, display "
      "sync %s, paced %s, synthetic %s)\n",
      path,
      knob("RIVE_DEFERRED_QUEUE_DEPTH"),
      knob("EVI_MAX_DRAWABLES"),
      knob("EVI_DISPLAY_SYNC"),
      knob("RIVE_DEFERRED_PACED"),
      synthHz > 0 ? "on" : "off");
  return std::make_shared<LatencyProbe>(out, synthHz);
}

LatencyProbe::LatencyProbe(FILE* out, double synthHz)
    : m_out(out)
    , m_synthInterval(synthHz > 0 ? 1.0 / synthHz : 0)
{
  fprintf(
      m_out,
      "frame,event,record,submit,replay,drawable,commit,presented,advance\n");
}

LatencyProbe::~LatencyProbe() { fclose(m_out); }

void LatencyProbe::finish()
{
  std::lock_guard<std::mutex> lock(m_mutex);
  fflush(m_out);
  m_unflushed = 0;
  double span = m_lastSubmit - m_firstSubmit;
  if (span > 0)
  {
    fprintf(
        stderr,
        "latency probe: %u frames in %.1f s (%.1f fps), scene clock ran at "
        "%.1f%% of real time; %u advances over 1/30 s carried %.2f s a "
        "clamping script drops\n",
        m_submitted,
        span,
        (m_submitted - 1) / span,
        100.0 * m_advanced / span,
        m_bigSteps,
        m_bigStepExcess);
  }
  if (m_latencies.empty())
  {
    return;
  }
  std::vector<double> sorted = m_latencies;
  std::sort(sorted.begin(), sorted.end());
  auto at = [&sorted](double q) {
    size_t i = std::min(
        sorted.size() - 1,
        (size_t)(q * (double)(sorted.size() - 1) + 0.5));
    return sorted[i] * 1000.0;
  };
  fprintf(
      stderr,
      "latency probe: %zu events, input to screen p50 %.1f ms, p95 %.1f "
      "ms, max %.1f ms; %u frames never shown\n",
      sorted.size(),
      at(0.5),
      at(0.95),
      sorted.back() * 1000.0,
      m_dropped);
}

void LatencyProbe::pointerEvent(double timestamp)
{
  std::lock_guard<std::mutex> lock(m_mutex);
  m_pending.push_back(timestamp != 0 ? timestamp : evi::hostTime());
}

std::vector<LatencyProbe::SyntheticMove> LatencyProbe::takeSynthetic()
{
  std::vector<SyntheticMove> moves;
  if (m_synthInterval <= 0)
  {
    return moves;
  }
  double now = evi::hostTime();
  // The clock starts with the first frame that asks, so the build and load
  // before it do not land as one burst of stale moves.
  if (m_synthStart == 0)
  {
    m_synthStart = now;
    m_synthNext = now;
  }
  for (; m_synthNext <= now; m_synthNext += m_synthInterval)
  {
    double angle = 2.0 * M_PI * (m_synthNext - m_synthStart) / kSynthPeriod;
    moves.push_back(
        {m_synthNext,
         (float)(0.5 + 0.3 * std::cos(angle)),
         (float)(0.5 + 0.3 * std::sin(angle))});
  }
  return moves;
}

void LatencyProbe::sceneAdvanced(double seconds)
{
  std::lock_guard<std::mutex> lock(m_mutex);
  m_pendingAdvance += seconds;
  m_advanced += seconds;
  if (seconds > kBigStep)
  {
    m_bigSteps++;
    m_bigStepExcess += seconds - kBigStep;
  }
}

uint64_t LatencyProbe::frameSubmitted(double recordStart)
{
  double now = evi::hostTime();
  std::lock_guard<std::mutex> lock(m_mutex);
  uint64_t id = m_nextFrame++;
  FrameStages& stages = m_frames[id];
  stages.events.swap(m_pending);
  stages.advance = m_pendingAdvance;
  m_pendingAdvance = 0;
  stages.record = recordStart;
  stages.submit = now;
  if (m_submitted++ == 0)
  {
    m_firstSubmit = now;
    m_advanced = 0;
  }
  m_lastSubmit = now;
  return id;
}

void LatencyProbe::replayStarted(uint64_t frame)
{
  double now = evi::hostTime();
  std::lock_guard<std::mutex> lock(m_mutex);
  auto it = m_frames.find(frame);
  if (it != m_frames.end())
  {
    it->second.replay = now;
  }
}

void LatencyProbe::drawableAcquired(uint64_t frame, double when)
{
  double now = when != 0 ? when : evi::hostTime();
  std::lock_guard<std::mutex> lock(m_mutex);
  auto it = m_frames.find(frame);
  if (it != m_frames.end())
  {
    it->second.drawable = now;
  }
}

void LatencyProbe::committed(uint64_t frame)
{
  double now = evi::hostTime();
  std::lock_guard<std::mutex> lock(m_mutex);
  auto it = m_frames.find(frame);
  if (it != m_frames.end())
  {
    it->second.commit = now;
  }
}

std::function<void(double)> LatencyProbe::presentedHandler(uint64_t frame)
{
  return [self = shared_from_this(), frame](double when) {
    self->presented(frame, when);
  };
}

void LatencyProbe::abandoned(uint64_t frame) { presented(frame, 0); }

void LatencyProbe::presented(uint64_t frame, double when)
{
  std::lock_guard<std::mutex> lock(m_mutex);
  auto it = m_frames.find(frame);
  if (it == m_frames.end())
  {
    return;
  }
  const FrameStages& stages = it->second;
  if (when == 0)
  {
    m_dropped++;
  }
  if (stages.events.empty())
  {
    writeRow(frame, stages, 0, when);
  }
  for (double event : stages.events)
  {
    writeRow(frame, stages, event, when);
    if (when != 0)
    {
      m_latencies.push_back(when - event);
    }
  }
  m_frames.erase(it);
}

void LatencyProbe::writeRow(
    uint64_t id,
    const FrameStages& stages,
    double event,
    double shown)
{
  fprintf(m_out, "%llu,", (unsigned long long)id);
  if (event != 0)
  {
    fprintf(m_out, "%.6f", event);
  }
  fprintf(
      m_out,
      ",%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f\n",
      stages.record,
      stages.submit,
      stages.replay,
      stages.drawable,
      stages.commit,
      shown,
      stages.advance);
  if (++m_unflushed >= kFlushEvery)
  {
    fflush(m_out);
    m_unflushed = 0;
  }
}

} // namespace rive::cli
