#ifndef _EVI_CURSOR_HPP_
#define _EVI_CURSOR_HPP_

namespace evi
{
enum class CursorShape
{
  arrow,
  resizeHorizontal,
  resizeVertical,
  text,
  pointer,
  hidden,
  grab,
  grabbing,
  notAllowed,
};

// Sets the pointer cursor; no-op change detection lives inside. Platforms
// without a native backend ignore it.
void setCursor(CursorShape shape);

// Hides the pointer and holds it in place, so its moves are read from
// PointerEvent::movementX and movementY. False where the platform can't.
// Unadjusted asks for the mouse's own movement, without the system's
// acceleration, which a platform that cannot give ignores.
bool setPointerLock(bool locked, bool unadjusted = false);
} // namespace evi

#endif
