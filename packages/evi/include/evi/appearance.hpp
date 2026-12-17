#ifndef _EVI_APPEARANCE_HPP_
#define _EVI_APPEARANCE_HPP_

#include <cstdint>
#include <optional>

namespace evi
{
enum class Appearance : uint8_t
{
  dark,
  light,
};

// The light or dark mode the system is set to; dark where it cannot be read.
// App::onAppearanceChanged says when it changes.
Appearance systemAppearance();

// Gives the parts the system draws, such as window controls, menus and
// dialogs, this appearance, or the system's when there is none.
void setAppAppearance(std::optional<Appearance> appearance);
} // namespace evi

#endif
