#ifndef _RIVE_CLI_PLAYER_SIDECAR_ASSET_LOADER_HPP_
#define _RIVE_CLI_PLAYER_SIDECAR_ASSET_LOADER_HPP_

#include "rive/file_asset_loader.hpp"
#include "rive/refcnt.hpp"
#include <string>

namespace rive::cli
{

// Loads referenced sidecars beside the built .riv. In-band bytes win, so a
// stale sidecar from a previous export mode never shadows an embedded
// asset.
rive::rcp<rive::FileAssetLoader> makeSidecarAssetLoader(std::string directory);

} // namespace rive::cli
#endif
