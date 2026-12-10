#pragma once

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicle/motions.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

/**
 * The built-in search's heuristic (hybridAStar.cpp): the 2D part laid over the
 * ground, shared by one plan's searches, and the heading-aware part each
 * search builds for itself. Internal to the vehicle planner.
 */
namespace sfs::nav::vehicle
{

/**
 * The ground a search's heuristic is laid over, rastered once for an area: the
 * cells the rig's reference point can't be on, with something solid within
 * its inscribed half width; those in the open, with nothing solid within its
 * reach and Tunables::openClear, where the search's bins may be coarser; and
 * the cost layer's least factor in each. It depends on the area and the rig
 * alone, so the searches of one plan over one area share it (HeuristicCache).
 */
struct HeuristicGround
{
  /**
   * Rasters the ground of an area for a rig, over frame()'s cells.
   * @param rig the vehicle and its space and costs
   * @param area the area searched
   */
  void build(const Motions& rig, Rect area);

  /**
   * Lays its cells over an area, Tunables::heuristicCell across, with nothing
   * rastered: a goal region's ground, which has no heuristic laid.
   * @param rig the vehicle, for its tunables
   * @param area the area searched
   */
  void frame(const Motions& rig, Rect area);

  /** Metres across a cell. */
  float cell = 0.5f;
  /** The cost layer's least factor in each cell, row-major. */
  std::vector<float> factor;
  /** Cells down. */
  int h = 0;
  /** 1 for each cell in the open, row-major. */
  std::vector<uint8_t> open;
  /** The low corner of the first cell. */
  glm::vec2 origin{0.0f};
  /** 1 for each cell the reference point can't be on, row-major. */
  std::vector<uint8_t> solid;
  /** Cells across. */
  int w = 0;
};

/**
 * The 2D heuristic: seconds to the nearest goal round what's solid, the walls
 * pushed out by the vehicle's inscribed half width, at top speed over the cost
 * layer's least factors, so never more than the real time. Keeping room, the
 * cells near solids are priced with the room's factor too, as Nav2 Smac's
 * obstacle heuristic prices its cells with their cost; that can be more than
 * the real time down the middle of a narrow gap. With it are the metres of
 * that quickest way, which say whether a shot from far off can make it (a way
 * much longer than straight there goes round things), and the turning part.
 * Built once for an area, goals and corridor: the searches of one plan that
 * ask for the same share it (HeuristicCache).
 */
struct FlatHeuristic
{
  /**
   * Builds it over a ground for goals, within a width of a corridor.
   * @param rig the vehicle
   * @param over the ground it's laid over
   * @param goals the goals' poses; none for a goal region, which has no
   * heuristic
   * @param corridor the corridor's polyline; none for the whole ground
   * @param corridorWidth metres either side of the corridor taken in
   */
  void build(const Motions& rig,
             std::shared_ptr<const HeuristicGround> over,
             const std::vector<Pose2>& goals,
             const std::vector<glm::vec2>& corridor,
             float corridorWidth);

  /**
   * The turning part at a pose: seconds to a goal over coarse cells and 8
   * directions of travel, turning charged.
   * @param p the pose
   * @return seconds; 0 where it knows nothing
   */
  float turningAt(Pose2 p) const;

  /** The ground's factor by cell, the room's on top. */
  std::vector<float> factor;
  /** The ground it's laid over, shared. */
  std::shared_ptr<const HeuristicGround> ground;
  /** 1 for each cell in the area searched and its corridor, row-major. */
  std::vector<uint8_t> inside;
  /** The metres of each cell's quickest way to a goal; UNKNOWN where none gets.
   */
  std::vector<float> metres;
  /** True for a goal region: no heuristic. */
  bool none = false;
  /** Seconds from each cell to the nearest goal; UNKNOWN where no way gets. */
  std::vector<float> secs;

private:
  /**
   * Builds the turning part, cheaply, with the 2D part. Seconds to the goal
   * over coarser cells and 8 directions of travel, from cell to cell along the
   * direction, forward at top speed and backing at reverse speed, and turning
   * 45 degrees in a cell costing what turning that much takes at the tightest
   * radius beyond driving the arc's length flat out: theta (sqrt(R / a) - R /
   * v). It knows a rig facing away from the goal, or about to come at it from
   * the wrong side, has turning to do; the goal is reached facing its way. A
   * coarser cell is free if any cell in it is, which keeps it optimistic;
   * where it finds no way it says nothing and the plain 2D part stands.
   * @param rig the vehicle
   * @param goals the goals' poses
   */
  void buildTurning(const Motions& rig, const std::vector<Pose2>& goals);

