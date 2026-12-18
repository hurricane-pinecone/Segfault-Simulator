#pragma once

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/grid.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace sfs::nav
{

/**
 * What one thread's collision queries have cost so far, with the ground's
 * costs and the room priced alongside. A plan reads them before and after
 * for its PlanStats. The counts are deterministic for the same work, so a game
 * may use them as a work budget; the milliseconds are wall clock and for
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

  /** Queries a Space's broad phase settled without an exact one. */
  uint64_t broad = 0;
  /** Milliseconds in the cost layer's prices and rasters. */
  double costMs = 0.0;
  /** The cost layer's prices asked by CostLayer::factor(), and rasters made. */
  uint64_t costs = 0;
  /** Queries a Space answered exactly, by Jolt in a CollisionSpace. */
  uint64_t exact = 0;
  /** Milliseconds in all the collision queries. */
  double ms = 0.0;
  /** Milliseconds in pricing the room a way keeps. */
  double roomMs = 0.0;
  /** The poses priced with the room a way keeps. */
  uint64_t roomPoses = 0;
  /** The clearances Space::clearance() read for the room a way keeps. */
  uint64_t rooms = 0;
};

/**
 * This thread's running totals.
 * @return the totals, which the caller may read and reset
 */
CheckStats& checkStats();

/**
 * The room round a point, as Space::clearance() gives it: how far it is from
 * the nearest solid, and from the nearest edge of the solids' Voronoi diagram,
 * the line midway between that solid and the next one across. Dolgov et al.'s
 * Voronoi field is made of the two.
 */
struct Clearance
{
  /** Metres to the nearest solid, d_O: 0 on or in one, infinity with none. */
  float solid = std::numeric_limits<float>::infinity();
  /**
   * Metres to the nearest Voronoi edge, d_V: 0 down the middle between two
   * solids, infinity with no other solid across.
   */
  float voronoi = std::numeric_limits<float>::infinity();
};

/**
 * The clearance of two sets of solids together, from each one's: the nearer
 * set's, its Voronoi edge no further than the line midway between the two
 * sets' nearest solids: half the difference of their distances, exact on the
 * line through the point and both.
 * @param a one set's clearance at a point
 * @param b the other's at the same point
 * @return both sets'
 */
Clearance nearerOf(const Clearance& a, const Clearance& b);

/**
 * An upright box or circle on the ground: a solid's 2D outline, its height
 * band and its id. BoxSpace's solids and a collider's footprint are these.
 */
struct SolidOutline
{
  /** Metres above the ground to its underside. */
  float bottom = 0.0f;
  /** Its middle on the ground. */
  glm::vec2 centre{0.0f};
  /** Whether it is a circle, of radius `half.x`, rather than a box. */
  bool circle = false;
  /** A box's half sizes along and across its yaw; a circle's radius in x. */
  glm::vec2 half{0.5f};
  /** The solid's id, as Space::Hit names it. */
  uint64_t id = 0;
  /**
   * Which of the solid's shapes it is, as Space::Overlap::part names it: an
   * engine collider's index in its body's shapes; 0 for a solid of one shape.
   */
  uint32_t part = 0;
  /** Metres above the ground to its top. */
  float top = 2.0f;
  /** A box's heading in radians about +Z. */
  float yaw = 0.0f;
};

/**
 * What's solid, as the planner asks it: "would these boxes, placed so, touch
 * anything?" thousands of times a plan, from worker threads. An
 * implementation must be safe to query from several threads at once and must
 * not change while a plan uses it, so plans are handed an immutable snapshot.
 * The runtime's CollisionSpace answers from engine colliders in a
 * CollisionWorld3D; BoxSpace below is a plain one for tests and tools.
 */
class Space
{
public:
  /** A solid touched, as hit() and hitExcept() name it. */
  struct Hit
  {
    /** The solid's id: an engine collider's body id, a BoxSpace solid's id. */
    uint64_t id = 0;
    /**
     * A point on the ground for where it was touched: the contact point for
     * an engine collider, the solid's middle in a BoxSpace.
     */
    glm::vec2 point{0.0f};
  };

  /** A shape of a solid that prepared shapes overlap, as overlaps() lists it.
   */
  struct Overlap
  {
    bool operator==(const Overlap&) const = default;

