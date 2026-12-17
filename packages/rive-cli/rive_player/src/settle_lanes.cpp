#ifdef WITH_RIVE_SCRIPTING_WASM
#include "rive_cli/player/settle_lanes.hpp"

#include "rive/file.hpp"
#include "rive/wasm/wasm_jobs.hpp"
#include "rive/wasm/wasm_processors.hpp"
#include "rive/wasm/wasm_scripting_vm.hpp"
#include "rive/wasm/wasm_workers.hpp"

#include <algorithm>
#include <thread>
#include <vector>

namespace rive::cli
{
bool settleLanes(File& file, std::chrono::milliseconds timeout)
{
  using Clock = std::chrono::steady_clock;
  auto deadline = Clock::now() + timeout;
  JobPool& pool = WasmJobs::pool();
  // Only a pool without threads runs a job here, as nothing could then
  // end a wait on one that never returns.
  bool runHere = pool.threadCount() == 0;
  // Jobs first: one may wake a worker, and a worker starts none.
  for (auto& vm : file.wasmVMs())
  {
    if (vm->jobs() == nullptr)
    {
      continue;
    }
    for (const rcp<WasmJob>& job : vm->jobs()->lanes())
    {
      std::chrono::duration<double> left = deadline - Clock::now();
      if (!pool.join(job.get(), std::max(left.count(), 0.0), runHere))
      {
        return false;
      }
    }
  }
  for (auto& vm : file.wasmVMs())
  {
    WasmWorkers* workers = vm->workers();
    WasmProcessors* processors = vm->processors();
    while ((workers != nullptr && !workers->idle()) ||
           (processors != nullptr && processors->starting()))
    {
      if (Clock::now() >= deadline)
      {
        return false;
      }
      if (workers != nullptr)
      {
        workers->pump();
      }
      // Short, as a wait is often for a worker step far under a millisecond.
      std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
  }
  return true;
}

std::string busyLanes(File& file)
{
  bool jobs = false;
  bool workers = false;
  bool inits = false;
  for (auto& vm : file.wasmVMs())
  {
    if (vm->jobs() != nullptr)
    {
      for (const rcp<WasmJob>& job : vm->jobs()->lanes())
      {
        jobs = jobs || !job->finished();
      }
    }
    workers = workers || (vm->workers() != nullptr && !vm->workers()->idle());
    inits = inits ||
            (vm->processors() != nullptr && vm->processors()->starting());
  }
  std::vector<std::string> names;
  if (jobs)
  {
    names.push_back("jobs");
  }
  if (workers)
  {
    names.push_back("workers");
  }
  if (inits)
  {
    names.push_back("audio processor inits");
  }
  if (names.empty())
  {
    return "lanes";
  }
  std::string text = names[0];
  for (size_t i = 1; i < names.size(); i++)
  {
    text += (i + 1 == names.size() ? " and " : ", ") + names[i];
  }
  return text;
}

std::vector<std::string> parkedWorkers(File& file)
{
  std::vector<std::string> lines;
  for (auto& vm : file.wasmVMs())
  {
    if (vm->workers() != nullptr)
    {
      vm->workers()->parkedLines(lines);
    }
  }
  return lines;
}
} // namespace rive::cli
#endif
