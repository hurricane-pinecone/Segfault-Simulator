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
 * How many sizes of itself the decal atlas holds (its mip levels): full size,
 * then each half the last. A mark far off reads a smaller one, so it doesn't
 * shimmer.
 */
inline constexpr uint32_t DECAL_ATLAS_LEVELS = 5;

/**
 * Where images go in the decal atlas (the square texture projected decals'
 * images share): rows of images laid left to right, a new row above the last
 * once one's full (shelf packing). Each image takes a cell of whole blocks of
 * DECAL_ATLAS_ALIGN texels, so at every one of the atlas's sizes no texel is
 * shared by two images and they never bleed together. Images are never taken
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
   * @return where it goes (xy its corner, a multiple of ALIGN; zw its size),
   *         or none when the atlas is full or it's bigger than the atlas
   */
  std::optional<glm::uvec4> place(glm::uvec2 size);
  /**
   * Empties it, at a new size.
   * @param size its width and height, in texels (a multiple of ALIGN)
   */
  void reset(uint32_t size);
  /** @return its width and height, in texels (0 before reset()) */
  uint32_t size() const { return m_size; }

  /** The texels each image's cell is a whole number of, across and down: one
   *  texel of the atlas's smallest size. */
  static constexpr uint32_t ALIGN = 1u << (DECAL_ATLAS_LEVELS - 1);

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
 * An image made to fit within `most` texels each way: halved
 * (halveDecalImage()) until it does.
 * @param image the image
 * @param most the most texels it may be across or down (at least 1)
 * @param colour whether it's a colour image (sRGB, see halveDecalImage())
 * @return the image, or a smaller copy
 */
TextureData fitDecalImage(const TextureData& image, uint32_t most, bool colour);

/**
 * An image at half its size (an odd side rounded up, its last texel
 * repeated), each texel made from the four it covers. A colour image's
 * colour is averaged as light (its sRGB undone, then done again), weighted by
 * how solid each texel is, so see-through texels don't darken its edges; its
 * alpha and a data image's channels (a normal map's) are plain means.
 * @param image the image
 * @param colour whether it's a colour image
 * @return the half-size image
 */
TextureData halveDecalImage(const TextureData& image, bool colour);

/**
 * An image's smaller sizes for the decal atlas's mip levels: each half the
 * last, from half its size.
 * @param image the image (its full size: level 0)
 * @param levels how many levels the atlas has (the result has one fewer)
 * @param colour whether it's a colour image (see halveDecalImage())
 * @return levels 1 to `levels` - 1
 */
std::vector<TextureData>
decalImageMips(const TextureData& image, uint32_t levels, bool colour);

} // namespace sfs
