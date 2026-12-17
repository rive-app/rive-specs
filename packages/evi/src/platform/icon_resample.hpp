#ifndef _EVI_ICON_RESAMPLE_HPP_
#define _EVI_ICON_RESAMPLE_HPP_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace evi
{
// Straight alpha RGBA resampled to a size square, shrunk with a box filter
// since the shells scale an oversized icon nearest neighbour and chew any
// diagonal.
inline std::vector<uint8_t> resampleIcon(
    const uint8_t* rgba,
    uint32_t width,
    uint32_t height,
    uint32_t size)
{
  std::vector<uint8_t> out((size_t)size * size * 4);
  for (uint32_t y = 0; y < size; y++)
  {
    const uint32_t y0 = y * height / size;
    const uint32_t y1 = std::max(y0 + 1, (y + 1) * height / size);
    for (uint32_t x = 0; x < size; x++)
    {
      const uint32_t x0 = x * width / size;
      const uint32_t x1 = std::max(x0 + 1, (x + 1) * width / size);
      // Colour weighted by alpha, so transparent pixels never bleed.
      uint64_t sum[4] = {0, 0, 0, 0};
      for (uint32_t sy = y0; sy < y1; sy++)
      {
        for (uint32_t sx = x0; sx < x1; sx++)
        {
          const uint8_t* p = rgba + ((size_t)sy * width + sx) * 4;
          for (int c = 0; c < 3; c++)
          {
            sum[c] += (uint64_t)p[c] * p[3];
          }
          sum[3] += p[3];
        }
      }
      const uint64_t count = (uint64_t)(y1 - y0) * (x1 - x0);
      uint8_t* o = out.data() + ((size_t)y * size + x) * 4;
      for (int c = 0; c < 3; c++)
      {
        o[c] = sum[3] ? (uint8_t)(sum[c] / sum[3]) : 0;
      }
      o[3] = (uint8_t)(sum[3] / count);
    }
  }
  return out;
}
} // namespace evi

#endif
