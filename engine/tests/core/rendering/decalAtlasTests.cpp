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
  TEST("images should be placed in cells of whole blocks, apart, inside the "
       "atlas")
  {
    constexpr uint32_t ALIGN = DecalAtlasLayout::ALIGN;
    DecalAtlasLayout atlas;
    atlas.reset(256);
    std::vector<glm::uvec4> cells;
    const glm::uvec2 sizes[] = {
        {64, 64}, {30, 30}, {100, 20}, {64, 64}, {16, 60}, {50, 50}};

    for (const glm::uvec2 size : sizes)
    {
      const std::optional<glm::uvec4> at = atlas.place(size);
      CHECK(at.has_value());

      if (!at)
        continue;

      CHECK(at->x % ALIGN == 0u && at->y % ALIGN == 0u);
      CHECK(at->z == size.x && at->w == size.y);
      cells.push_back(glm::uvec4(at->x,
                                 at->y,
                                 (size.x + ALIGN - 1) / ALIGN * ALIGN,
                                 (size.y + ALIGN - 1) / ALIGN * ALIGN));
    }

    bool inside = true, apart = true;

    for (std::size_t i = 0; i < cells.size(); ++i)
    {
      inside = inside && cells[i].x + cells[i].z <= 256 &&
               cells[i].y + cells[i].w <= 256;

      for (std::size_t j = i + 1; j < cells.size(); ++j)
        apart = apart && !overlap(cells[i], cells[j], 0);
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

    const TextureData fitted = fitDecalImage(image, 4, false);
    CHECK(fitted.width == 4u);
    CHECK(fitted.height == 2u);
    CHECK(fitted.rgba.size() == 4u * 2u * 4u);
    CHECK(fitted.rgba[0] == 128u);

    const TextureData kept = fitDecalImage(image, 16, false);
    CHECK(kept.width == 8u);
    CHECK(kept.rgba == image.rgba);

    // As light: half white, half black is half as bright, not byte 128.
    TextureData opaque = image;

    for (std::size_t i = 3; i < opaque.rgba.size(); i += 4)
      opaque.rgba[i] = 255;

    const TextureData lit = fitDecalImage(opaque, 4, true);
    CHECK(lit.rgba[0] > 180u && lit.rgba[0] < 195u);
  }

  TEST("a colour image's see-through texels shouldn't darken it as it's "
       "halved")
  {
    TextureData image;
    image.width = 2;
    image.height = 2;
    image.rgba = {255, 0, 0, 255, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    const TextureData half = halveDecalImage(image, true);
    CHECK(half.width == 1u && half.height == 1u);
    CHECK(half.rgba[0] == 255u);
    CHECK(half.rgba[1] == 0u);
    CHECK(half.rgba[3] == 64u);
  }

  TEST("an image's mips should each be half the last, odd sides rounded up")
  {
    TextureData image;
    image.width = 100;
    image.height = 60;
    image.rgba.assign(100 * 60 * 4, 200);
    const std::vector<TextureData> mips = decalImageMips(image, 5, true);
    CHECK(mips.size() == 4u);

    if (mips.size() == 4u)
    {
      CHECK(mips[0].width == 50u && mips[0].height == 30u);
      CHECK(mips[1].width == 25u && mips[1].height == 15u);
      CHECK(mips[2].width == 13u && mips[2].height == 8u);
      CHECK(mips[3].width == 7u && mips[3].height == 4u);
      CHECK(mips[3].rgba[0] == 200u); // a flat image stays flat
    }

    CHECK(decalImageMips(image, 1, true).empty());
  }

  return testing::report("decalAtlasTests");
}
