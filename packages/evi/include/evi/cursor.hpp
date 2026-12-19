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
bool setPointerLock(bool locked);
} // namespace evi

#endif
