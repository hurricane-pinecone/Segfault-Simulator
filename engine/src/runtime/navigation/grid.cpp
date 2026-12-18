#include "engine/runtime/navigation/grid.h"

#include <algorithm>
#include <cstddef>
#include <vector>

namespace sfs::nav
{

void chamfer(std::vector<float>& d,
             int w,
             int h,
             float straight,
             float diagonal)
{
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x)
    {
      float& v = d[static_cast<std::size_t>(y) * w + x];

      if (x > 0)
        v = std::min(v, d[static_cast<std::size_t>(y) * w + x - 1] + straight);

      if (y > 0)
      {
        const std::size_t up = static_cast<std::size_t>(y - 1) * w + x;
        v = std::min(v, d[up] + straight);

        if (x > 0)
          v = std::min(v, d[up - 1] + diagonal);

        if (x + 1 < w)
          v = std::min(v, d[up + 1] + diagonal);
      }
    }

  for (int y = h - 1; y >= 0; --y)
    for (int x = w - 1; x >= 0; --x)
    {
      float& v = d[static_cast<std::size_t>(y) * w + x];

      if (x + 1 < w)
        v = std::min(v, d[static_cast<std::size_t>(y) * w + x + 1] + straight);

      if (y + 1 < h)
      {
        const std::size_t dn = static_cast<std::size_t>(y + 1) * w + x;
        v = std::min(v, d[dn] + straight);

        if (x > 0)
          v = std::min(v, d[dn - 1] + diagonal);

        if (x + 1 < w)
          v = std::min(v, d[dn + 1] + diagonal);
      }
    }
}

} // namespace sfs::nav
