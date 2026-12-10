#pragma once

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/search.h"
#include "engine/runtime/navigation/vehicle/motions.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <any>
#include <cstddef>
#include <span>
#include <vector>

namespace sfs::nav::vehicle
{

/**
 * A way a search found: its poses, the start first, the cost in seconds to
 * each, the trailer's angle there, and the segments between them. Every joint
 * is at zero curvature, as a search's motions start and end straight, so the
 * smoother may shortcut between any two.
 */
struct Way
{
  /** Seconds from the start to each pose. */
  std::vector<float> g;
  /** Which of the request's goals it reaches; -1 for none. */
  int goal = -1;
  /** The trailer's angle on its hitch at each pose. */
  std::vector<float> hitch;
  /**
   * The segments from each pose to the next: links[k] from poses[k] to
   * poses[k + 1].
   */
  std::vector<std::vector<Segment>> links;
  /** The poses, the start first. */
  std::vector<Pose2> poses;
};

/**
 * What a search is given: the request's vehicle as Motions, and where to look.
 */
struct SearchContext
{
  /** The area the search keeps within. */
  Rect area;
  /** A polyline the search also keeps within the request's corridorWidth of. */
  std::vector<glm::vec2> corridor;
  /**
   * A search's own data kept across the searches of one plan, such as its
   * widened areas, the goal-side proof and a search again with finer checks,
   * for it to reuse where what it's built from is the same: the built-in
   * search keeps its heuristic's parts there. Never across plans, as a Space
   * may change between them. Null: nothing kept.
   */
  std::any* kept = nullptr;
  /** The request's vehicle, its space and costs. */
  const Motions& motions;
  /**
   * Poses the search shoots at from its start before it grows anything, a
   * pose grown from the start at each a shot gets to. The goal-side proof,
   * a search run back from a goal, gives a ring of poses round that goal and
   * the poses the search from the start reached near it, so that a way the
   * search from the start would end with a shot from there is retraced: a
   * stand entered only by a curve none of the search's motions follow is
   * still got out of.
   */
  std::vector<Pose2> rootShots;
  /**
   * Poses in the middle of the tight gaps on the way, the narrows
   * CoarseGraph::route() names, facing along them: a search may aim shots at
   * them to thread a gap exactly. A hint only, which a search may ignore.
   */
  std::vector<Pose2> vias;
};

/**
 * A vehicle's path search, keeping SearchBase's contract: it hands back its way
 * as a Way of zero-curvature joints, which the smoother, speed profile and
 * follower take on whatever search found it.
 */
class ISearch : public SearchBase
{
public:
  /**
   * The clear way so far, to the pose nearest a goal by its heuristic.
   * @return the way, with no goal
   */
  virtual Way bestSoFar() const = 0;

  /**
   * How it got to its way, for diagnostics.
   * @param stats where the ways found, first and best, are written
   */
  virtual void describe([[maybe_unused]] PlanStats& stats) const {}

  /**
   * The way found, once run() has said Found.
   * @return the way, to its goal
   */
  virtual Way found() const = 0;

  /**
   * Poses this search has reached near a point, nearest first, clear of
   * anything it touched where it started. The goal-side proof shoots at those
   * round a goal, so a way this search would end with a shot from one of them
   * is retraced from the goal's side. A search that keeps no poses hands back
   * none.
   * @param at the point
   * @param radius metres from the point a pose may be
   * @param most the most poses handed back
   * @return the poses
   */
  virtual std::vector<Pose2>
  reachedNear([[maybe_unused]] glm::vec2 at,
              [[maybe_unused]] float radius,
              [[maybe_unused]] std::size_t most) const
  {
    return {};
  }
};

/** The vehicle kind's searches by name. */
using Searches = SearchRegistry<SearchContext, ISearch>;

/** The built-in search's heuristic's seconds where no way gets. */
constexpr float UNKNOWN = 1.0e5f;

/**
 * The built-in search's heuristic's parts at a pose, as heuristicAt() gives
 * them, each in seconds to the request's nearest goal.
 */
struct HeuristicParts
{
  /**
   * The heading-aware map, hybrid A* run back from the goals over coarse bins:
   * better informed, and it can overstate.
   */
  float heading = 0.0f;
  /**
   * Cells x 8 directions, turning charged: better informed, and it can
   * overstate.
   */
  float turning = 0.0f;
  /**
   * The 2D map round the solids at top speed over the cheapest ground: a lower
   * bound of the time any way takes; UNKNOWN where no way gets.
   */
  float twoD = 0.0f;
};

/**
 * The built-in search's heuristic at some poses, for a request, for tests and
 * diagnostics. Its parts are built over the area its first search covers,
 * searchArea() with the request's margin and corridor and no coarse graph's
 * way laid, as a plan of the request builds them.
 * @param request the plan
 * @param poses the poses
 * @return the parts at each pose
 */
std::vector<HeuristicParts> heuristicAt(const PlanRequest& request,
                                        std::span<const Pose2> poses);

/**
 * The area a plan searches: the box round its start and goals with `margin`
 * round it, grown to hold the request's own corridor and the coarse graph's
 * way with `corridorWidth` either side of them. A way that keeps within the
 * box's margin less that width leaves the box as it is, so only a way that
 * strays far from the start and goals, round to a gate far off, changes it.
 * @param request the plan: its start, goals, corridor and corridorWidth
 * @param route the coarse graph's way for it, CoarseGraph::route()'s; empty
 * for none
 * @param margin metres round the start and goals: the request's margin for
 * the first search, more once widened
 * @return the area, not yet cut to the world's bounds
 */
Rect searchArea(const PlanRequest& request,
                std::span<const glm::vec2> route,
                float margin);

/**
 * The widest area a plan searches: the space's bounds and 30 m round them and
 * the trip's start and goals: everything there is. A search widened to it
 * that can't get there proves there's no way.
 * @param request the plan: its space, start and goals
 * @return the area
 */
Rect searchBounds(const PlanRequest& request);

/**
 * The vehicle kind's searches, "hybridAStar" built in.
 * @return the registry
 */
Searches& searches();

} // namespace sfs::nav::vehicle
