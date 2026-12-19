#if defined(EVI_PLATFORM_WINDOWS)

#include "evi/cursor.hpp"
#include "cursor_windows.h"

namespace evi
{
namespace
{
CursorShape s_shape = CursorShape::arrow;
HWND s_lockWindow = nullptr;
// Screen position the cursor goes back to.
POINT s_lockOrigin = {};

bool lockCenter(HWND hwnd, POINT* center)
{
  RECT client;
  if (!GetClientRect(hwnd, &client))
  {
    return false;
  }
  *center = {client.right / 2, client.bottom / 2};
  return true;
}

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
  applyClientCursor();
}

void applyClientCursor()
{
  SetCursor(s_lockWindow != nullptr ? nullptr : cursorOf(s_shape));
}

bool setPointerLock(bool locked)
{
  if (locked == (s_lockWindow != nullptr))
  {
    return true;
  }
  if (!locked)
  {
    s_lockWindow = nullptr;
    ClipCursor(nullptr);
    SetCursorPos(s_lockOrigin.x, s_lockOrigin.y);
    applyClientCursor();
    return true;
  }
  // Null off the window's thread, where the cursor is not ours to set.
  HWND hwnd = GetActiveWindow();
  RECT clip;
  POINT center;
  if (hwnd == nullptr || !GetCursorPos(&s_lockOrigin) ||
      !GetClientRect(hwnd, &clip) || !lockCenter(hwnd, &center))
  {
    return false;
  }
  ClientToScreen(hwnd, &center);
  MapWindowPoints(hwnd, nullptr, (POINT*)&clip, 2);
  // Clipped so a click between recenterings cannot land on another window.
  if (!ClipCursor(&clip))
  {
    return false;
  }
  if (!SetCursorPos(center.x, center.y))
  {
    ClipCursor(nullptr);
    return false;
  }
  s_lockWindow = hwnd;
  applyClientCursor();
  return true;
}

void lockedPointerPosition(HWND hwnd, POINT* at)
{
  if (hwnd == s_lockWindow)
  {
    *at = s_lockOrigin;
    ScreenToClient(hwnd, at);
  }
}

bool lockedPointerMove(HWND hwnd, POINT* at, POINT* movement)
{
  POINT center;
  if (hwnd != s_lockWindow || !lockCenter(hwnd, &center))
  {
    return true;
  }
  *movement = {at->x - center.x, at->y - center.y};
  lockedPointerPosition(hwnd, at);
  if (movement->x == 0 && movement->y == 0)
  {
    return false;
  }
  ClientToScreen(hwnd, &center);
  SetCursorPos(center.x, center.y);
  return true;
}
} // namespace evi

#endif
