#ifndef _EVI_SYSTEM_FONTS_HPP_
#define _EVI_SYSTEM_FONTS_HPP_

#include "rive/text_engine.hpp"

namespace evi
{
// Lets text borrow glyphs its own fonts lack, such as emoji and CJK, from the
// system's fonts. False where evi cannot yet: only Apple's and Android from
// version 10 can. On Apple's, fixedPitch picks fonts that suit code over prose.
bool useSystemFallbackFonts(bool fixedPitch = false);
// The system's color emoji face; null except on macOS and iOS.
rive::rcp<rive::Font> emojiFont();
} // namespace evi

#endif
