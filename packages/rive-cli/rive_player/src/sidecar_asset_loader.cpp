#include "rive_cli/player/sidecar_asset_loader.hpp"

#include "rive/assets/file_asset.hpp"
#include "rive/simple_array.hpp"
#include <fstream>

namespace rive::cli
{
namespace
{
class SidecarAssetLoader : public FileAssetLoader
{
public:
  SidecarAssetLoader(std::string directory) : m_directory(std::move(directory))
  {}

  bool loadContents(
      FileAsset& asset,
      Span<const uint8_t> inBandBytes,
      Factory* factory) override
  {
    if (inBandBytes.size() > 0)
    {
      return false;
    }
    // Arbitrary rivs never passed the exporter's name validation; a
    // separator would escape the assets directory and a colon is a
    // Windows drive prefix doing the same.
    std::string filename = asset.uniqueFilename();
    if (filename.find('/') != std::string::npos ||
        filename.find('\\') != std::string::npos ||
        filename.find(':') != std::string::npos)
    {
      return false;
    }
    // A hosted asset resolves through the CDN, never a stale sidecar
    // from an earlier referenced build.
    if (asset.cdnUuid().size() > 0)
    {
      return false;
    }
    std::ifstream stream(
        m_directory + "/" + filename,
        std::ios::binary | std::ios::ate);
    if (!stream)
    {
      return false;
    }
    SimpleArray<uint8_t> bytes((size_t)stream.tellg());
    stream.seekg(0);
    stream.read((char*)bytes.data(), (std::streamsize)bytes.size());
    if (!stream.good())
    {
      return false;
    }
    return asset.decode(bytes, factory);
  }

private:
  std::string m_directory;
};
} // namespace

rcp<FileAssetLoader> makeSidecarAssetLoader(std::string directory)
{
  return make_rcp<SidecarAssetLoader>(std::move(directory));
}

} // namespace rive::cli
