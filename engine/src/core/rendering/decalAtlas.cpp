#include "engine/core/rendering/decalAtlas.h"

#include "engine/core/rendering/mesh.h"

#include <glm/glm/ext/vector_uint2.hpp>
#include <glm/glm/ext/vector_uint4.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace sfs
{

std::optional<glm::uvec4> DecalAtlasLayout::place(glm::uvec2 size)
{
  const glm::uvec2 room = size + glm::uvec2(2 * PADDING);

  if (size.x == 0 || size.y == 0 || room.x > m_size || room.y > m_size)
    return std::nullopt;

  // The first row it fits in that isn't much taller than it, so short
  // images don't take tall rows' room.
  for (Row& row : m_rows)
    if (room.y <= row.height && row.height <= room.y * 2 &&
        row.used + room.x <= m_size)
    {
      const glm::uvec4 at(row.used + PADDING, row.y + PADDING, size);
      row.used += room.x;
      return at;
    }

  if (m_top + room.y > m_size)
    return std::nullopt;

  m_rows.push_back(Row{m_top, room.y, room.x});
  const glm::uvec4 at(PADDING, m_top + PADDING, size);
  m_top += room.y;
  return at;
}

void DecalAtlasLayout::reset(uint32_t size)
{
  m_rows.clear();
  m_size = size;
  m_top = 0;
}

TextureData fitDecalImage(const TextureData& image, uint32_t most)
{
  most = std::max(most, 1u);
  TextureData fitted = image;

  while (fitted.width > most || fitted.height > most)
  {
    TextureData half;
    half.width = std::max(fitted.width / 2, 1u);
    half.height = std::max(fitted.height / 2, 1u);
    half.nearest = fitted.nearest;
    half.linear = fitted.linear;
    half.rgba.resize(static_cast<std::size_t>(half.width) * half.height * 4);

    for (uint32_t y = 0; y < half.height; ++y)
      for (uint32_t x = 0; x < half.width; ++x)
        for (uint32_t channel = 0; channel < 4; ++channel)
        {
          uint32_t sum = 0;

          for (uint32_t dy = 0; dy < 2; ++dy)
            for (uint32_t dx = 0; dx < 2; ++dx)
            {
              const uint32_t sx = std::min(x * 2 + dx, fitted.width - 1);
              const uint32_t sy = std::min(y * 2 + dy, fitted.height - 1);
              sum +=
                  fitted
                      .rgba[(static_cast<std::size_t>(sy) * fitted.width + sx) *
                                4 +
                            channel];
            }

          half.rgba[(static_cast<std::size_t>(y) * half.width + x) * 4 +
                    channel] = static_cast<uint8_t>((sum + 2) / 4);
        }

    fitted = std::move(half);
  }

  return fitted;
}

} // namespace sfs
