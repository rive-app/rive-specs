#include "evi/system_fonts.hpp"

#if !defined(__ANDROID__) && !defined(__APPLE__)

namespace evi
{
bool useSystemFallbackFonts(bool) { return false; }

rive::rcp<rive::Font> emojiFont() { return nullptr; }
} // namespace evi

#endif