    /**
     * Metres they overlap by on the ground plane, where their heights meet:
     * the least distance along the ground that would part their outlines,
     * depthIn(), the same in every Space.
     */
    float depth = 0.0f;
    /** The solid's id, as Hit names it. */
    uint64_t id = 0;
    /**
     * Which of the solid's shapes it is: with the id, it names one shape, such
     * as one rail of a fence whose posts and rails are one body.
     */
    uint32_t part = 0;
    /**
     * A point on the ground for where they touch: the contact point for an
     * engine collider, the solid's middle in a BoxSpace.
     */
    glm::vec2 point{0.0f};
  };

  virtual ~Space() = default;
  /**
   * Where there's anything at all, so a search never needs to go further.
   * @return the ground its solids cover
   */
  virtual Rect bounds() const = 0;
  /**
   * The room round `point` among the solids in a height band: how far it is
   * from the nearest and from the nearest edge of their Voronoi diagram. For
   * costs only, the room a way keeps by Tunables::room, never for whether
   * something fits: an implementation answers from what it has built
   * already, as closely as that gives.
   * @param prepared the band, from prepareClearance(); nullptr: none
   * @param point where from
   * @return the distances; infinite with no band, and by default, as a Space
   *   that doesn't answer has no room kept in it
   */
  virtual Clearance clearance(const void* prepared, glm::vec2 point) const;
  /**
   * Whether prepared shapes touch nothing at a pose.
   * @param prepared the shapes, from prepare()
   * @param pose where they stand
   * @return true when they touch nothing
   */
  virtual bool fits(const void* prepared, Pose2 pose) const = 0;
  /**
   * What prepared shapes touch at a pose, if anything.
   * @param prepared the shapes, from prepare()
   * @param pose where they stand
   * @return the first solid they touch; nothing when they fit
   */
  virtual std::optional<Hit> hit(const void* prepared, Pose2 pose) const = 0;
  /**
   * What prepared shapes at `pose` touch besides the solids `ignore` names:
   * a query's own exclusions, as a physics engine's overlap queries take
   * them. The planner lets off what a way is meant to end against this way,
   * and nothing else. Every Space answers it exactly: a solid touched
   * behind an ignored one is still a hit.
   * @param prepared the shapes, from prepare()
   * @param pose where they stand
   * @param ignore the ids of the solids left out
   * @return what else they touch, if anything
   */
  virtual std::optional<Hit>
  hitExcept(const void* prepared,
            Pose2 pose,
            std::span<const uint64_t> ignore) const = 0;
  /**
   * Its solids' outlines, for a capture of the world a plan saw: the route
   * dump SFS_ROUTE_DUMP makes, replayed in a BoxSpace. A Space that can list
   * its solids overrides it.
   * @return the outlines; none by default
   */
  virtual std::vector<SolidOutline> outlines() const;
  /**
   * Every shape of the solids prepared shapes overlap at a pose, besides the
   * solids `ignore` names, each once at its deepest: a physics engine's
   * all-hits overlap query. A solid of several shapes is listed shape by
   * shape, so a check can tell the rail it stands against from another rail
   * of the same fence round the corner. Which shapes overlap is answered as
   * exactly as hitExcept() answers. How deep is the ground-plane depth,
   * depthIn(), in every Space alike, so a check judging depths judges them the
   * same in a test's BoxSpace, a route dump's replay and the live colliders.
   * @param prepared the shapes, from prepare()
   * @param pose where they stand
   * @param ignore the ids of the solids left out
   * @param out the overlaps, added to: it isn't cleared first
   */
  virtual void overlaps(const void* prepared,
                        Pose2 pose,
                        std::span<const uint64_t> ignore,
                        std::vector<Overlap>& out) const = 0;
  /**
   * Shapes prepared once for many queries: `boxes` grown `grow` all round,
   * stretched `extend` more at both ends and `widen` more at both sides, so
   * that a pose stands for the stretch of motion either side of it.
   * @param boxes the boxes, in the agent's frame
   * @param grow metres added all round
   * @param extend metres more at both ends
   * @param widen metres more at both sides
   * @return the prepared shapes, for fits(), hit() and hitExcept()
   */
  virtual std::shared_ptr<const void> prepare(std::span<const Box3> boxes,
                                              float grow,
                                              float extend,
                                              float widen = 0.0f) const = 0;
  /**
   * The band clearance() reads for `boxes`, prepared once for many reads: the
   * solids within their height band by bandOf(), the ones a fit of them can
   * meet. A roof they pass under or a kerb they pass over isn't counted.
   * @param boxes the boxes
   * @return the band; nullptr by default, for no room kept
   */
  virtual std::shared_ptr<const void>
  prepareClearance(std::span<const Box3> boxes) const;
  /**
   * The solid cells of a raster: 1 where something solid comes within
   * `inflate` of the cell's middle. For the search's 2D heuristic only, so it
   * may err the other way and mark too little; it is never the only check.
   * @param origin the raster's lowest corner
   * @param cell a cell's size in metres
   * @param width cells across
   * @param height cells up
   * @param inflate metres round a cell's middle that count
   * @param out the raster, row-major, resized to fit
   */
  virtual void raster(glm::vec2 origin,
                      float cell,
                      int width,
                      int height,
                      float inflate,
                      std::vector<uint8_t>& out) const = 0;
};

