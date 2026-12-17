#ifndef _EVI_CLIPBOARD_HPP_
#define _EVI_CLIPBOARD_HPP_

#include <string>

namespace evi
{
// System clipboard text; platforms without a native backend fall back to an
// in-process buffer.
std::string clipboardText();
void setClipboardText(const std::string& text);
} // namespace evi

#endif
