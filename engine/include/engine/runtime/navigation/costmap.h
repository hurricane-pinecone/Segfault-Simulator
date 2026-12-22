#pragma once

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/ground.h"
#include "engine/runtime/navigation/shape.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <utility>
#include <vector>

// The costmap navigation plans over, built by navigation itself from the
// scene's collider shapes (nav::Shape), never from a physics engine: a
// distance field over the ground in tiles, kept current incrementally, the
// shapes it was built from indexed by tile, and an overlay of standing agents
// a plan adds on top. Every plan reads one immutable snapshot of it. It is
// Nav2's costmap_2d with its static and inflation layers, the inflation read
// per disc of a rig's cover instead of baked per robot.
namespace sfs::nav
{

/**
 * What one thread's collision checks have cost so far, with the ground's
 * costs priced alongside. A plan reads them before and after for its
 * PlanStats. The counts are deterministic for the same work, so a game may
 * use them as a work budget; the milliseconds are wall clock and for
 * diagnostics only.
 */
struct CheckStats
{
  /**
   * What's been counted since an earlier reading of the same thread's.
   * @param before the earlier reading
   * @return each count and time less the earlier's
   */
  CheckStats since(const CheckStats& before) const;

  /** Checks the broad phase settled without an exact test. */
  uint64_t broad = 0;
  /** Milliseconds in the cost layer's prices and rasters. */
  double costMs = 0.0;
  /** The cost layer's prices asked by CostLayer::factor(), and rasters made. */
  uint64_t costs = 0;
  /** Exact tests run: a rig's box against a shape. */
  uint64_t exact = 0;
  /** Milliseconds in all the collision checks. */
  double ms = 0.0;
};

/**
 * This thread's running totals.
 * @return the totals, which the caller may read and reset
 */
CheckStats& checkStats();

/** A solid touched, as a check names it. */
struct Hit
{
  bool operator==(const Hit&) const = default;

  /** The entity the shape belongs to (Shape::entity). */
  uint64_t id = 0;
  /** Which of its entity's shapes it is (Shape::part). */
  uint32_t part = 0;
  /** A point on the ground for where it was touched. */
  glm::vec2 point{0.0f};
};

/** A shape a rig's boxes overlap, as a check lists it. */
struct Overlap
{
  bool operator==(const Overlap&) const = default;

  /**
   * Metres they overlap by: the least distance that would part them, by the
   * exact test of their kinds (overlapDepth()), the deepest of the rig's
   * boxes.
   */
  float depth = 0.0f;
  /** The entity the shape belongs to. */
  uint64_t id = 0;
  /**
   * Which of its entity's shapes it is: with the id, it names one shape, such
   * as one rail of a fence whose posts and rails are one entity.
   */
  uint32_t part = 0;
  /** A point on the ground for where they touch. */
  glm::vec2 point{0.0f};
};

/** A height band over the ground, bottom to top. */
struct HeightBand
{
  /**
   * Whether a shape reaches into the band, as a box in it would meet it.
   * @param shape the shape
   * @return true when its heights overlap the band's
   */
  inline bool meets(const Shape& shape) const
  {
    return shape.top > bottom && shape.bottom < top;
  }

  /** Metres above the ground to the band's bottom. */
  float bottom = 0.0f;
  /** Metres above the ground to the band's top. */
  float top = 0.0f;
};

/**
 * THE height band boxes reach: the lowest one's bottom to the highest one's
 * top.
 * @param boxes the boxes
 * @return their band; an empty one from 0 to 0 for none
 */
HeightBand bandOf(std::span<const Box3> boxes);

/**
 * How a costmap is laid out. The defaults suit vehicles: 0.1 m cells in
 * tiles of 12.8 m, distances stored to 6.375 m.
 */
struct CostmapSettings
{
  bool operator==(const CostmapSettings&) const = default;

  /** Metres across a cell. */
  float cell = 0.1f;
  /**
   * Metres above the ground at which a shape's underside makes it overhead,
   * such as a roof or a beam: it goes in the overhead layer, which only a rig
   * taller than its underside meets, and never inflates the ground's cost.
   */
  float overheadAbove = 2.0f;
  /** Cells along a tile's side. */
  int tileCells = 128;
};

/**
 * Metres a stored distance steps by: a cell's distance is kept in a byte, in
 * these steps, rounded down.
 */
inline constexpr float DISTANCE_STEP = 0.025f;

/** Metres a stored distance saturates at: 255 steps. */
inline constexpr float DISTANCE_MOST = 255.0f * DISTANCE_STEP;

/**
 * The standing agents a plan adds on top of a costmap: Nav2's obstacle layer,
 * fed by the fleet instead of sensors. A short list of shapes checked by the
 * same broad and narrow phase as the costmap's, with a bucket grid once it's
 * long. Immutable once made.
 */
class Overlay
{
public:
  Overlay() = default;
  /**
   * An overlay of shapes.
   * @param shapes the shapes, kept as given
   */
  explicit Overlay(std::vector<Shape> shapes);

