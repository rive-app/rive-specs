#include "evi/safe_area.hpp"

#if !defined(EVI_PLATFORM_IOS)

namespace evi
{
SafeArea safeArea() { return {}; }
} // namespace evi

#endif
