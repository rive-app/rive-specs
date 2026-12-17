#include "evi/on_screen_keyboard.hpp"

// Android and iOS define it in their platform files.
#if !defined(__ANDROID__) && !defined(EVI_PLATFORM_IOS)

namespace evi
{
void setOnScreenKeyboardVisible(bool) {}
} // namespace evi

#endif
