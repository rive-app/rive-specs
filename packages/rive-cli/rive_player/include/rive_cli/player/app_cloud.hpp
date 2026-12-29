#pragma once

#ifdef WITH_RIVE_SCRIPTNET
#include "rive/scriptnet/net.hpp"
#include "rive_cli/player/app_file.hpp"
#include <cstdint>
#include <sstream>
#include <string>

namespace rive::cli
{
// Reads the asset `rive build` bundled. False unless rivPath is the file it
// names in directory, since only the app's own file may use its device key.
inline bool readAppCloudConfig(
    const std::string& text,
    const std::string& directory,
    const std::string& rivPath,
    scriptnet::CloudEndpoint& endpoint)
{
  std::istringstream config(text);
  std::string fileName;
  return std::getline(config, endpoint.baseUrl) &&
         std::getline(config, endpoint.namespaceId) &&
         std::getline(config, fileName) &&
         isAppFile(directory, fileName, rivPath);
}

// What a device key belongs to, so it never says hello for another game.
inline std::string cloudKeyScope(const scriptnet::CloudEndpoint& endpoint)
{
  return endpoint.baseUrl + "\n" + endpoint.namespaceId;
}

#if defined(EVI_PLATFORM_ANDROID) || defined(EVI_PLATFORM_IOS)
// The endpoint for the standalone app's own file, 0 for any other.
uint64_t appCloudEndpoint(const std::string& rivPath);
#endif
} // namespace rive::cli
#endif
