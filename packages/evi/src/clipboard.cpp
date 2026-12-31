#include "evi/clipboard.hpp"

#if !defined(__APPLE__) && !defined(EVI_PLATFORM_LINUX)

namespace evi
{
static std::string g_clipboard;

std::string clipboardText() { return g_clipboard; }

void setClipboardText(const std::string& text) { g_clipboard = text; }
} // namespace evi

#endif
