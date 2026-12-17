#ifndef _EVI_MAIN_THREAD_HPP_
#define _EVI_MAIN_THREAD_HPP_

#include <functional>

namespace evi
{
/// Runs task on the UI thread at the start of the next tick, waking a loop
/// asleep because no window needs a frame. Callable from any thread.
void postToMainThread(std::function<void()> task);

/// Runs the tasks posted so far. Platform loops call it every tick; a
/// headless app, which drives its own frames, calls it itself.
void runMainThreadTasks();
} // namespace evi

#endif