  /**
   * Prices every free cell within the inscribed half width and the room of
   * something solid with Motions::roomAround()'s factor, on top of the
   * ground's; the rest have room enough.
   * @param rig the vehicle
   */
  void priceRoom(const Motions& rig);

  /**
   * Dijkstra over the free cells from the goals' into `secs`: each step a
   * cell's length times the lesser factor of the two cells, over `speed`.
   * `metres` gets the length of each cell's quickest way.
   * @param goals the goals' poses
   * @param speed m/s the cells are crossed at
   */
  void spread(const std::vector<Pose2>& goals, float speed);

  /** The turning part's directions of travel. */
  static constexpr int TURN_DIRS = 8;
  /** Turning part: cells down. */
  int th = 0;
  /** Turning part: the low corner of its first cell. */
  glm::vec2 torigin{0.0f};
  /** Turning part: seconds by cell * TURN_DIRS + direction. */
  std::vector<float> tsecs;
  /** Turning part: metres across a cell, a multiple of the 2D part's. */
  float turnCell = 0.5f;
  /** Turning part: cells across. */
  int tw = 0;
};

/**
 * The heuristic's parts a plan's searches have built, for its other searches
 * to share where what they're built from is the same: the goal-side proof
 * over the area just searched, a corridor dropped, the search again with
 * finer checks. Kept for one plan and one vehicle only, as its Space may
 * change between plans.
 */
struct HeuristicCache
{
  /** A 2D heuristic and what it was built from. */
  struct Flat
  {
    /** The area searched. */
    Rect area;
    /** The corridor's polyline. */
    std::vector<glm::vec2> corridor;
    /** The goals' poses. */
    std::vector<Pose2> goals;
    /** The heuristic. */
    std::shared_ptr<const FlatHeuristic> map;
    /** Metres either side of the corridor taken in. */
    float width = 0.0f;
  };

  /** A ground and the area it was rastered over. */
  struct Ground
  {
    /** The area searched. */
    Rect area;
    /** The ground. */
    std::shared_ptr<const HeuristicGround> ground;
  };

  /** The 2D heuristics built. */
  std::vector<Flat> flats;
  /** The grounds rastered. */
  std::vector<Ground> grounds;
};

/**
 * The 2D heuristic for goals over an area within a width of a corridor: the
 * plan's own from the cache if one was built from the same, else built, on
 * the plan's ground for the area if it has one, and kept there.
 * @param rig the vehicle
 * @param area the area searched
 * @param goals the goals' poses
 * @param corridor the corridor's polyline; none for the whole area
 * @param width metres either side of the corridor taken in
 * @param cache the plan's cache; null to build it afresh
 * @return the heuristic
 */
std::shared_ptr<const FlatHeuristic>
flatFor(const Motions& rig,
        Rect area,
        const std::vector<Pose2>& goals,
        const std::vector<glm::vec2>& corridor,
        float width,
        HeuristicCache* cache);

/**
 * A search's heuristic: the 2D part (FlatHeuristic, shared), read through
 * here, and the heading-aware part, its own. Before the 2D part is built, as
 * for a search's first shot from its start, it knows nothing: nothing's
 * blocked or in the open, and nowhere is in the area.
 *
 * The heading-aware part is the non-holonomic heuristic with obstacles:
 * seconds to the goal by cell, heading and gear, found from the goal back over
 * the rig's own motions as a point that turns no tighter than its radius:
 * short straights and full-lock arcs, forward, and backing if it may with a
 * cusp at each change, at the speeds it takes them, its reference point kept
 * out of what's solid on the 2D part's raster. It is hybrid A* run backwards
 * as a Dijkstra over coarse bins (dirCell x DIRS): each bin keeps the pose
 * that reached it cheapest and goes on from there. It knows what Dolgov et
 * al.'s two heuristics know apart, that a rig facing away from its goal has
 * turning to do and the way round what's solid, and what neither knows: that
 * turning round takes room, so where there's none the way is round. It stops
 * once well past the start's seconds: a bin it didn't reach is at least that
 * far.
 */
struct Heuristic
{
  /**
   * The 2D part's seconds from a point.
   * @param p the point
   * @return seconds; 0 for a goal region, UNKNOWN outside or unreached
   */
  float at(glm::vec2 p) const;

