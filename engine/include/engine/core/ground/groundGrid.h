#pragma once

#include "engine/core/ground/groundLaws.h"
#include "engine/core/ground/groundMaterial.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace sfs
{

/** Something's patch on the ground: a tyre's, a foot's, a roller's. */
struct GroundPatch
{
  /** Its middle (world XY). */
  glm::vec2 centre{0.0f};
  /** The way it faces (a unit vector). */
  glm::vec2 forward{1.0f, 0.0f};
  /** How far it reaches along the way it faces, end to end (metres). */
  float length = 0.3f;
  /** How wide it is (metres). */
  float width = 0.3f;
};

/** What a patch finds under it. */
struct GroundContact
{
  /** How muddy it is, 0 to 1. */
  float mud = 0.0f;
  /** How far below the unpressed surface the patch rests (metres). */
  float rest = 0.0f;
  /** How far apart the ground's depths under it are (metres). */
  float roughness = 0.0f;
  /** How deep it's already pressed in there, on average (metres). */
  float rut = 0.0f;
  /** How soft it is, 0 to 1. */
  float softness = 0.0f;
  /** How wet it is, 0 to 1. */
  float wetness = 0.0f;
};

/**
 * Where something rolling or sliding over the ground has pressed up to, kept
 * by what presses (GroundGrid::roll()).
 */
struct GroundTrack
{
  /** Where it last pressed from; none before its first, or after a jump. */
  std::optional<glm::vec2> from;
};

/**
 * The state of deformable ground, in square cells: how wet, dense and rutted
 * each is, and its material. One flat array of each, in row order from the
 * lowest y. A game writes wetness, material and worked ground straight into
 * it; whatever presses the ground writes density and ruts.
 *
 * Anything that keeps something worked out from cells (paint, routes) looks at
 * the revisions of their tiles (TILE x TILE cells): one goes up whenever a
 * cell in it changes.
 */
class GroundGrid
{
public:
  /**
   * The cell a point is in.
   * @param point the point (world XY)
   * @return it, or none when it's off the grid
   */
  std::optional<glm::ivec2> cellAt(glm::vec2 point) const;

  /** @return a cell's side (metres) */
  float cellSize() const { return m_cell; }

  /** @return a cell's middle (world XY) */
  glm::vec2 centreOf(glm::ivec2 cell) const
  {
    return m_origin + (glm::vec2(cell) + 0.5f) * m_cell;
  }

  /** @return each cell's density, in the cells' order */
  std::span<const float> densities() const { return m_density; }

  /** @return whether it has no cells */
  bool empty() const { return m_wetness.empty(); }

  /** @return a cell's place in the arrays; the cell must be on the grid */
  std::size_t indexOf(glm::ivec2 cell) const
  {
    return static_cast<std::size_t>(cell.y) *
               static_cast<std::size_t>(m_size.x) +
           static_cast<std::size_t>(cell.x);
  }

  /**
   * Makes it anew: every cell of material 0, settled, dry and flat.
   * @param origin its lowest corner (world XY)
   * @param cell a cell's side (metres)
   * @param size how many cells it has each way
   */
  void make(glm::vec2 origin, float cell, glm::ivec2 size);

  /** @return a cell's material, by its place in the ground's list */
  uint8_t materialAt(std::size_t index) const { return m_material[index]; }

  /** @return its lowest corner (world XY) */
  glm::vec2 origin() const { return m_origin; }

  /**
   * Presses the cells under a patch once: a footstep, something set down. One
   * smaller than a cell presses its cell by the share of it that it covers.
   * @param materials the ground's materials
   * @param patch the patch
   * @param pressure its pressure on the ground (kPa)
   */
  void press(std::span<const GroundMaterial* const> materials,
             const GroundPatch& patch,
             float pressure);

  /**
   * How often a tile's cells have changed.
   * @param tile the tile (a cell over TILE)
   * @return its revision
   */
  uint32_t revision(glm::ivec2 tile) const
  {
    return m_revisions[tileIndex(tile)];
  }

  /**
   * Something pressing the ground as it goes: the cells its patch has left
   * since it last pressed are rutted and packed, each once a pass however
   * small the steps. The cells still under it are left, so it never finds its
   * own rut, and one behind in the same track finds it.
   * @param materials the ground's materials
   * @param track where it has pressed up to
   * @param patch its patch now
   * @param pressure its pressure on the ground (kPa)
   * @return the stretch it pressed; none when it hasn't left any cell
   */
  std::optional<GroundPatch>
  roll(std::span<const GroundMaterial* const> materials,
       GroundTrack& track,
       const GroundPatch& patch,
       float pressure);

  /** @return each cell's rut (metres), in the cells' order */
  std::span<const float> ruts() const { return m_rut; }

  /** Sets a cell's density: 0 loose to 1 packed. */
  void setDensity(std::size_t index, float density)
  {
    set(m_density, index, density);
  }

  /** Sets a cell's material, by its place in the ground's list. */
  void setMaterial(std::size_t index, uint8_t material)
  {
    set(m_material, index, material);
  }

  /** Sets how deep a cell is pressed in (metres). */
  void setRut(std::size_t index, float rut) { set(m_rut, index, rut); }

  /** Sets a cell's wetness: 0 dry to 1 waterlogged. */
  void setWetness(std::size_t index, float wetness)
  {
    set(m_wetness, index, wetness);
  }

  /** @return how many cells it has each way */
  glm::ivec2 size() const { return m_size; }

  /** @return a cell's state */
  GroundState stateAt(std::size_t index) const
  {
    return {.density = m_density[index],
            .rut = m_rut[index],
            .wetness = m_wetness[index]};
  }

  /** @return how many tiles it has each way */
  glm::ivec2 tiles() const { return m_tiles; }

  /**
   * What a patch finds under it, each cell by how much of it is covered.
   * @param materials the ground's materials
   * @param patch the patch
   * @param pressure its pressure on the ground (kPa)
   * @return what's there; nothing pressed or soft when it's off the grid
   */
  GroundContact under(std::span<const GroundMaterial* const> materials,
                      const GroundPatch& patch,
                      float pressure) const;

  /** @return each cell's wetness, in the cells' order */
  std::span<const float> wetnesses() const { return m_wetness; }

  /** Cells along a tile's side. */
  static constexpr int TILE = 16;

private:
  // A run over cells: a rectangle about `centre`, `half` along `along` and
  // across it.
  struct Strip
  {
    glm::vec2 centre{0.0f};
    glm::vec2 along{1.0f, 0.0f};
    glm::vec2 half{0.0f};
  };

  // Each cell whose middle is in a strip, its far end left out.
  template <typename Fn>
  void forEachIn(const Strip& strip, Fn&& fn) const;
  // Ruts and packs a cell by one pass, or by the share of it that's covered.
  void pressCell(std::span<const GroundMaterial* const> materials,
                 std::size_t index,
                 float pressure,
                 float share = 1.0f);
  template <typename T>
  void set(std::vector<T>& values, std::size_t index, T value)
  {
    if (values[index] == value)
      return;

    values[index] = value;
    const auto width = static_cast<std::size_t>(m_size.x);
    ++m_revisions[tileIndex({static_cast<int>(index % width) / TILE,
                             static_cast<int>(index / width) / TILE})];
  }
  std::size_t tileIndex(glm::ivec2 tile) const
  {
    return static_cast<std::size_t>(tile.y) *
               static_cast<std::size_t>(m_tiles.x) +
           static_cast<std::size_t>(tile.x);
  }

  float m_cell = 1.0f;
  std::vector<float> m_density;
  std::vector<uint8_t> m_material;
  glm::vec2 m_origin{0.0f};
  std::vector<uint32_t> m_revisions;
  std::vector<float> m_rut;
  glm::ivec2 m_size{0};
  glm::ivec2 m_tiles{0};
  std::vector<float> m_wetness;
};

} // namespace sfs
