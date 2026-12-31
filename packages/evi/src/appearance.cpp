#include "evi/appearance.hpp"

#if !defined(__APPLE__)

namespace evi
{
Appearance systemAppearance() { return Appearance::dark; }

void setAppAppearance(std::optional<Appearance>) {}
} // namespace evi

#endif
