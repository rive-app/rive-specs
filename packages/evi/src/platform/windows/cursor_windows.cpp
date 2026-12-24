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
// Whether the lock reads the mouse's own reports, not the cursor's moves.
bool s_lockRaw = false;
// What the mouse has reported since the last move was sent, in its own
// counts: no acceleration, and none lost between window messages.
POINT s_lockMovement = {};
// Where a mouse that reports its place, not its moves, last was.
POINT s_lockPlace = {};
bool s_lockPlaced = false;

// The mouse, as raw input names it.
bool listenToMouse(HWND hwnd)
{
  RAWINPUTDEVICE mouse = {};
  mouse.usUsagePage = 0x01;
  mouse.usUsage = 0x02;
  mouse.dwFlags = hwnd == nullptr ? RIDEV_REMOVE : 0;
  mouse.hwndTarget = hwnd;
  return RegisterRawInputDevices(&mouse, 1, sizeof(mouse)) != FALSE;
}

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

bool setPointerLock(bool locked, bool unadjusted)
{
  if (locked == (s_lockWindow != nullptr))
  {
    return true;
  }
  if (!locked)
  {
    s_lockWindow = nullptr;
    if (s_lockRaw)
    {
      listenToMouse(nullptr);
    }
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
  s_lockRaw = unadjusted && listenToMouse(hwnd);
  if (s_lockRaw)
  {
    clip = {center.x, center.y, center.x + 1, center.y + 1};
  }
  else
  {
    MapWindowPoints(hwnd, nullptr, (POINT*)&clip, 2);
  }
  s_lockMovement = {};
  s_lockPlaced = false;
  s_lockWindow = hwnd;
  // Clipped so a click cannot land on another window.
  if (!ClipCursor(&clip) || !SetCursorPos(center.x, center.y))
  {
    setPointerLock(false);
    return false;
  }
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
  if (s_lockRaw)
  {
    return false;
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

void addLockedMovement(HRAWINPUT input)
{
  RAWINPUT report;
  UINT size = sizeof(report);
  if (s_lockWindow == nullptr || !s_lockRaw ||
      GetRawInputData(
          input,
          RID_INPUT,
          &report,
          &size,
          sizeof(RAWINPUTHEADER)) == (UINT)-1 ||
      report.header.dwType != RIM_TYPEMOUSE)
  {
    return;
  }
  const RAWMOUSE& mouse = report.data.mouse;
  POINT moved = {mouse.lLastX, mouse.lLastY};
  // A tablet or a remote session: its place spans the screen in 65535ths.
  if ((mouse.usFlags & MOUSE_MOVE_ABSOLUTE) != 0)
  {
    const bool desktop = (mouse.usFlags & MOUSE_VIRTUAL_DESKTOP) != 0;
    POINT place = {
        MulDiv(
            mouse.lLastX,
            GetSystemMetrics(desktop ? SM_CXVIRTUALSCREEN : SM_CXSCREEN),
            65535),
        MulDiv(
            mouse.lLastY,
            GetSystemMetrics(desktop ? SM_CYVIRTUALSCREEN : SM_CYSCREEN),
            65535)};
    moved = s_lockPlaced
                ? POINT{place.x - s_lockPlace.x, place.y - s_lockPlace.y}
                : POINT{};
    s_lockPlace = place;
    s_lockPlaced = true;
  }
  s_lockMovement.x += moved.x;
  s_lockMovement.y += moved.y;
}

bool takeLockedMovement(HWND hwnd, POINT* at, POINT* movement)
{
  if (hwnd != s_lockWindow || (s_lockMovement.x == 0 && s_lockMovement.y == 0))
  {
    return false;
  }
  *movement = s_lockMovement;
  s_lockMovement = {};
  lockedPointerPosition(hwnd, at);
  return true;
}
} // namespace evi

#endif
