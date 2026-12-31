#ifndef _EVI_RESTART_HPP_
#define _EVI_RESTART_HPP_

#include <string>
#include <vector>

namespace evi
{
// iOS only: before the next frame the app is destroyed and made anew with args
// on the same window. What it had posted to the main thread never runs.
void restartApp(std::vector<std::string> args);
} // namespace evi

#endif
