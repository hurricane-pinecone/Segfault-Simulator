#pragma once

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float4.hpp>

#include <cstdint>
#include <memory>
#include <span>

namespace sfs
{

struct TextureData;

/**
 * A stain layer: marks that merge (blood pooling, spilt paint, oil) stamped
 * on the GPU into one surface lying on the ground, rather than each drawn as
 * a quad of its own (see DecalModule::setStainLayer()). Where marks overlap
 * they become one shape with one edge: their colours blend and their wet
 * rim runs round the outline of the whole, never through it.
 *
 * The layer is a texture array of tiles, STAIN_TILE_TEXELS square, made only
 * where something stains the ground, and kept until the most tiles are in
 * use, when the one stained longest ago is cleared for the next. Each tile's
 * texels hold the stains' colour, premultiplied, and their coverage (stamped
 * "over" one another). Its edge is a gutter of STAIN_TILE_GUTTER texels it
 * shares with its neighbours (a stamp near the edge is drawn into each), so
 * the rim, worked out from the coverage around each point as it's drawn, runs
 * on across tile edges.
 *
 * GPU memory: 256 KB a tile (RGBA8), the array growing by doubling up to
 * the most tiles. Per frame: nothing unless something's stamped (a render
 * pass for each tile stamped, a quad a stamp); drawing is one see-through
 * quad a tile, each of its pixels lit once.
 */

/** Texels across a stain tile, its gutter included. */
inline constexpr int STAIN_TILE_TEXELS = 256;
/** Texels round a stain tile's edge shared with the tiles beside it. */
inline constexpr int STAIN_TILE_GUTTER = 8;
/** The most tiles a stain layer keeps (a texture array's guaranteed layers). */
inline constexpr int STAIN_MOST_TILES = 256;

/** How a stain layer looks, and how much it keeps. */
struct StainLayerSettings
{
  bool operator==(const StainLayerSettings&) const = default;

  /** World units (the game's plane's) across a texel. */
  float texel = 0.02f;
  /** The most tiles kept, up to STAIN_MOST_TILES: past it, the tile
   *  stained longest ago is cleared for the next. */
  int maxTiles = 128;
  /** 0 mirror-smooth (wet) to 1 matte. */
  float roughness = 0.1f;
  /** How wide the raised edge round a stain is (world units). */
  float rimWidth = 0.05f;
  /** How steeply that edge rises: how much it catches the light. */
  float rimHeight = 1.0f;
  /** How much darker a stain's deep middle is than its edge, 0 to 1. */
  float depthShade = 0.35f;
};

/**
 * A shape stamped into one tile of a stain layer, in the tile's texture
 * space (0 to 1 across the tile, gutter included; u along the plane's +x, v
 * down its +y), its image's alpha tinted by `color`.
 */
struct StainStamp
{
  /** Where its middle lands. */
  glm::vec2 centre{0.5f};
  /** From its middle to the middle of its image's right edge (its +u). */
  glm::vec2 halfU{0.0f};
  /** From its middle to the middle of its image's bottom edge (its +v). */
  glm::vec2 halfV{0.0f};
  /** Linear colour, and how much of it shows (0 to 1). */
  glm::vec4 color{1.0f};
  /** The tile it's stamped into (0 to the layer's most tiles). */
  uint32_t tile = 0;
  /** Its image: an index into the update's shapes. */
  uint32_t shape = 0;
};

/**
 * What's stamped into a stain layer in one go (IRenderer::stampStains()):
 * tiles cleared first, then stamps in order (grouped by tile, for fewer
 * passes).
 */
struct StainUpdate
{
  /** Tiles emptied before anything's stamped (new, or reused). */
  std::span<const uint32_t> cleared;
  /** The images stamps take their shape from (their alpha). */
  std::span<const std::shared_ptr<const TextureData>> shapes;
  /** The stamps. */
  std::span<const StainStamp> stamps;
};

} // namespace sfs
