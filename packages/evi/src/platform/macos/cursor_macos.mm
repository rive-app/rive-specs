#include "evi/cursor.hpp"

#import <AppKit/AppKit.h>

namespace evi
{
void setCursor(CursorShape shape)
{
  if (![NSThread isMainThread])
  {
    // NSCursor is main thread only.
    dispatch_async(dispatch_get_main_queue(), ^{
      setCursor(shape);
    });
    return;
  }
  // hide stacks, so only one of ours is ever outstanding.
  static bool s_hidden = false;
  if ((shape == CursorShape::hidden) != s_hidden)
  {
    s_hidden ? [NSCursor unhide] : [NSCursor hide];
    s_hidden = !s_hidden;
  }
  // Set unconditionally: AppKit resets the cursor behind our back whenever
  // the pointer crosses a region that owns one, the titlebar included, so a
  // cache of the last shape we asked for goes stale.
  switch (shape)
  {
    case CursorShape::hidden:
      break;
    case CursorShape::arrow:
      [[NSCursor arrowCursor] set];
      break;
    case CursorShape::resizeHorizontal:
      [[NSCursor resizeLeftRightCursor] set];
      break;
    case CursorShape::resizeVertical:
      [[NSCursor resizeUpDownCursor] set];
      break;
    case CursorShape::notAllowed:
      [[NSCursor operationNotAllowedCursor] set];
      break;
    case CursorShape::text:
      [[NSCursor IBeamCursor] set];
      break;
    case CursorShape::grab:
      [[NSCursor openHandCursor] set];
      break;
    case CursorShape::grabbing:
      [[NSCursor closedHandCursor] set];
      break;
    case CursorShape::pointer:
      [[NSCursor pointingHandCursor] set];
      break;
  }
}

bool setPointerLock(bool locked, bool)
{
  if (![NSThread isMainThread])
  {
    dispatch_async(dispatch_get_main_queue(), ^{
      setPointerLock(locked);
    });
    return true;
  }
  static bool s_locked = false;
  if (locked != s_locked)
  {
    // hide stacks, so this pair stays apart from setCursor's.
    locked ? [NSCursor hide] : [NSCursor unhide];
    CGAssociateMouseAndMouseCursorPosition(!locked);
    s_locked = locked;
  }
  return true;
}
} // namespace evi