/**
 * A Space of upright boxes and circles listed in code, for tests, tools and
 * small games without physics. Its checks are brute force, fine for a few
 * hundred solids; its room comes from a ClearanceField of its solids per
 * height band.
 */
class BoxSpace : public Space
{
public:
  /**
   * A space of these solids.
   * @param solids the solids, kept as given
   */
  explicit BoxSpace(std::vector<SolidOutline> solids);
  Rect bounds() const override { return m_bounds; }
  /**
   * From the band's clearance field, as close as the exact distance.
   * @param prepared the band, from prepareClearance()
   * @param point where from
   * @return the distances; infinite with no band
   */
  Clearance clearance(const void* prepared, glm::vec2 point) const override;
  bool fits(const void* prepared, Pose2 pose) const override;
  std::optional<Hit> hit(const void* prepared, Pose2 pose) const override;
  std::optional<Hit> hitExcept(const void* prepared,
                               Pose2 pose,
                               std::span<const uint64_t> ignore) const override;
  std::vector<SolidOutline> outlines() const override { return m_solids; }
  /**
   * Its solids the prepared boxes overlap, each by its depth across the two
   * outlines on the ground where their heights meet.
   * @param prepared the boxes, from prepare()
   * @param pose where they stand
   * @param ignore the ids of the solids left out
   * @param out the overlaps, added to; a part is the solid's index in
   *   solids(), so every solid listed is a shape of its own
   */
  void overlaps(const void* prepared,
                Pose2 pose,
                std::span<const uint64_t> ignore,
                std::vector<Overlap>& out) const override;
  std::shared_ptr<const void> prepare(std::span<const Box3> boxes,
                                      float grow,
                                      float extend,
                                      float widen) const override;
  /**
   * The clearance field of its solids in the boxes' band, made the first time
   * that band is asked for and kept while the space or a copy of it lives.
   * @param boxes the boxes
   * @return the band's field
   */
  std::shared_ptr<const void>
  prepareClearance(std::span<const Box3> boxes) const override;
  void raster(glm::vec2 origin,
              float cell,
              int width,
              int height,
              float inflate,
              std::vector<uint8_t>& out) const override;
  /**
   * Its solids, as it was made with them.
   * @return the solids
   */
  const std::vector<SolidOutline>& solids() const { return m_solids; }

private:
  /** Its clearance fields, one per band, made as they're asked for. */
  struct Fields;

  /** Where its solids are, at most. */
  Rect m_bounds;
  /** Its clearance fields, shared with its copies. */
  std::shared_ptr<Fields> m_fields;
  /** Each solid's frame, frameOf() its yaw, worked out once for every check. */
  std::vector<Frame2> m_frames;
  /** Its solids. */
  std::vector<SolidOutline> m_solids;
};

/** A height band over the ground, bottom to top. */
struct HeightBand
{
  /**
   * Whether a solid reaches into the band, as a box in it would meet it.
   * @param solid the solid
   * @return true when its heights overlap the band's
   */
  bool meets(const SolidOutline& solid) const
  {
    return solid.top > bottom && solid.bottom < top;
  }

  /** Metres above the ground to the band's bottom. */
  float bottom = 0.0f;
  /** Metres above the ground to the band's top. */
  float top = 0.0f;
};

/**
 * THE height band boxes reach: the lowest one's bottom to the highest one's
 * top, which is the band clearance() reads in for them.
 * @param boxes the boxes
 * @return their band; an empty one from 0 to 0 for none
 */
HeightBand bandOf(std::span<const Box3> boxes);

