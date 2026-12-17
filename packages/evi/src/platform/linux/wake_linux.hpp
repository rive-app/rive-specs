#ifndef _EVI_WAKE_LINUX_HPP_
#define _EVI_WAKE_LINUX_HPP_

namespace evi
{
// An eventfd the loop polls beside its display connection, so a task posted
// from another thread ends the loop's sleep.
void installMainThreadWaker();
// Sleeps until fd is readable, a task is posted or timeout seconds pass;
// negative waits for one of the first two.
void sleepUntilReadable(int fd, double timeout);
} // namespace evi

#endif
