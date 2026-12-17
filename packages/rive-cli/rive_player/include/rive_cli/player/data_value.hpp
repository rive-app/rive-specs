#ifndef _RIVE_CLI_DATA_VALUE_HPP_
#define _RIVE_CLI_DATA_VALUE_HPP_

#include "rive/refcnt.hpp"

#include <string>

namespace rive
{
class ViewModelInstance;
class ViewModelInstanceRuntime;
} // namespace rive

namespace rive::cli
{

// "cards[1]" is row 1 of cards; anything else is a plain name.
bool splitListRow(const std::string& segment, std::string& name, int& row);

// One step of a view model path: a nested view model's name, or a list row
// ("cards[1]"). Null when the step names neither. Walks the core graph, not
// the runtime wrappers: a list row's wrapper is cached until removed through
// that wrapper, and a nested one misses a swap.
rcp<ViewModelInstance> descendViewModel(
    const rcp<ViewModelInstance>& instance,
    const std::string& segment);

// Every step of a '/'-separated path, the form --data-dump prints.
rcp<ViewModelInstance> resolveViewModelPath(
    rcp<ViewModelInstance> instance,
    const std::string& path);

// Writes text to the property at `path`, read against the property's own type
// the way --data reads it; a trigger fires whatever the text. The path may
// pass through list rows, as in "cards[1]/title". Paths resolve against the
// instance as it is now, not through nested wrappers [runtime] has cached, so
// a nested view model swapped since is followed. Empty on success, otherwise
// why the value was refused.
std::string assignDataValue(
    rive::ViewModelInstanceRuntime* runtime,
    const std::string& path,
    const std::string& value);

} // namespace rive::cli

#endif
