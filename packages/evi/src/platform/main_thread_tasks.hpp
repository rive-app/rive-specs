#ifndef _EVI_MAIN_THREAD_TASKS_HPP_
#define _EVI_MAIN_THREAD_TASKS_HPP_

#include "evi/main_thread.hpp"

namespace evi
{
// Platform loops only. Loops that can sleep install a waker that breaks
// the sleep from any thread; the rest tick anyway and leave it unset.
void setMainThreadWaker(void (*wake)());
// Forgets every task posted so far.
void dropMainThreadTasks();
} // namespace evi

#endif
