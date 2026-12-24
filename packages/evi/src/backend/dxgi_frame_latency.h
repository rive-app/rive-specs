#ifndef _EVI_DXGI_FRAME_LATENCY_H_
#define _EVI_DXGI_FRAME_LATENCY_H_

#include <dxgi1_3.h>
#include <windows.h>
#include <wrl/client.h>

namespace evi
{

// Keeps a swapchain one frame ahead of the display and no more, and waits
// until it wants the next. A frame begun after that wait reads its input as
// late as it can and is shown at the next refresh, where the default queue
// holds a finished frame for two or three.
class DxgiFrameLatency
{
public:
  // What the swapchain is made and resized with.
  static constexpr UINT
      kSwapChainFlags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

  ~DxgiFrameLatency()
  {
    if (m_wanted != nullptr)
    {
      CloseHandle(m_wanted);
    }
  }

  void attach(IDXGISwapChain1* swapChain)
  {
    Microsoft::WRL::ComPtr<IDXGISwapChain2> latency;
    if (SUCCEEDED(swapChain->QueryInterface(IID_PPV_ARGS(&latency))))
    {
      latency->SetMaximumFrameLatency(1);
      m_wanted = latency->GetFrameLatencyWaitableObject();
    }
  }

  // Returns once the swapchain wants a frame. It says so once for each it
  // presents, so a frame begun and never presented has waited for the next.
  void await()
  {
    if (m_wanted == nullptr || m_waited)
    {
      return;
    }
    // A window nobody can see may never be asked for a frame.
    WaitForSingleObjectEx(m_wanted, 1000, FALSE);
    m_waited = true;
  }

  void presented() { m_waited = false; }

private:
  HANDLE m_wanted = nullptr;
  bool m_waited = false;
};

} // namespace evi
#endif
