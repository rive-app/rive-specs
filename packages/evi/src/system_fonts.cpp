#include "evi/system_fonts.hpp"

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

#if !defined(__ANDROID__) && !(defined(__APPLE__) && TARGET_OS_OSX)

namespace evi
{
bool useSystemFallbackFonts(bool) { return false; }

rive::rcp<rive::Font> emojiFont() { return nullptr; }
} // namespace evi

#endif
