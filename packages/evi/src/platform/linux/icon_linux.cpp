#if defined(EVI_PLATFORM_LINUX)

#include "icon_linux.hpp"

#include "evi/app.hpp"
#include "evi/window_host.hpp"
#include "png.h"

#include <vector>

namespace evi
{
// Through libpng, which the screenshot encoder links already. Straight
// alpha RGBA, or empty.
static std::vector<uint8_t> decodePng(
    const uint8_t* png,
    size_t size,
    uint32_t& width,
    uint32_t& height)
{
  png_image image = {};
  image.version = PNG_IMAGE_VERSION;
  if (!png_image_begin_read_from_memory(&image, png, size))
  {
    return {};
  }
  image.format = PNG_FORMAT_RGBA;
  std::vector<uint8_t> rgba(PNG_IMAGE_SIZE(image));
  if (!png_image_finish_read(&image, nullptr, rgba.data(), 0, nullptr))
  {
    png_image_free(&image);
    return {};
  }
  width = image.width;
  height = image.height;
  return rgba;
}

void applyLaunchIcon(App& app, WindowHost& host)
{
  rive::Span<const uint8_t> png = app.iconPng();
  if (png.empty())
  {
    return;
  }
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> rgba = decodePng(png.data(), png.size(), width, height);
  if (!rgba.empty())
  {
    host.setProcessIcon(rgba.data(), width, height);
  }
}
} // namespace evi

#endif
