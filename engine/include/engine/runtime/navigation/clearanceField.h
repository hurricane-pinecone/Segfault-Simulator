#pragma once

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/space.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <vector>

namespace sfs::nav
{

/**
 * How far points are from a set of footprints, from a grid made once and kept
 * while its footprints stand: THE clearance field. CollisionSpace's broad
 * phase reads the one kind, and the room a way keeps, Space::clearance(),
 * reads the other, in BoxSpace and CollisionSpace alike.
 *
 * Its grid is in tiles of 64 x 64 cells a quarter metre across, each made the
 * first time a read falls in it, from the footprints within 12 m of it. A big
 * world's plans visit a few tiles, and a tile with none near is never made.
 * It's safe to read from any thread: a tile is made once, under a lock, and
 * read without one after.
 *
 * - Kind::Bound, the broad phase's: at least how far a point is from every
 *   footprint, up to 12 m: the distance field of the cells they touch, less
 *   the most a point and a surface can be off their cells' middles. A world
 *   of a few, 48 or fewer, is read exactly instead, with no grid.
 * - Kind::Room, the room's, Dolgov et al.'s Voronoi field: per cell, the
 *   footprint nearest its middle and the nearest edge of the footprints'
 *   Voronoi diagram, with the two footprints either side of that edge. A
 *   read takes one cell and measures the point's distance to those footprints
 *   exactly: d_O, and d_V to sub-cell precision near an edge, as half the
 *   difference of the distances to the two either side.
 *
 * The Voronoi edges are the integer medial axis of the free cells, after
 * Hesselink and Roerdink, 2008: two neighbouring free cells whose nearest
 * solid cells are more than 1.5 m apart have an edge between them. So
 * footprints that touch or nearly touch, such as a fence's boards, posts and
 * rails, are one obstacle where they meet, with no edge between them, while
 * the posts either side of an opening wide enough to drive through have one
 * down its middle, even where the fence closes round on itself.
 */
class ClearanceField
{
public:
  /** What a field holds. */
  enum class Kind : uint8_t
  {
    /** Lower bounds on the distance to every footprint: the broad phase's. */
    Bound,
    /** The nearest footprint and Voronoi edge: the room a way keeps. */
    Room,
  };

  /**
   * A field of footprints, its tiles made as they're read.
   * @param foot the footprints, at the heights that count already
   * @param kind what it holds
   */
  ClearanceField(std::vector<SolidOutline> foot, Kind kind);

  /**
   * At least how far a point is from every footprint, for Kind::Bound.
   * @param p the point
   * @return metres, 0 on or in one, infinity with none
   */
  float at(glm::vec2 p) const;

  /**
   * Whether every footprint is further than `r` from a point, for
   * Kind::Bound.
   * @param p the point
   * @param r metres
   * @return true if it's clear of them all
   */
  bool clear(glm::vec2 p, float r) const;

  /**
   * The room round a point, for Kind::Room: how far it is from the nearest
   * footprint, and from the nearest edge of their Voronoi diagram. The
   * footprint is the one nearest the middle of the point's cell, measured
   * exactly from the point, so it may be up to a cell's diagonal further than
   * the nearest one; the field is a distance field to that precision.
   * @param p the point
   * @return the distances: off the tiles a lower bound; 12 m with none within
   *   that; the edge's infinite with no edge near
   */
  Clearance room(glm::vec2 p) const;

private:
  // One footprint of a world of a few, read by Kind::Bound with no grid, with
  // its yaw's axis and its reach.
  struct Few
  {
    glm::vec2 axis{1.0f, 0.0f};
    float reach = 0.0f;
    SolidOutline solid;
  };

  // A Kind::Room cell: the footprint nearest its middle, and its nearest
  // Voronoi edge's two footprints and how far that edge is from its middle.
  // Where there's no edge, the two are NONE and the distance is infinite.
  struct Site
  {
    uint32_t a = NONE;
    uint32_t b = NONE;
    float edge = std::numeric_limits<float>::infinity();
    uint32_t nearest = NONE;
  };

  // A tile's cells, from the footprints near it over it and REACH round it.
  void make(int tx, int ty) const;
  void makeBound(std::size_t t, int pad, int n, glm::vec2 lo) const;
  void makeRoom(std::size_t t, int pad, int n, glm::vec2 lo) const;
  // The index of the tile holding the cell at column cx and row cy, made if
  // it isn't yet.
  std::size_t tileAt(int cx, int cy) const;
  // How far `p` is from footprint `k`, exactly.
  float to(uint32_t k, glm::vec2 p) const;

  static constexpr float CELL = 0.25f;
  static constexpr std::size_t FEW = 48;
  // Metres apart two solid cells must be for a Voronoi edge between them.
  static constexpr float JOIN = 1.5f;
  static constexpr uint32_t NONE = ~0u;
  // Metres a field tells clearance up to: no probe reaches further.
  static constexpr float REACH = 12.0f;
  // A point in a cell and a surface in a marked cell are each within half a
  // diagonal of their cells' middles.
  static constexpr float SLACK = 1.415f * CELL;
  // Cells along a tile's side.
  static constexpr int TILE = 64;

  Rect m_all{glm::vec2(1.0f), glm::vec2(-1.0f)};
  std::vector<glm::vec2> m_axes;
  mutable std::vector<std::vector<float>> m_bounds;
  std::vector<Few> m_few;
  std::vector<SolidOutline> m_foot;
  Kind m_kind;
  std::unique_ptr<std::atomic<bool>[]> m_made;
  mutable std::mutex m_making;
  std::vector<std::vector<uint32_t>> m_near;
  glm::vec2 m_origin{0.0f};
  mutable std::vector<std::vector<Site>> m_sites;
  int m_th = 0;
  int m_tw = 0;
};

} // namespace sfs::nav
