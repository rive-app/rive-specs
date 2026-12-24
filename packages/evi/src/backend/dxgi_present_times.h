#ifndef _EVI_DXGI_PRESENT_TIMES_H_
#define _EVI_DXGI_PRESENT_TIMES_H_

#include <deque>
#include <dxgi.h>
#include <functional>
#include <windows.h>

namespace evi
{

// Tells when the frames a swapchain presented reached the display, from
// DXGI's frame statistics, in evi::hostTime() seconds: the steady clock
// counts what the performance counter does.
class DxgiPresentTimes
{
public:
  // Right after Present, for the frame it presented.
  void presented(IDXGISwapChain* swapChain, std::function<void(double)> handler)
  {
    if (!handler)
    {
      return;
    }
    UINT count = 0;
    if (FAILED(swapChain->GetLastPresentCount(&count)))
    {
      handler(0);
      return;
    }
    m_waiting.push_back({count, std::move(handler)});
  }

  // Answers every frame the display has shown since the last call. One whose
  // refresh the statistics have moved past is answered with zero.
  void poll(IDXGISwapChain* swapChain)
  {
    DXGI_FRAME_STATISTICS now;
    if (m_waiting.empty() || FAILED(swapChain->GetFrameStatistics(&now)))
    {
      return;
    }
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    double sync = static_cast<double>(now.SyncQPCTime.QuadPart) /
                  static_cast<double>(frequency.QuadPart);
    if (m_lastRefresh != 0 && now.SyncRefreshCount > m_lastRefresh)
    {
      m_refreshSeconds = (sync - m_lastSync) /
                         (now.SyncRefreshCount - m_lastRefresh);
    }
    m_lastRefresh = now.SyncRefreshCount;
    m_lastSync = sync;
    while (!m_waiting.empty() && m_waiting.front().count <= now.PresentCount)
    {
      // The statistics time a later refresh than the one that showed it.
      double shown = m_waiting.front().count == now.PresentCount
                         ? sync - m_refreshSeconds * (now.SyncRefreshCount -
                                                      now.PresentRefreshCount)
                         : 0;
      m_waiting.front().handler(shown);
      m_waiting.pop_front();
    }
  }

private:
  struct Waiting
  {
    UINT count;
    std::function<void(double)> handler;
  };
  std::deque<Waiting> m_waiting;
  UINT m_lastRefresh = 0;
  double m_lastSync = 0;
  double m_refreshSeconds = 0;
};

} // namespace evi
#endif