/**
 * How far a point is from a solid's outline at any height: THE one distance
 * to a footprint.
 * @param solid the footprint
 * @param axis its yaw's direction, math::directionOf(solid.yaw), worked out
 * once by the caller for many points
 * @param point where from
 * @return metres; 0 or less on or in it
 */
float distanceTo(const SolidOutline& solid, glm::vec2 axis, glm::vec2 point);

/**
 * How deep a vehicle's box stands in a solid on the ground plane: the least
 * distance along the ground that would part their outlines, where their
 * heights meet, by the separating axis test for a box and the box's distance
 * for a circle. THE depth Space::overlaps() reports in every Space, so a
 * check comparing depths gets the same answer from any of them. Height only
 * decides whether they meet: grazing a solid's top counts as deep as standing
 * beside it would.
 * @param box the box, in the vehicle's frame
 * @param pose where the vehicle stands
 * @param solid the solid's outline
 * @return the depth; nothing when they're apart on the ground or in height
 */
std::optional<float>
depthIn(const Box3& box, Pose2 pose, const SolidOutline& solid);

/**
 * How far a footprint reaches from its middle, at most.
 * @param solid the footprint
 * @return metres: a circle's radius, a box's half diagonal
 */
inline float reachOf(const SolidOutline& solid)
{
  return solid.circle ? solid.half.x : glm::length(solid.half);
}

/**
 * The box round footprints: every point of each is within it.
 * @param solids the footprints
 * @return the box; with none, one whose lo is above its hi
 */
Rect boundsOf(std::span<const SolidOutline> solids);

/** The nearest footprint SolidScan::nearest() found. */
struct NearestSolid
{
  /** Metres to it, as distanceTo() measures; infinite with none. */
  float distance = std::numeric_limits<float>::infinity();
  /** Its index in the scan's footprints; NONE with none. */
  std::size_t index = NONE;

  /** The index of no footprint. */
  static constexpr std::size_t NONE = ~std::size_t{0};
};

/**
 * Footprints measured from points one at a time, THE scan for the nearest
 * and for any within reach: each one's axis and reach are worked out once,
 * and one whose circle round it can't come near enough is passed over before
 * its exact distance is worked out. It reads the footprints it's given in
 * place, so they must outlive it, unmoved.
 */
class SolidScan
{
public:
  SolidScan() = default;
  /**
   * A scan of footprints.
   * @param solids the footprints, read in place
   */
  explicit SolidScan(std::span<const SolidOutline> solids);

  /**
   * Whether any footprint is within `r` of a point.
   * @param point where from
   * @param r metres
   * @return true when one is at most `r` from it
   */
  bool anyWithin(glm::vec2 point, float r) const;

  /**
   * How far a point is from one of the footprints, exactly.
   * @param index its index
   * @param point where from
   * @return metres, distanceTo()'s
   */
  inline float distance(std::size_t index, glm::vec2 point) const
  {
    return distanceTo(m_solids[index], m_axes[index], point);
  }

  /**
   * The nearest footprint to a point, of those `skip` keeps; of two as near,
   * the first.
   * @param point where from
   * @param skip a bool(std::size_t) of a footprint's index, true to leave it
   *   out
   * @return the nearest; none when every one is left out
   */
  template <typename Skip>
  NearestSolid nearest(glm::vec2 point, Skip&& skip) const
  {
    NearestSolid best;

    for (std::size_t i = 0; i < m_solids.size(); ++i)
    {
      if (skip(i))
        continue;

      const glm::vec2 d = point - m_solids[i].centre;
      const float out = best.distance + m_reaches[i];

      if (glm::dot(d, d) > out * out)
        continue;

      const float at = distance(i, point);

      if (at < best.distance)
        best = {at, i};
    }

    return best;
  }

  /**
   * The footprints it scans.
   * @return them, as given
   */
  inline std::span<const SolidOutline> solids() const { return m_solids; }

private:
  /** Each footprint's math::directionOf(yaw), in their order. */
  std::vector<glm::vec2> m_axes;
  /** Each footprint's reachOf(), in their order. */
  std::vector<float> m_reaches;
  std::span<const SolidOutline> m_solids;
};

/**
 * Each cell of a raster whose middle a footprint comes within `inflate` of,
 * handed to `f` by its row-major index. THE one way a footprint is rastered.
 * @param solid the footprint
 * @param axis its yaw's direction, math::directionOf(solid.yaw)
 * @param origin the raster's lowest corner
 * @param cell a cell's size in metres
 * @param width cells across
 * @param height cells up
 * @param inflate metres round it
 * @param f a void(std::size_t) taking each cell's index
 */
