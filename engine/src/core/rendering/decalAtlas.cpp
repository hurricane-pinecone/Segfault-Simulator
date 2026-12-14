#include "engine/core/rendering/decalAtlas.h"

#include "engine/core/rendering/mesh.h"

#include <glm/glm/ext/vector_uint2.hpp>
#include <glm/glm/ext/vector_uint4.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace sfs
{

namespace
{
// An sRGB byte as light (0 to 1).
const std::array<float, 256>& linearOfSrgb()
{
  static const std::array<float, 256> table = []
  {
    std::array<float, 256> made{};

    for (int i = 0; i < 256; ++i)
    {
      const float c = static_cast<float>(i) / 255.0f;
      made[i] =
          c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
    }

    return made;
  }();
  return table;
}

// Light (0 to 1) as an sRGB byte.
uint8_t srgbOfLinear(float c)
{
  c = std::clamp(c, 0.0f, 1.0f);
  const float s =
      c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
  return static_cast<uint8_t>(std::lround(s * 255.0f));
}

uint32_t roundUp(uint32_t value, uint32_t multiple)
{
  return (value + multiple - 1) / multiple * multiple;
}
} // namespace

std::optional<glm::uvec4> DecalAtlasLayout::place(glm::uvec2 size)
{
  const glm::uvec2 cell(roundUp(size.x, ALIGN), roundUp(size.y, ALIGN));

  if (size.x == 0 || size.y == 0 || cell.x > m_size || cell.y > m_size)
    return std::nullopt;

  // The first row it fits in that isn't much taller than it, so short
  // images don't take tall rows' room.
  for (Row& row : m_rows)
    if (cell.y <= row.height && row.height <= cell.y * 2 &&
        row.used + cell.x <= m_size)
    {
      const glm::uvec4 at(row.used, row.y, size);
      row.used += cell.x;
      return at;
    }

  if (m_top + cell.y > m_size)
    return std::nullopt;

  m_rows.push_back(Row{m_top, cell.y, cell.x});
  const glm::uvec4 at(0, m_top, size);
  m_top += cell.y;
  return at;
}

void DecalAtlasLayout::reset(uint32_t size)
{
  m_rows.clear();
  m_size = size;
  m_top = 0;
}

std::vector<TextureData>
decalImageMips(const TextureData& image, uint32_t levels, bool colour)
{
  std::vector<TextureData> mips;

  if (levels <= 1)
    return mips;

  mips.reserve(levels - 1);
  mips.push_back(halveDecalImage(image, colour));

  while (mips.size() + 1 < levels)
    mips.push_back(halveDecalImage(mips.back(), colour));

  return mips;
}

TextureData fitDecalImage(const TextureData& image, uint32_t most, bool colour)
{
  most = std::max(most, 1u);
  TextureData fitted = image;

  while (fitted.width > most || fitted.height > most)
    fitted = halveDecalImage(fitted, colour);

  return fitted;
}

TextureData halveDecalImage(const TextureData& image, bool colour)
{
  const std::array<float, 256>& linear = linearOfSrgb();
  TextureData half;
  half.width = std::max((image.width + 1) / 2, 1u);
  half.height = std::max((image.height + 1) / 2, 1u);
  half.nearest = image.nearest;
  half.linear = image.linear;
  half.rgba.resize(static_cast<std::size_t>(half.width) * half.height * 4);

  if (image.width == 0 || image.height == 0 ||
      image.rgba.size() <
          static_cast<std::size_t>(image.width) * image.height * 4)
    return half;

  const auto texel = [&](uint32_t x, uint32_t y)
  {
    x = std::min(x, image.width - 1);
    y = std::min(y, image.height - 1);
    return &image.rgba[(static_cast<std::size_t>(y) * image.width + x) * 4];
  };

  for (uint32_t y = 0; y < half.height; ++y)
    for (uint32_t x = 0; x < half.width; ++x)
    {
      const uint8_t* four[4] = {texel(x * 2, y * 2),
                                texel(x * 2 + 1, y * 2),
                                texel(x * 2, y * 2 + 1),
                                texel(x * 2 + 1, y * 2 + 1)};
      uint8_t* out =
          &half.rgba[(static_cast<std::size_t>(y) * half.width + x) * 4];
      uint32_t alpha = 0;

      for (const uint8_t* source : four)
        alpha += source[3];

      out[3] = static_cast<uint8_t>((alpha + 2) / 4);

      if (!colour)
      {
        for (int c = 0; c < 3; ++c)
          out[c] = static_cast<uint8_t>(
              (four[0][c] + four[1][c] + four[2][c] + four[3][c] + 2) / 4);

        continue;
      }

      // Light, weighted by how solid each texel is (all see-through: plain).
      for (int c = 0; c < 3; ++c)
      {
        float weighted = 0.0f;
        float plain = 0.0f;

        for (const uint8_t* source : four)
        {
          weighted += linear[source[c]] * static_cast<float>(source[3]);
          plain += linear[source[c]];
        }

        out[c] = srgbOfLinear(alpha > 0 ? weighted / static_cast<float>(alpha)
                                        : plain / 4.0f);
      }
    }

  return half;
}

} // namespace sfs
