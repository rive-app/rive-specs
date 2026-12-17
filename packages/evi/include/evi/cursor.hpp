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
} // namespace evi

#endif
