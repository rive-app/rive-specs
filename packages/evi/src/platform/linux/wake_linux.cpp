#if defined(EVI_PLATFORM_LINUX) && !defined(TESTING)

#include "wake_linux.hpp"
#include "../main_thread_tasks.hpp"

#include <cmath>
#include <cstdint>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

namespace evi
{
namespace
{
int s_wakeFd = -1;

void wakeMainThread()
{
  uint64_t one = 1;
  ssize_t written = write(s_wakeFd, &one, sizeof(one));
  (void)written;
}
} // namespace

void installMainThreadWaker()
{
  if (s_wakeFd >= 0)
  {
    return;
  }
  s_wakeFd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
  if (s_wakeFd >= 0)
  {
    setMainThreadWaker(wakeMainThread);
  }
}

void sleepUntilReadable(int fd, double timeout)
{
  // poll skips the negative fd when no waker could be made.
  pollfd fds[2] = {{fd, POLLIN, 0}, {s_wakeFd, POLLIN, 0}};
  int milliseconds = timeout < 0
                         ? -1
                         : static_cast<int>(std::ceil(timeout * 1000.0));
  poll(fds, 2, milliseconds);
  if ((fds[1].revents & POLLIN) != 0)
  {
    uint64_t count;
    ssize_t read = ::read(s_wakeFd, &count, sizeof(count));
    (void)read;
  }
}
} // namespace evi

#endif // EVI_PLATFORM_LINUX && !TESTING
