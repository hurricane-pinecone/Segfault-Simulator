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
 * Its grid is in tiles of Options::tile cells square, Options::cell across
 * (by default 64 cells a quarter metre across), each made the first time a
 * read falls in it, from the footprints within Options::reach of it. A big
 * world's plans visit a few tiles, and a tile with none near is never made.
 * It's safe to read from any thread: a tile is made once, under a lock, and
 * read without one after.
 *
 * - Kind::Bound, the broad phase's: at least how far a point is from every
 *   footprint, up to Options::reach: the distance field of the cells they
 *   touch, less the most a point and a surface can be off their cells'
 *   middles. A world of a few, Options::few or fewer, is read exactly
 *   instead, with no grid.
 * - Kind::Room, the room's, Dolgov et al.'s Voronoi field: per cell, the
 *   footprint nearest its middle and the nearest edge of the footprints'
 *   Voronoi diagram, with the two footprints either side of that edge. A
 *   read takes one cell and measures the point's distance to those footprints
 *   exactly: d_O, and d_V to sub-cell precision near an edge, as half the
 *   difference of the distances to the two either side.
 *
 * The Voronoi edges are the integer medial axis of the free cells, after
 * Hesselink and Roerdink, 2008: two neighbouring free cells whose nearest
 * solid cells are more than Options::join apart have an edge between them. So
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

  /** How a field is laid out. */
  struct Options
  {
    bool operator==(const Options&) const = default;

    /** Metres across a cell. */
    float cell = 0.25f;
    /**
     * Kind::Bound: a world of this many footprints or fewer is read exactly,
     * with no grid.
     */
    std::size_t few = 48;
    /** Metres apart two solid cells must be for a Voronoi edge between them. */
    float join = 1.5f;
    /**
     * Metres a field tells clearance up to: it must be at least the furthest
     * any probe read from it reaches.
     */
    float reach = 12.0f;
    /** Cells along a tile's side. */
    int tile = 64;
  };

  /**
   * A field of footprints laid out by the default Options, its tiles made as
   * they're read.
   * @param foot the footprints, at the heights that count already
   * @param kind what it holds
   */
  ClearanceField(std::vector<SolidOutline> foot, Kind kind);

  /**
   * A field of footprints, its tiles made as they're read.
   * @param foot the footprints, at the heights that count already
   * @param kind what it holds
   * @param options how it's laid out
   */
  ClearanceField(std::vector<SolidOutline> foot,
                 Kind kind,
                 const Options& options);
  ClearanceField(const ClearanceField&) = delete;
  ClearanceField& operator=(const ClearanceField&) = delete;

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
   * footprint is the nearest of those nearest the middles of the four cells
   * round the point, measured exactly from the point: the nearest one but
   * where a third's region reaches between those middles.
   * @param p the point
   * @return the distances: off the tiles a lower bound; 12 m with none within
   *   that; the edge's infinite with no edge near
   */
  Clearance room(glm::vec2 p) const;

private:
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

  static constexpr uint32_t NONE = ~0u;

  Rect m_all{glm::vec2(1.0f), glm::vec2(-1.0f)};
  mutable std::vector<std::vector<float>> m_bounds;
  // Whether it's a world of a few, read exactly with no grid.
  bool m_few = false;
  std::vector<SolidOutline> m_foot;
  Kind m_kind;
  std::unique_ptr<std::atomic<bool>[]> m_made;
  mutable std::mutex m_making;
  std::vector<std::vector<uint32_t>> m_near;
  Options m_options;
  glm::vec2 m_origin{0.0f};
  // m_foot's scan.
  SolidScan m_scan;
  mutable std::vector<std::vector<Site>> m_sites;
  // A point in a cell and a surface in a marked cell are each within half a
  // diagonal of their cells' middles.
  float m_slack = 0.0f;
  int m_th = 0;
  int m_tw = 0;
};

} // namespace sfs::nav
