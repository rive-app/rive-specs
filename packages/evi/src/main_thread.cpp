#include "evi/main_thread.hpp"
#include "platform/main_thread_tasks.hpp"

#include <atomic>
#include <mutex>
#include <vector>

namespace evi
{
namespace
{
std::mutex s_mutex;
std::vector<std::function<void()>> s_tasks;
std::atomic<void (*)()> s_waker{nullptr};
// One wake covers every post until the tasks run.
std::atomic<bool> s_wakePending{false};
} // namespace

void setMainThreadWaker(void (*wake)()) { s_waker.store(wake); }

void postToMainThread(std::function<void()> task)
{
  {
    std::lock_guard<std::mutex> lock(s_mutex);
    s_tasks.push_back(std::move(task));
  }
  auto* wake = s_waker.load();
  if (wake != nullptr && !s_wakePending.exchange(true))
  {
    wake();
  }
}

void dropMainThreadTasks()
{
  std::vector<std::function<void()>> tasks;
  std::lock_guard<std::mutex> lock(s_mutex);
  tasks.swap(s_tasks);
}

void runMainThreadTasks()
{
  s_wakePending.store(false);
  std::vector<std::function<void()>> tasks;
  {
    std::lock_guard<std::mutex> lock(s_mutex);
    tasks.swap(s_tasks);
  }
  for (auto& task : tasks)
  {
    task();
  }
}
} // namespace evi
