#include "../../testHarness.h"
#include "engine/core/rendering/decalAtlas.h"
#include "engine/core/rendering/mesh.h"

#include <glm/glm/ext/vector_uint2.hpp>
#include <glm/glm/ext/vector_uint4.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

using namespace sfs;

namespace
{
bool overlap(const glm::uvec4& a, const glm::uvec4& b, uint32_t gap)
{
  return a.x < b.x + b.z + gap && b.x < a.x + a.z + gap &&
         a.y < b.y + b.w + gap && b.y < a.y + a.w + gap;
}
} // namespace

int main()
{
  TEST("images should be placed apart, padded, inside the atlas")
  {
    DecalAtlasLayout atlas;
    atlas.reset(256);
    std::vector<glm::uvec4> placed;
    const glm::uvec2 sizes[] = {
        {64, 64}, {32, 32}, {100, 20}, {64, 64}, {16, 60}, {50, 50}};

    for (const glm::uvec2 size : sizes)
    {
      const std::optional<glm::uvec4> at = atlas.place(size);
      CHECK(at.has_value());

      if (at)
        placed.push_back(*at);
    }

    bool inside = true, apart = true;

    for (std::size_t i = 0; i < placed.size(); ++i)
    {
      inside = inside && placed[i].x >= DecalAtlasLayout::PADDING &&
               placed[i].y >= DecalAtlasLayout::PADDING &&
               placed[i].x + placed[i].z <= 256 - DecalAtlasLayout::PADDING &&
               placed[i].y + placed[i].w <= 256 - DecalAtlasLayout::PADDING;

      for (std::size_t j = i + 1; j < placed.size(); ++j)
        apart =
            apart && !overlap(placed[i], placed[j], DecalAtlasLayout::PADDING);
    }

    CHECK(inside);
    CHECK(apart);
  }

  TEST("a full atlas, or an image bigger than it, should place nothing; "
       "emptied, it should take them again")
  {
    DecalAtlasLayout atlas;
    atlas.reset(128);
    CHECK(!atlas.place({200, 10}).has_value());
    int fitted = 0;

    while (atlas.place({60, 60}))
      ++fitted;

    CHECK(fitted == 4);
    atlas.reset(128);
    CHECK(atlas.place({60, 60}).has_value());
    CHECK(atlas.size() == 128u);
  }

  TEST("an image too big should be halved until it fits, each texel the mean "
       "of those it covers")
  {
    TextureData image;
    image.width = 8;
    image.height = 4;
    image.rgba.assign(8 * 4 * 4, 0);

    for (uint32_t x = 0; x < 8; x += 2) // every other column white
      for (uint32_t y = 0; y < 4; ++y)
        for (int c = 0; c < 4; ++c)
          image.rgba[(y * 8 + x) * 4 + c] = 255;

    const TextureData fitted = fitDecalImage(image, 4);
    CHECK(fitted.width == 4u);
    CHECK(fitted.height == 2u);
    CHECK(fitted.rgba.size() == 4u * 2u * 4u);
    CHECK(fitted.rgba[0] == 128u);

    const TextureData kept = fitDecalImage(image, 16);
    CHECK(kept.width == 8u);
    CHECK(kept.rgba == image.rgba);
  }

  return testing::report("decalAtlasTests");
}
