#pragma once

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace sfs
{

struct TextureData;

/**
 * Ground pressed in and pushed up: tyre tracks, ruts, grooves, footprints on
 * a deformable terrain (TerrainMaterial::deformable; see DeformationModule,
 * which draws it and feeds it from DeformerComponent entities).
 *
 * A DeformationMap is how far the ground at each texel of the world's XY is
 * off the terrain's own surface (metres: negative pressed down, positive
 * pushed up), DEFORMATION_TEXEL across, kept in tiles of TILE x TILE made
 * only where something has touched the ground: a big field costs nothing
 * until it's driven over, and memory grows with the tracks, not the land
 * (about 16 KB a tile, 1.9 m square).
 *
 * Everything that changes it goes through press(): for each texel touched,
 * the offset it's pressed down to. Soil pressed out of the way is pushed up
 * alongside as a ridge (a share of it, the rest compacted), to the sides of
 * the way it's going, and walls steeper than soil stands slump. Nothing
 * presses deeper than DEEPEST_DEFORMATION.
 *
 * It's plain data on the CPU: games read it (vehicles settling into ruts),
 * the puddles are found with it, and save() / load() keep it with a saved
 * game.
 */

/** World units across a deformation texel (about a tyre lug). */
inline constexpr float DEFORMATION_TEXEL = 0.03f;
/** The deepest the ground is pressed (metres below its own surface). */
inline constexpr float DEEPEST_DEFORMATION = 0.5f;

/**
 * Texels a deformer (or a stamp) presses, over a rectangle of the map's
 * texels: for each, the offset it's pressed down to (NaN: not under it), and
 * how much of the texel it covers (its edges' texels pressed part way, so
 * they slope rather than step; empty: all of each).
 */
struct Footprint
{
  /** Whether it covers no texels. */
  inline bool empty() const { return size.x <= 0 || size.y <= 0; }

  /** How much of each texel it covers, 0 to 1 (row-major; empty: all of each).
   */
  std::vector<float> coverage;
  /** The rectangle's first texel (world texel index). */
  glm::ivec2 from{0};
  /** The rectangle's texels in x and y. */
  glm::ivec2 size{0};
  /** The offset each texel's pressed down to (row-major; NaN: not under it). */
  std::vector<float> target;
};

/** How press() pushes displaced soil up. */
struct PressSettings
{
  /**
   * Which way the deformer moves (world XY, any length; zero: still): its
   * ridge goes mostly to the sides.
   */
  glm::vec2 motion{0.0f};
  /** The share of what's pressed out pushed up, 0 to 1. */
  float ridge = 0.5f;
  /** The highest a ridge gets (metres above the surface). */
  float ridgeMost = 0.05f;
  /** How far out from the pressed texels the ridge reaches (metres). */
  float ridgeWidth = 0.12f;
  /** The steepest the soil around stands (rise over run): steeper, it slumps.
   */
  float steepest = 1.2f;
  /**
   * A tyre's tread (how far its lugs stand proud, metres; 0: none):
   * slumping leaves the bottom this deep of the ground it's on alone (a
   * rut's floor, its lug marks), so walls slump, not its tread.
   */
  float tread = 0.0f;
};

class DeformationMap
{
public:
  /**
   * An empty map (flat everywhere).
   * @param texel world units across a texel (at least a millimetre)
   */
  explicit DeformationMap(float texel = DEFORMATION_TEXEL);
  /**
   * Whether it has any tile in a block of tiles, without listing them.
   * @param first the block's lowest tile, as a tile index
   * @param count how many tiles the block spans in x and y
   * @return true if one of its tiles is in the block
   */
  bool anyTileIn(glm::ivec2 first, glm::ivec2 count) const;
  /** A texel's offset (0 where nothing's touched it). */
  float at(glm::ivec2 texel) const;
  /** A texel's centre (world XY). */
  glm::vec2 centerOf(glm::ivec2 texel) const;
  /** Whether anything's changed since takeChanged(). */
  inline bool changed() const { return !m_changed.empty(); }
  /** Flatten a world XY rectangle (e.g. where the ground's been levelled). */
  void clear(glm::vec2 low, glm::vec2 high);
  /** Flatten inside a world XY polygon (its corners in order). */
  void clear(std::span<const glm::vec2> polygon);
  /** Flatten everywhere. */
  void clearAll();
  /** The lowest offset in it (0 or below; kept as it's pressed, so after
   * relax() or clear() it may be lower than what's left). */
  inline float deepest() const { return m_deepest; }
  /** Whether it has no tiles (flat everywhere). */
  inline bool empty() const { return m_tiles.empty(); }
  /**
   * A tile's offsets as half floats (rows from its lowest y, TILE x TILE),
   * for the GPU; zeros for a tile it doesn't have.
   */
  void halves(glm::ivec2 tile, std::span<uint16_t> out) const;
  /**
   * Takes back what save() packed, in place of what it had.
   * @param bytes save()'s bytes
   * @return false, leaving it empty, if they aren't a map's
   */
  bool load(std::span<const uint8_t> bytes);
  /**
   * The lowest offset over each texel of a coarser grid (`origin` its
   * corner, `texel` across, `size` texels; row-major, 0 where untouched):
   * as the puddles take it (on the GPU), so a rut narrower than their texels
   * still holds water.
   */
  std::vector<float>
  lowestOver(glm::vec2 origin, float texel, glm::ivec2 size) const;
  /**
   * Press texels down to their targets (those above them; deeper than
   * DEEPEST_DEFORMATION is kept to it), pushing a share of the soil up
   * alongside.
   * @return how much was pressed out (cubic metres).
   */
  float press(const Footprint& footprint, const PressSettings& settings = {});
  /**
   * Weather it: each texel eased `smooth` (0..1) toward the average of its
   * neighbours (edges round off, ridges slump into ruts), then `fade`
   * (0..1) of what's left goes (the ground heals). Texels left all but flat
   * go.
   */
  void relax(float smooth, float fade = 0.0f);

  /**
   * Weather only some tiles (tile indices), each by its own amount: `corners`
   * (one for each tile) the smoothing at its four corners (x its lowest x and
   * y, then y the highest x, z the highest y, w both), blended across it, so
   * wet ground can weather while dry ground beside it stays as it is. No
   * fade. Only those tiles change (and are marked changed); tiles it doesn't
   * have are skipped.
   */
  void relax(std::span<const glm::ivec2> tiles,
             std::span<const glm::vec4> corners);
  /** The offset at a world XY point, bilinear between texel centres. */
  float sample(glm::vec2 point) const;
  /**
   * Its offsets packed small, to keep with a saved game: only its tiles,
   * millimetres, runs of flat ground and small steps between neighbours in
   * few bytes. load() takes them back (false, leaving it empty, if they
   * aren't a map's).
   */
  std::vector<uint8_t> save() const;
  /**
   * Sets one texel's offset (making its tile if it's off flat ground).
   * @param texel the texel (world texel index)
   * @param offset its offset (metres; negative pressed down)
   */
  void set(glm::ivec2 texel, float offset);
  /**
   * Press a shape in, e.g. a footprint or a hoof: `size` across (world XY,
   * along its heading and across it), turned `heading` radians from the
   * world's +X, `depth` deep at its deepest, from the ground's offset at
   * `center` as it is. `shape`'s red (sampled smoothly; 1 deepest) is the
   * imprint, from above, its top along the heading; without one, a rounded
   * oval.
   */
  void stamp(glm::vec2 center,
             float heading,
             glm::vec2 size,
             float depth,
             const TextureData* shape = nullptr,
             const PressSettings& settings = {});
  /**
   * The tiles changed since the last call, and forget them.
   * @param out set to the tiles (tile indices), its storage reused
   */
  void takeChanged(std::vector<glm::ivec2>& out);
  /**
   * The tiles changed since the last call to this (as takeChanged(), but
   * kept apart from it: for a game to follow what changes, while its module
   * uploads it), and forget them.
   */
  std::vector<glm::ivec2> takeRevised();
  /** World units across a texel. */
  inline float texel() const { return m_texel; }
  /** The texel a world XY point is in. */
  glm::ivec2 texelOf(glm::vec2 point) const;
  /** How many tiles it has. */
  inline std::size_t tileCount() const { return m_tiles.size(); }
  /** The tile a texel is in. */
  static glm::ivec2 tileOf(glm::ivec2 texel);
  /** Every tile it has (tile indices). */
  std::vector<glm::ivec2> tiles() const;

  /** Texels a tile spans each way. */
  static constexpr int TILE = 64;

private:
  using Tile = std::vector<float>; // TILE * TILE, row-major from the lowest y
  // Texels read and written a run at a time (as press() does), the tile
  // last looked up, and last marked changed, remembered.
  struct Cursor
  {
    int64_t key = std::numeric_limits<int64_t>::min();
    Tile* tile = nullptr;
    int64_t changed = std::numeric_limits<int64_t>::min();
  };

  float at(glm::ivec2 texel, Cursor& cursor);
  // Tiles flat again (every texel within a hair of 0) go.
  void dropFlat(std::span<const glm::ivec2> tiles);
  static int64_t keyOf(glm::ivec2 tile);
  Tile& makeTile(glm::ivec2 tile);
  void markChanged(int64_t key);
  // press()'s second half: the soil pressed out pushed up alongside; and
  // around what was pressed (`first` to `last` in the footprint), walls too
  // steep slumped.
  void pushUp(const Footprint& footprint,
              const std::vector<uint8_t>& under,
              const std::vector<uint8_t>& pressed,
              glm::ivec2 first,
              glm::ivec2 last,
              float pressedOut,
              const PressSettings& settings);
  void set(glm::ivec2 texel, float offset, Cursor& cursor);
  void slump(const Footprint& footprint,
             const std::vector<uint8_t>& under,
             glm::ivec2 first,
             glm::ivec2 last,
             const PressSettings& settings);
  Tile* tileAt(glm::ivec2 tile);
  const Tile* tileAt(glm::ivec2 tile) const;

  float m_texel;
  float m_deepest = 0.0f;
  std::unordered_map<int64_t, Tile> m_tiles;
  std::unordered_set<int64_t> m_changed;
  std::unordered_set<int64_t> m_revised; // takeRevised()'s
};

/**
 * An image's red at texture coordinates, smooth (bilinear).
 * @param image the image
 * @param uv where (clamped; 0, 0 its top left)
 * @return its red there, 0 to 1 (0 for an empty image)
 */
float redAt(const TextureData& image, glm::vec2 uv);

/**
 * A half float's bits, as the GPU reads them.
 * @param value the value
 * @return its IEEE 754 binary16 bits
 */
uint16_t toHalf(float value);

} // namespace sfs
