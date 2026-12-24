#include "evi/cursor.hpp"

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

#if (!defined(__APPLE__) || !TARGET_OS_OSX) && !defined(EVI_PLATFORM_LINUX) && \
    !defined(EVI_PLATFORM_WINDOWS)

namespace evi
{
void setCursor(CursorShape) {}
bool setPointerLock(bool, bool) { return false; }
} // namespace evi

#endif
