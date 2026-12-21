#include "evi/screenshot.hpp"

#include "evi/window.hpp"

#include <png.h>
#include <cstdio>
#include <vector>

namespace evi
{

bool writePNG(
    const char* path,
    const uint8_t* rgba,
    uint32_t width,
    uint32_t height)
{
  FILE* file = fopen(path, "wb");
  if (file == nullptr)
  {
    return false;
  }
  png_structp png = png_create_write_struct(
      PNG_LIBPNG_VER_STRING,
      nullptr,
      nullptr,
      nullptr);
  if (png == nullptr)
  {
    fclose(file);
    return false;
  }
  png_infop info = png_create_info_struct(png);
  if (info == nullptr)
  {
    png_destroy_write_struct(&png, nullptr);
    fclose(file);
    return false;
  }
  if (setjmp(png_jmpbuf(png)))
  {
    png_destroy_write_struct(&png, &info);
    fclose(file);
    return false;
  }
  png_init_io(png, file);
  png_set_IHDR(
      png,
      info,
      width,
      height,
      8,
      PNG_COLOR_TYPE_RGBA,
      PNG_INTERLACE_NONE,
      PNG_COMPRESSION_TYPE_DEFAULT,
      PNG_FILTER_TYPE_DEFAULT);
  // The default level takes five times as long for files a tenth smaller.
  png_set_compression_level(png, 4);
  png_write_info(png, info);

  std::vector<png_bytep> rows(height);
  for (uint32_t y = 0; y < height; ++y)
  {
    rows[y] = const_cast<png_bytep>(rgba + (size_t)y * width * 4);
  }
  png_write_image(png, rows.data());
  png_write_end(png, nullptr);

  png_destroy_write_struct(&png, &info);
  fclose(file);
  return true;
}

bool captureWindowPNG(Window* window, const char* path)
{
  if (window == nullptr)
  {
    return false;
  }
  size_t byteCount = window->requiredReadbackBytes();
  if (byteCount == 0)
  {
    return false;
  }
  std::vector<uint8_t> pixels(byteCount);
  if (!window->readPixels(pixels.data(), byteCount))
  {
    return false;
  }
  return writePNG(path, pixels.data(), window->width(), window->height());
}

} // namespace evi
