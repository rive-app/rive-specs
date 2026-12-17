#if defined(EVI_PLATFORM_WINDOWS)

#include "evi/cursor.hpp"
#include "cursor_windows.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace evi
{
namespace
{
CursorShape s_shape = CursorShape::arrow;

HCURSOR cursorOf(CursorShape shape)
{
  // IDC_* follow the build's character set, so the id does too.
  LPCTSTR id = IDC_ARROW;
  switch (shape)
  {
    case CursorShape::hidden:
      return nullptr;
    case CursorShape::resizeHorizontal:
      id = IDC_SIZEWE;
      break;
    case CursorShape::resizeVertical:
      id = IDC_SIZENS;
      break;
    case CursorShape::notAllowed:
      id = IDC_NO;
      break;
    case CursorShape::text:
      id = IDC_IBEAM;
      break;
    // These backends use the native hand fallback for both pan states.
    case CursorShape::grab:
    case CursorShape::grabbing:
    case CursorShape::pointer:
      id = IDC_HAND;
      break;
    case CursorShape::arrow:
      break;
  }
  return LoadCursor(nullptr, id);
}
} // namespace

void setCursor(CursorShape shape)
{
  s_shape = shape;
  SetCursor(cursorOf(shape));
}

void applyClientCursor() { SetCursor(cursorOf(s_shape)); }
} // namespace evi

#endif
