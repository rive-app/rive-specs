#include "evi/system_fonts.hpp"

#include "rive/text/font_hb.hpp"

#import <CoreText/CoreText.h>

#include <mutex>
#include <string>
#include <unordered_map>

namespace evi
{
namespace
{
std::mutex gFontsMutex;
std::unordered_map<std::string, rive::rcp<rive::Font>> gFonts;
// The face the system picks a fallback to go with.
CTFontRef gBaseFace = nullptr;

std::string postScriptName(CTFontRef font)
{
  CFStringRef name = CTFontCopyPostScriptName(font);
  char bytes[256] = {};
  CFStringGetCString(name, bytes, sizeof(bytes), kCFStringEncodingUTF8);
  CFRelease(name);
  return bytes;
}

rive::rcp<rive::Font> riveFont(CTFontRef font)
{
  std::lock_guard<std::mutex> lock(gFontsMutex);
  rive::rcp<rive::Font>& cached = gFonts[postScriptName(font)];
  if (cached == nullptr)
  {
    cached = HBFont::FromSystem(
        (void*)font, false, rive::Font::kRegularWeight, 100);
  }
  return cached;
}

CTFontRef emojiFace()
{
  static CTFontRef face = CTFontCreateWithName(
      CFSTR("AppleColorEmoji"), 0, nullptr);
  return face;
}

rive::rcp<rive::Font> systemFallback(
    const rive::Unichar missing, const uint32_t, const rive::Font*)
{
  // Shaping also asks here whether a character before an emoji selector has
  // a color form, so the emoji face comes first.
  CTFontRef emoji = emojiFace();
  UniChar units[2] = {static_cast<UniChar>(missing), 0};
  CFIndex count = CFStringGetSurrogatePairForLongCharacter(missing, units) ? 2
                                                                           : 1;
  CGGlyph glyphs[2];
  if (emoji != nullptr &&
      CTFontGetGlyphsForCharacters(emoji, units, glyphs, count))
  {
    return riveFont(emoji);
  }
  CFStringRef string = CFStringCreateWithCharacters(nullptr, units, count);
  CTFontRef font = CTFontCreateForString(
      gBaseFace, string, CFRangeMake(0, count));
  CFRelease(string);
  rive::rcp<rive::Font> found;
  if (CTFontGetGlyphsForCharacters(font, units, glyphs, count))
  {
    found = riveFont(font);
  }
  CFRelease(font);
  return found;
}
} // namespace

rive::rcp<rive::Font> emojiFont()
{
  return emojiFace() != nullptr ? riveFont(emojiFace()) : nullptr;
}

bool useSystemFallbackFonts(bool fixedPitch)
{
  gBaseFace = CTFontCreateUIFontForLanguage(
      fixedPitch ? kCTFontUIFontUserFixedPitch : kCTFontUIFontUser, 0, nullptr);
  rive::Font::gFallbackProc = systemFallback;
  return true;
}
} // namespace evi
