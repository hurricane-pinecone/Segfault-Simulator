#pragma once

#include "engine/core/rendering/mesh.h"

#include <glm/glm/ext/vector_uint2.hpp>
#include <glm/glm/ext/vector_uint4.hpp>

#include <cstdint>
#include <optional>
#include <vector>

namespace sfs
{

/**
 * Where images go in the decal atlas (the square texture projected decals'
 * images share): rows of images laid left to right, a new row above the last
 * once one's full (shelf packing), each image kept a few texels from its
 * neighbours so filtering doesn't bleed them together. Images are never taken
 * out: the atlas is laid out again from empty when it's made again (a new
 * size).
 *
 * Memory: a few numbers a row, reused; placing an image is linear in the
 * rows.
 */
class DecalAtlasLayout
{
public:
  /**
   * Finds room for an image.
   * @param size the image's size, in texels
   * @return where it goes (xy its corner, zw its size), or none when the
   *         atlas is full or it's bigger than the atlas
   */
  std::optional<glm::uvec4> place(glm::uvec2 size);
  /**
   * Empties it, at a new size.
   * @param size its width and height, in texels
   */
  void reset(uint32_t size);
  /** @return its width and height, in texels (0 before reset()) */
  uint32_t size() const { return m_size; }

  /** Texels kept clear round each image. */
  static constexpr uint32_t PADDING = 2;

private:
  struct Row
  {
    uint32_t y = 0;
    uint32_t height = 0;
    uint32_t used = 0; // texels across taken
  };

  std::vector<Row> m_rows;
  uint32_t m_size = 0;
  uint32_t m_top = 0; // texels up the rows take
};

/**
 * An image made to fit within `most` texels each way: halved (each texel the
 * mean of the four it covers) until it does.
 * @param image the image
 * @param most the most texels it may be across or down (at least 1)
 * @return the image, or a smaller copy
 */
TextureData fitDecalImage(const TextureData& image, uint32_t most);

} // namespace sfs
