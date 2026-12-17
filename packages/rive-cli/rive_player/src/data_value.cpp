#include "rive_cli/player/data_value.hpp"

#include "rive/viewmodel/runtime/viewmodel_instance_boolean_runtime.hpp"
#include "rive/viewmodel/runtime/viewmodel_instance_color_runtime.hpp"
#include "rive/viewmodel/runtime/viewmodel_instance_enum_runtime.hpp"
#include "rive/viewmodel/runtime/viewmodel_instance_number_runtime.hpp"
#include "rive/viewmodel/runtime/viewmodel_instance_runtime.hpp"
#include "rive/viewmodel/runtime/viewmodel_instance_string_runtime.hpp"
#include "rive/viewmodel/runtime/viewmodel_instance_trigger_runtime.hpp"
#include "rive/viewmodel/viewmodel_instance.hpp"
#include "rive/viewmodel/viewmodel_instance_list.hpp"
#include "rive/viewmodel/viewmodel_instance_list_item.hpp"
#include "rive/viewmodel/viewmodel_instance_viewmodel.hpp"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <vector>

namespace rive::cli
{

namespace
{
// Strict: the whole string has to be the number. atof stops at the first
// character it cannot use and reports 0.
bool parseOverrideNumber(const std::string& text, float& out)
{
  if (text.empty())
  {
    return false;
  }
  char* end = nullptr;
  errno = 0;
  float value = std::strtof(text.c_str(), &end);
  // strtof takes "nan" and "inf" as complete parses without ERANGE, and
  // neither is a number a property can usefully hold or JSON can print.
  if (errno == ERANGE || end != text.c_str() + text.size() ||
      !std::isfinite(value))
  {
    return false;
  }
  out = value;
  return true;
}

// Bare hex, the form colorValue takes: 8 digits of ARGB, or 6 of RGB taken
// as opaque. RML's parseXmlColor takes the same two forms and rejects the
// rest, so a value that authors also overrides.
bool parseOverrideColor(const std::string& text, uint32_t& out)
{
  if (text.size() != 6 && text.size() != 8)
  {
    return false;
  }
  uint32_t value = 0;
  for (char c : text)
  {
    uint32_t digit;
    if (c >= '0' && c <= '9')
    {
      digit = (uint32_t)(c - '0');
    }
    else if (c >= 'a' && c <= 'f')
    {
      digit = (uint32_t)(c - 'a') + 10;
    }
    else if (c >= 'A' && c <= 'F')
    {
      digit = (uint32_t)(c - 'A') + 10;
    }
    else
    {
      return false;
    }
    value = (value << 4) | digit;
  }
  // Six digits are RGB. RML would leave the alpha at zero and draw nothing;
  // nobody writes FF0000 meaning invisible.
  out = text.size() == 6 ? (0xFF000000u | value) : value;
  return true;
}

std::string joinNames(const std::vector<std::string>& names)
{
  std::string out;
  for (size_t i = 0; i < names.size(); i++)
  {
    out += i == 0 ? "" : ", ";
    out += names[i];
  }
  return out;
}
} // namespace

bool splitListRow(const std::string& segment, std::string& name, int& row)
{
  size_t open = segment.find('[');
  if (open == std::string::npos || segment.back() != ']')
  {
    return false;
  }
  const char* digits = segment.c_str() + open + 1;
  char* end = nullptr;
  long parsed = std::strtol(digits, &end, 10);
  if (end == digits || end != segment.c_str() + segment.size() - 1 ||
      parsed < 0 || parsed > INT_MAX)
  {
    return false;
  }
  name = segment.substr(0, open);
  row = (int)parsed;
  return true;
}

rcp<ViewModelInstance> descendViewModel(
    const rcp<ViewModelInstance>& instance,
    const std::string& segment)
{
  std::string name;
  int row = 0;
  if (splitListRow(segment, name, row))
  {
    ViewModelInstanceValue* value = instance->propertyValue(name);
    if (value == nullptr || !value->is<ViewModelInstanceList>())
    {
      return nullptr;
    }
    auto list = value->as<ViewModelInstanceList>();
    if (row >= (int)list->listItems().size())
    {
      return nullptr;
    }
    return list->listItems()[row]->viewModelInstance();
  }
  ViewModelInstanceValue* value = instance->propertyValue(segment);
  return value != nullptr && value->is<ViewModelInstanceViewModel>()
             ? value->as<ViewModelInstanceViewModel>()
                   ->referenceViewModelInstance()
             : nullptr;
}

rcp<ViewModelInstance> resolveViewModelPath(
    rcp<ViewModelInstance> instance,
    const std::string& path)
{
  size_t start = 0;
  while (instance != nullptr && start < path.size())
  {
    size_t slash = path.find('/', start);
    size_t end = slash == std::string::npos ? path.size() : slash;
    instance = descendViewModel(instance, path.substr(start, end - start));
    start = end + 1;
  }
  return instance;
}

std::string assignDataValue(
    ViewModelInstanceRuntime* given,
    const std::string& path,
    const std::string& value)
{
  // A wrapper caches the nested wrappers it has resolved, and nothing
  // refreshes them when a bind or a script swaps the nested instance, so a
  // long-lived one can resolve "child/value" to a child that is no longer
  // attached. A fresh wrapper per assignment follows the instance as it is.
  auto current = make_rcp<ViewModelInstanceRuntime>(given->instance());
  ViewModelInstanceRuntime* runtime = current.get();
  // The runtime's own path lookup only steps through nested view models,
  // so a path through a list row is walked here to the leaf's instance.
  size_t slash = path.rfind('/');
  if (slash != std::string::npos && path.find('[') < slash)
  {
    auto parent = resolveViewModelPath(
        runtime->instance(),
        path.substr(0, slash));
    if (parent == nullptr)
    {
      return "no property at this path";
    }
    auto row = make_rcp<ViewModelInstanceRuntime>(parent);
    return assignDataValue(row.get(), path.substr(slash + 1), value);
  }
  // The property's own type decides how the text is read; only the
  // matching accessor resolves, the rest return null. A value the
  // type cannot take is an error, not a zero.
  std::string error;
  if (auto* number = runtime->propertyNumber(path))
  {
    float parsed = 0.0f;
    if (parseOverrideNumber(value, parsed))
    {
      number->value(parsed);
    }
    else
    {
      error = "\"" + value + "\" is not a number";
    }
  }
  else if (auto* boolean = runtime->propertyBoolean(path))
  {
    if (value == "true" || value == "1")
    {
      boolean->value(true);
    }
    else if (value == "false" || value == "0")
    {
      boolean->value(false);
    }
    else
    {
      error = "\"" + value + "\" is not true, false, 1 or 0";
    }
  }
  else if (auto* color = runtime->propertyColor(path))
  {
    uint32_t argb = 0;
    if (parseOverrideColor(value, argb))
    {
      color->value((int)argb);
    }
    else
    {
      error = "\"" + value +
              "\" is not hex ARGB or RGB, like FF3311BB or 3311BB";
    }
  }
  else if (auto* text = runtime->propertyString(path))
  {
    text->value(value);
  }
  else if (auto* choice = runtime->propertyEnum(path))
  {
    // The core setter reports whether the name was taken; the
    // wrapper's returns void, so check the names here.
    std::vector<std::string> options = choice->values();
    if (std::find(options.begin(), options.end(), value) != options.end())
    {
      choice->value(value);
    }
    else
    {
      error = "\"" + value + "\" is not one of: " + joinNames(options);
    }
  }
  else if (auto* trigger = runtime->propertyTrigger(path))
  {
    trigger->trigger();
  }
  else
  {
    error = "no property at this path";
  }

  return error;
}

} // namespace rive::cli
