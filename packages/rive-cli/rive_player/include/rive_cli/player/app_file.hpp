#pragma once

#include <string>

namespace rive::cli
{
// Whether [rivPath] is the app's own [fileName], since a launch argument can
// name any file.
inline bool isAppFile(
    const std::string& directory,
    const std::string& fileName,
    const std::string& rivPath)
{
  return rivPath == directory + "/" + fileName;
}

#if defined(EVI_PLATFORM_IOS)
std::string appBundleDirectory();

// The bundle lists names decomposed, however the build spelled them.
std::string decomposed(const std::string& text);
#endif
} // namespace rive::cli
