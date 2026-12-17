#pragma once
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <thread>

namespace rive::cli
{
// Opt-in wall-clock spans. Thread ids separate build preparation from UI work.
class LoadingTrace
{
  using Clock = std::chrono::steady_clock;
  const char* m_name;
  Clock::time_point m_start = Clock::now();
  double m_threshold;

public:
  explicit LoadingTrace(const char* name, double threshold = 0)
      : m_name(name)
      , m_threshold(threshold)
  {}
  ~LoadingTrace() { finish(); }
  void finish()
  {
    if (!m_name)
      return;
    const double ms = std::chrono::duration<double, std::milli>(
                          Clock::now() - m_start)
                          .count();
    if (std::getenv("RIVE_CLI_LOADING_TRACE") && ms >= m_threshold)
      std::fprintf(
          stderr,
          "loading thread=%zu stage=%s ms=%.3f\n",
          std::hash<std::thread::id>{}(std::this_thread::get_id()),
          m_name,
          ms);
    m_name = nullptr;
  }
};
} // namespace rive::cli