template <typename F>
void forCellsNear(const SolidOutline& solid,
                  glm::vec2 axis,
                  glm::vec2 origin,
                  float cell,
                  int width,
                  int height,
                  float inflate,
                  F&& f)
{
  const Grid2 grid{.cell = cell, .h = height, .origin = origin, .w = width};
  const float reach = reachOf(solid) + inflate;
  const CellRange cells =
      grid.rangeOf(solid.centre - reach, solid.centre + reach);

  for (int y = cells.lo.y; y <= cells.hi.y; ++y)
    for (int x = cells.lo.x; x <= cells.hi.x; ++x)
      if (distanceTo(solid, axis, grid.centreOf(x, y)) <= inflate)
        f(grid.index(x, y));
}

/**
 * The cells of a raster that footprints whose heights reach `low`..`high`
 * come within `inflate` of: 1 there, else 0. BoxSpace's, CollisionSpace's and
 * the clearance fields' rasters alike.
 * @param solids the footprints
 * @param low the lowest height that counts
 * @param high the highest height that counts
 * @param origin the raster's lowest corner
 * @param cell a cell's size in metres
 * @param width cells across
 * @param height cells up
 * @param inflate metres round a cell's middle that count
 * @param out the raster, row-major, resized to fit
 */
void rasterOf(std::span<const SolidOutline> solids,
              float low,
              float high,
              glm::vec2 origin,
              float cell,
              int width,
              int height,
              float inflate,
              std::vector<uint8_t>& out);

/**
 * A Space and a few more solids on top, such as parked agents or another
 * agent's claim while one clears out of its way: solid where either is.
 */
class SpaceWithSolids : public Space
{
public:
  /**
   * A space of `base` and `solids` together.
   * @param base the space underneath
   * @param solids the solids on top
   */
  SpaceWithSolids(std::shared_ptr<const Space> base,
                  std::vector<SolidOutline> solids);
  SpaceWithSolids(const SpaceWithSolids&) = delete;
  SpaceWithSolids& operator=(const SpaceWithSolids&) = delete;
  Rect bounds() const override;
  /**
   * Its base's and its solids' together, by nearerOf(). Its solids are read
   * exactly. Those of one id are one solid, such as an agent's body and what
   * it tows, and the Voronoi edge lies midway between the nearest two of
   * different ids.
   * @param prepared the bands, from prepareClearance()
   * @param point where from
   * @return the distances
   */
  Clearance clearance(const void* prepared, glm::vec2 point) const override;
  bool fits(const void* prepared, Pose2 pose) const override;
  std::optional<Hit> hit(const void* prepared, Pose2 pose) const override;
  std::optional<Hit> hitExcept(const void* prepared,
                               Pose2 pose,
                               std::span<const uint64_t> ignore) const override;
  /**
   * Its base's outlines and its own.
   * @return both lists, base first
   */
  std::vector<SolidOutline> outlines() const override;
  /**
   * Its own solids' overlaps, then its base's. Its own solids' parts carry
   * OWN_PART, so a solid of its own never shares an id and a part with a
   * shape of its base's, whatever ids they have.
   * @param prepared both spaces' shapes, from prepare()
   * @param pose where they stand
   * @param ignore the ids of the solids left out
   * @param out the overlaps, added to
   */
  void overlaps(const void* prepared,
                Pose2 pose,
                std::span<const uint64_t> ignore,
                std::vector<Overlap>& out) const override;
  std::shared_ptr<const void> prepare(std::span<const Box3> boxes,
                                      float grow,
                                      float extend,
                                      float widen) const override;
  std::shared_ptr<const void>
  prepareClearance(std::span<const Box3> boxes) const override;
  void raster(glm::vec2 origin,
              float cell,
              int width,
              int height,
              float inflate,
              std::vector<uint8_t>& out) const override;

  /** The bit an overlap's part carries when it's one of its own solids. */
  static constexpr uint32_t OWN_PART = 1u << 31;

private:
  std::shared_ptr<const Space> m_base;
  bool m_none = true;
  /** Its solids' scan, over m_solids' own list. */
  SolidScan m_scan;
  BoxSpace m_solids;
};

} // namespace sfs::nav
