#include "rive_cli/player/cursor_control.hpp"

#include <cctype>

namespace rive::cli
{

namespace
{
struct NamedShape
{
  const char* name;
  evi::CursorShape shape;
};

const NamedShape kShapes[kCursorShapeCount] = {
    {"arrow", evi::CursorShape::arrow},
    {"pointer", evi::CursorShape::pointer},
    {"resizeHorizontal", evi::CursorShape::resizeHorizontal},
    {"resizeVertical", evi::CursorShape::resizeVertical},
    {"text", evi::CursorShape::text},
    {"hidden", evi::CursorShape::hidden},
};

std::string foldName(const std::string& name)
{
  std::string folded;
  folded.reserve(name.size());
  for (char c : name)
  {
    if (c == '-' || c == '_' || c == ' ')
    {
      continue;
    }
    folded.push_back((char)std::tolower((unsigned char)c));
  }
  return folded;
}
} // namespace

bool parseCursorName(const std::string& name, evi::CursorShape& outShape)
{
  std::string folded = foldName(name);
  if (folded.empty())
  {
    outShape = evi::CursorShape::arrow;
    return true;
  }
  for (const NamedShape& entry : kShapes)
  {
    if (foldName(entry.name) == folded)
    {
      outShape = entry.shape;
      return true;
    }
  }
  return false;
}

const char* cursorName(evi::CursorShape shape)
{
  for (const NamedShape& entry : kShapes)
  {
    if (entry.shape == shape)
    {
      return entry.name;
    }
  }
  return "arrow";
}

std::string cursorNames()
{
  std::string names;
  for (const NamedShape& entry : kShapes)
  {
    names += names.empty() ? "" : ", ";
    names += entry.name;
  }
  return names;
}

CursorController::CursorController(Sink sink) : m_sink(std::move(sink)) {}

evi::CursorShape CursorController::requestFor(evi::Window* window) const
{
  auto itr = m_requests.find(window);
  return itr == m_requests.end() ? evi::CursorShape::arrow : itr->second;
}

void CursorController::show(evi::CursorShape shape, bool force)
{
  if (!force && shape == m_shown)
  {
    return;
  }
  m_shown = shape;
  if (m_sink)
  {
    m_sink(shape);
  }
}

void CursorController::request(evi::Window* window, evi::CursorShape shape)
{
  if (window == nullptr)
  {
    return;
  }
  if (shape == evi::CursorShape::arrow)
  {
    m_requests.erase(window);
  }
  else
  {
    m_requests[window] = shape;
  }
  if (window == m_pointerWindow)
  {
    show(shape, false);
  }
}

void CursorController::pointerMoved(evi::Window* window)
{
  if (window == nullptr)
  {
    return;
  }
  m_pointerWindow = window;
  evi::CursorShape shape = requestFor(window);
  // Force only a real shape; the arrow is set once, to undo one of ours,
  // never on every move of a scene that asked for nothing.
  show(shape, shape != evi::CursorShape::arrow);
}

void CursorController::pointerExited(evi::Window* window)
{
  if (window != m_pointerWindow)
  {
    return;
  }
  m_pointerWindow = nullptr;
  show(evi::CursorShape::arrow, false);
}

void CursorController::windowFocus(evi::Window* window, bool focused)
{
  if (focused)
  {
    return;
  }
  pointerExited(window);
}

void CursorController::windowDestroyed(evi::Window* window)
{
  pointerExited(window);
  m_requests.erase(window);
}

} // namespace rive::cli
