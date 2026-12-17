#pragma once
#ifdef WITH_RIVE_SCRIPTING_WASM
#include <chrono>
#include <string>
#include <vector>

namespace rive
{
class File;
namespace cli
{
// Waits for every job the file's scripts started, for their workers to go
// idle, where a wait on time counts as idle, and for their audio processors'
// inits; false when timeout ran out.
bool settleLanes(File& file, std::chrono::milliseconds timeout);

// The kinds of lane settleLanes would still wait for, such as "jobs and
// workers", or just "lanes" once none is busy.
std::string busyLanes(File& file);

// A line for each of the file's workers parked on an await, saying what it
// awaits and for how long.
std::vector<std::string> parkedWorkers(File& file);
} // namespace cli
} // namespace rive
#endif
