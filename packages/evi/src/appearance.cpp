#include "evi/appearance.hpp"

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

#if !defined(__APPLE__) || !TARGET_OS_OSX

namespace evi
{
Appearance systemAppearance() { return Appearance::dark; }

void setAppAppearance(std::optional<Appearance>) {}
} // namespace evi

#endif