  /**
   * Whether the reference point there certainly touches, with a solid within
   * the rig's inscribed half width: a word through it needn't be checked.
   * @param p the point
   * @return true when it's blocked
   */
  bool blocked(glm::vec2 p) const;

  /**
   * Builds the heading-aware part.
   * @param rig the vehicle
   * @param goals the goals' poses
   * @param start the search's start, where it stops looking once well past
   * @param stop when it turns true the build gives up part way, leaving no
   * map; null never stops it
   */
  void buildHeading(const Motions& rig,
                    const std::vector<Pose2>& goals,
                    Pose2 start,
                    const std::atomic<bool>* stop = nullptr);

  /**
   * Whether a point is in the area searched and its corridor.
   * @param p the point
   * @return true when it's in
   */
  bool contains(glm::vec2 p) const;

  /**
   * The heading-aware part's seconds from a pose, the turning part's before
   * it's built.
   * @param p the pose
   * @param gear the gear it drives in now, 0 standing: a change costs a cusp
   * @return seconds, optimistic between direction bins
   */
  float headingAt(Pose2 p, int gear = 0) const;

  /**
   * What the heading-aware part is made from, the 2D part shared, to make it
   * on another thread.
   * @return a heuristic with the 2D part only
   */
  Heuristic headingInputs() const;

  /**
   * The 2D part's cell a point is in.
   * @param p the point
   * @return its row-major index; -1 outside, or before the 2D part is built
   */
  int64_t indexOf(glm::vec2 p) const;

  /**
   * Whether nothing solid is within Tunables::openClear of a point, where the
   * search's bins may be coarser.
   * @param p the point
   * @return true in the open
   */
  bool isOpen(glm::vec2 p) const;

  /**
   * The metres of the 2D part's quickest way from a point.
   * @param p the point
   * @return metres; 0 for a goal region, UNKNOWN outside or unreached
   */
  float metresAt(glm::vec2 p) const;

  /**
   * Whether there's no heuristic, for a goal region.
   * @return true for a goal region
   */
  bool none() const { return flat && flat->none; }

  /**
   * Takes the heading-aware part another made (headingInputs()'s copy).
   * @param from the heuristic it was made in
   */
  void takeHeading(Heuristic&& from);

  /**
   * The 2D part's turning part at a pose.
   * @param p the pose
   * @return seconds; 0 before it's built
   */
  float turningAt(Pose2 p) const { return flat ? flat->turningAt(p) : 0.0f; }

  /** The heading-aware part's directions. */
  static constexpr int DIRS = 16;
  /** Seconds a bin not reached is at least. */
  float beyond = 0.0f;
  /** Seconds a change of gear costs. */
  float cusp = 0.0f;
  /** Heading-aware part: cells down. */
  int dh = 0;
  /** Heading-aware part: metres across a cell, a multiple of the 2D part's. */
  float dirCell = 1.0f;
  /** Heading-aware part: the low corner of its first cell. */
  glm::vec2 dorigin{0.0f};
  /** Heading-aware part: seconds by (cell * DIRS + direction) * 2 + gear, 0
   * forward. */
  std::vector<float> dsecs;
  /** Heading-aware part: cells across. */
  int dw = 0;
  /** The 2D part, shared. */
  std::shared_ptr<const FlatHeuristic> flat;
  /** Whether the heading-aware part ran into the edge of the area searched. */
  bool metEdge = false;
  /**
   * Whether the heading-aware part got near the start, within two turning
   * radii: a start hemmed in tighter than its coarse motions go.
   */
  bool nearStart = false;
  /** Whether the heading-aware part reached the start facing its way. */
  bool reachedStart = false;
};

} // namespace sfs::nav::vehicle