  /**
   * How far a point is from the nearest of its shapes' footprints, exactly,
   * up to `most`.
   * @param point where from
   * @param most metres past which the answer is only "at least this"
   * @return metres, 0 on or in one; `most` when none is nearer
   */
  float distance(glm::vec2 point, float most) const;

  /**
   * Whether it has no shapes.
   * @return true for none
   */
  inline bool empty() const { return m_shapes.empty(); }

  /**
   * Each of its shapes whose footprint bounds meet an area, in their order,
   * once. `f` must not ask an overlay's forShapesIn() again on the same
   * thread.
   * @param area the area
   * @param f a void(uint32_t index, const Shape&)
   */
  template <typename F>
  void forShapesIn(const Rect& area, F&& f) const;

  /**
   * Its shapes.
   * @return them, as given
   */
  inline std::span<const Shape> shapes() const { return m_shapes; }

private:
  /** Metres across a bucket. */
  static constexpr float BUCKET = 4.0f;
  /** How many shapes it takes before buckets are made. */
  static constexpr std::size_t BUCKETS_FROM = 32;

  /** Each bucket's shapes' indices, CSR: bucket b's from m_starts[b]. */
  std::vector<uint32_t> m_bucketShapes;
  /** The buckets' grid's lowest corner; none until BUCKETS_FROM shapes. */
  glm::vec2 m_bucketsAt{0.0f};
  /** Buckets up. */
  int m_bucketsH = 0;
  /** Buckets across; 0 for none. */
  int m_bucketsW = 0;
  /** Each shape's footprint's bounds, in their order. */
  std::vector<Rect> m_reach;
  std::vector<Shape> m_shapes;
  /** Where each bucket's list starts in m_bucketShapes, and one past. */
  std::vector<uint32_t> m_starts;
};

/** The ground under a costmap and the shapes it holds. */
class CostmapSnapshot;

/**
 * One entity's shapes as they change, for Costmap::update(): every shape it
 * had is replaced by these.
 */
struct ObstacleChange
{
  /** The entity. */
  uint64_t entity = 0;
  /** Its shapes now; empty when it's gone or isn't solid any more. */
  std::vector<Shape> shapes;
};

/**
 * Builds costmap snapshots: from scratch, for tests and tools, or from the
 * last one and what changed, as NavigationSystem keeps the scene's current on
 * a worker. A snapshot shares every tile the change didn't touch with the one
 * it came from.
 */
class Costmap
{
public:
  /**
   * A costmap of shapes, built whole.
   * @param shapes the shapes
   * @param ground the ground under them; null for level ground at 0
   * @param settings its layout
   * @return the snapshot
   */
  static std::shared_ptr<const CostmapSnapshot>
  build(std::vector<Shape> shapes,
        std::shared_ptr<const Ground> ground = nullptr,
        const CostmapSettings& settings = {});

  /**
   * The costmap after some entities' shapes changed: only the tiles the
   * union of their old and new footprints, grown by DISTANCE_MOST, touch are
   * built again; every other tile is shared. Deterministic: the same changes
   * in any order give the same snapshot.
   * @param previous the costmap before; null for an empty one
   * @param changes each changed entity's shapes now
   * @param ground the ground under them, which may be new; null for level
   *   ground at 0
   * @return the snapshot, its revision one past the previous one's
   */
  static std::shared_ptr<const CostmapSnapshot>
  update(const std::shared_ptr<const CostmapSnapshot>& previous,
         std::span<const ObstacleChange> changes,
         std::shared_ptr<const Ground> ground);
};

/**
 * The costmap at one revision: immutable, read from any thread. Its ground
 * layer holds, per 0.1 m cell, the distance from the cell to the nearest
 * shape whose underside is below CostmapSettings::overheadAbove; its overhead
 * layer the same for the shapes above that, with the lowest underside near
 * each cell. Only tiles within DISTANCE_MOST of a shape exist; every other
 * cell reads as DISTANCE_MOST. A stored distance d bounds the true distance
 * from any point in the cell to any shape at d - slack().
 */
class CostmapSnapshot
{
public:
  /**
   * Where its shapes are: every footprint is within it.
   * @return the box; with no shapes, one whose lo is above its hi
   */
  inline const Rect& bounds() const { return m_bounds; }

  /**
   * Whether anything changed in an area since an earlier revision: a plan's
   * way laid over that revision needs checking again only where it did.
   * @param revision the earlier revision
   * @param area the area
   * @return true when a change since then met it, or when the revision is
   *   too old to tell
   */
  bool changedSince(uint64_t revision, const Rect& area) const;

