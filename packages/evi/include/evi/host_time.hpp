#ifndef _EVI_HOST_TIME_HPP_
#define _EVI_HOST_TIME_HPP_

#include <chrono>
#if defined(__APPLE__)
#include <time.h>
#endif

namespace evi
{

// Seconds on the clock the platform stamps input and presents with. On Apple
// that is mach_absolute_time's, the one NSEvent.timestamp,
// CACurrentMediaTime and MTLDrawable.presentedTime all read; elsewhere the
// steady clock. Only differences between two readings mean anything.
inline double hostTime()
{
#if defined(__APPLE__)
  return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) * 1e-9;
#else
  return std::chrono::duration<double>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
#endif
}

} // namespace evi
#endif
