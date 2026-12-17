#ifndef _EVI_ATTENTION_HPP_
#define _EVI_ATTENTION_HPP_

#include <string>

namespace evi
{
// Sets the label on the app's icon in the Dock, such as a count; empty
// clears it. Platforms without one ignore it.
void setBadge(const std::string& label);
// Asks once for the user's attention, as the Dock bouncing the app's icon
// once, while the app is in the background. Platforms without one ignore it.
void requestAttention();
} // namespace evi

#endif