  /**
   * A lower bound on how far a point is from every ground-layer shape's
   * footprint: the stored distance less slack().
   * @param point where from
   * @return metres, below 0 at or near a shape
   */
  inline float clearance(glm::vec2 point) const
  {
    return distance(point) - m_slack;
  }

  /**
   * The stored ground-layer distance of the cell a point is in, for costs:
   * inflation reads it as it is.
   * @param point where
   * @return metres, DISTANCE_MOST far from every shape
   */
  inline float distance(glm::vec2 point) const;

  /**
   * Each of its shapes whose footprint bounds meet an area, in index order,
   * once: the shapes an exact check near there tests. `f` must not ask this
   * snapshot's forShapesIn() again on the same thread.
   * @param area the area
   * @param f a void(uint32_t index, const Shape&)
   */
  template <typename F>
  void forShapesIn(const Rect& area, F&& f) const;

  /**
   * The ground its shapes stand on and a rig's boxes are stood on.
   * @return the ground; null for level ground at 0
   */
  inline const Ground* ground() const { return m_ground.get(); }

  /**
   * A lower bound on how far a point is from every overhead shape whose
   * underside is below `top`: those a rig that tall meets.
   * @param point where from
   * @param top metres above the ground to the rig's top
   * @return metres, below 0 at or near one; DISTANCE_MOST - slack() with none
   *   near
   */
  inline float overheadClearance(glm::vec2 point, float top) const;

  /**
   * Its revision: one past the snapshot it was made from, 1 for a first.
   * @return the revision
   */
  inline uint64_t revision() const { return m_revision; }

  /**
   * Its layout.
   * @return the settings it was built with
   */
  inline const CostmapSettings& settings() const { return m_settings; }

  /**
   * One of its shapes.
   * @param index its index, below shapeCount()
   * @return the shape
   */
  inline const Shape& shape(uint32_t index) const;

  /**
   * How many shapes it holds.
   * @return the count
   */
  inline uint32_t shapeCount() const { return m_shapeCount; }

  /**
   * Its shapes whose footprints meet an area, copied out, ordered by entity
   * and part: what a game reads of what's solid near somewhere.
   * @param area the area
   * @param out the shapes, added to
   */
  void shapesIn(const Rect& area, std::vector<Shape>& out) const;

  /**
   * Whether it holds the very tile another snapshot holds where a point is,
   * shared rather than built again: what an update kept, for tests and tools.
   * @param other the other snapshot
   * @param point where
   * @return true when both have a tile there and it's the same one
   */
  bool sharesTile(const CostmapSnapshot& other, glm::vec2 point) const;

  /**
   * Metres a stored distance may be over the true one: half a cell's
   * diagonal for the shapes' rastering and half for the point's place in its
   * cell.
   * @return metres
   */
  inline float slack() const { return m_slack; }

private:
  friend class Costmap;

  /** One tile's cells: its ground layer, and its overhead layer if any. */
  struct Tile;
  /** A chunk of shapes, shared between snapshots until one changes. */
  struct ShapeChunk;

  /**
   * The tile a point is in and the point's cell in it.
   * @param point where
   * @param cell given the cell's index in the tile, row by row
   * @return the tile; null where nothing is near or off the grid
   */
  inline const Tile* tileAt(glm::vec2 point, int& cell) const;

  /** Its shapes' bounds. */
  Rect m_bounds;
  /** The changes of the last few revisions: each one's revision and area. */
  std::vector<std::pair<uint64_t, Rect>> m_changes;
  /** The oldest revision whose changes m_changes still holds all of. */
  uint64_t m_changesFrom = 0;
  std::shared_ptr<const Ground> m_ground;
  uint64_t m_revision = 0;
  CostmapSettings m_settings;
  /** Its shapes, in chunks of ShapeChunk::SIZE, sorted by entity and part. */
  std::vector<std::shared_ptr<const ShapeChunk>> m_shapeChunks;
  uint32_t m_shapeCount = 0;
  float m_slack = 0.0f;
  /** Where each tile's list starts in m_tileShapes, and one past. */
  std::vector<uint32_t> m_starts;
  /** The tile coordinates of the grid's lowest tile. */
  glm::ivec2 m_tileFirst{0};
  /** Each tile's shapes, CSR over the tile index: tile t's from m_starts[t]. */
  std::vector<uint32_t> m_tileShapes;
  /** Metres along a tile's side. */
  float m_tileSize = 12.8f;
  /** Each tile in the grid, row by row; null where nothing is near. */
  std::vector<std::shared_ptr<const Tile>> m_tiles;
  /** Tiles up the grid. */
  int m_tilesH = 0;
  /** Tiles across the grid. */
  int m_tilesW = 0;
};

} // namespace sfs::nav

#include "engine/runtime/navigation/costmap.inl" // IWYU pragma: keep
