// The font calls came in Android 10, past what the build links against.
#define __ANDROID_UNAVAILABLE_SYMBOLS_ARE_WEAK__

#include "evi/system_fonts.hpp"

#include "rive/text/font_hb.hpp"
#include "rive/text/utf.hpp"

#include <android/font.h>
#include <android/font_matcher.h>

#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace evi
{
namespace
{
std::mutex gFontsMutex;
std::map<std::pair<std::string, size_t>, rive::rcp<rive::Font>> gFonts;

rive::rcp<rive::Font> riveFont(const std::string& path, size_t face)
{
  std::lock_guard<std::mutex> lock(gFontsMutex);
  auto [found, isNew] = gFonts.try_emplace({path, face});
  if (isNew)
  {
    found->second = HBFont::DecodeFile(path.c_str(), (unsigned)face);
  }
  return found->second;
}

rive::rcp<rive::Font> systemFallback(const rive::Font::FallbackRequest& request)
{
  if (__builtin_available(android 29, *))
  {
    // The whole cluster, so a keycap's digit asks for the emoji face.
    std::vector<uint16_t> text;
    for (rive::Unichar unichar : request.cluster)
    {
      uint16_t units[2];
      int count = rive::UTF::ToUTF16(unichar, units);
      text.insert(text.end(), units, units + count);
    }
    AFontMatcher* matcher = AFontMatcher_create();
    AFont* match = AFontMatcher_match(
        matcher,
        "sans-serif",
        text.data(),
        (uint32_t)text.size(),
        nullptr);
    AFontMatcher_destroy(matcher);
    rive::rcp<rive::Font> font = riveFont(
        AFont_getFontFilePath(match),
        AFont_getCollectionIndex(match));
    AFont_close(match);
    return font;
  }
  return nullptr;
}
} // namespace

bool useSystemFallbackFonts(bool)
{
  if (__builtin_available(android 29, *))
  {
    rive::Font::gFallbackRequestProc = systemFallback;
    return true;
  }
  return false;
}

rive::rcp<rive::Font> emojiFont() { return nullptr; }
} // namespace evi
