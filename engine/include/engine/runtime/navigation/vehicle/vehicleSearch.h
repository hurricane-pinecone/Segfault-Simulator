#pragma once

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/namedRegistry.h"
#include "engine/runtime/navigation/planningState.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/search.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/rig.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <any>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

namespace sfs::nav::vehicle
{

class ObstacleHeuristic;
class TurningGuide;
struct SearchScratch;

/**
 * A way a search found: its poses, the start first, the search cost to each,
 * the trailer's angle there, and the segments between them.
 */
struct Way
{
  /**
   * Per link, whether it's a curve the steering laid (THE shot, or one of
   * the two-tier planner's curves): continuous in curvature and steered no
   * faster than the rig's wheel as it stands, so the smoother leaves it as
   * it is. 0 for a link a search built of its motions; a link past its end
   * (a game's search may leave it empty) is one of those.
   */
  std::vector<uint8_t> curves;
  /** The search cost from the start to each pose, metres times penalties. */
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
 * What a search is given: the request's rig and its check, where to look,
 * and where from and to. The planner searches a plan's whole trip, or a
 * bounded area of it from a pose along the way to a pose further on (its
 * two-tier planner, planNow()); a search goes by these, never by the
 * request's own start and goals.
 */
struct SearchContext
{
  /**
   * The bounds the search keeps within: the plan's (the costmap's, the
   * start's and the goals' boxes, and four turning radii round them), or a
   * bounded area of them.
   */
  Rect area;
  /**
   * Metres: the search's position bins for this plan, Tunables::cell or its
   * rig's or a long trip's own (Tunables::cell's rules).
   */
  float cell = 0.5f;
  /** Where the search starts. */
  Pose2 from;
  /**
   * The poses it searches to: the request's goals, or the one a bounded
   * search rejoins the plan's route at. Empty only with the request's goal
   * test.
   */
  std::span<const Goal> goals;
  /**
   * Metres: the obstacle heuristic's cells for this plan,
   * Tunables::heuristicCell or a long trip's.
   */
  float heuristicCell = 0.5f;
  /**
   * A search's own data kept across the searches of one plan, such as the
   * downsampled one and its retry at the fine cells, for it to reuse where
   * what it's built from is the same. Null: nothing kept.
   */
  std::any* kept = nullptr;
  /**
   * The plan's obstacle heuristic, set up by the planner over its bounds
   * toward the request's goals, which the built-in search reads; null for
   * none.
   */
  ObstacleHeuristic* obstacle = nullptr;
  /**
   * The obstacle heuristic's cost at the search's own target, taken off its
   * cost everywhere when that target is a pose along the route rather than a
   * goal: what's left is still a lower bound (a differential heuristic). 0
   * for the request's goals.
   */
  float obstacleBase = 0.0f;
  /** The request's rig, its costmap and costs: THE check of every motion. */
  const RigCheck& rig;
  /**
   * The plan's scratch, which the built-in search grows into and leaves for
   * the plan's next search; null for one of its own.
   */
  SearchScratch* scratch = nullptr;
  /**
   * The most nodes the built-in search grows in a row without coming nearer a
   * goal by its heuristic before it says it's stalled(); 0 for no limit.
   */
  uint32_t stall = 0;
  /**
   * The walk as it stands at `from`: the trailer's angle, the gear it came
   * in and what's left of a way out of a touch the plan started in.
   */
  RigCheck::Walk start;
  /**
   * The costs to the goals with the way the rig faces counted, which the
   * built-in search is led by where a search without them got nowhere; null
   * for none.
   */
  const TurningGuide* turning = nullptr;
};

/**
 * A vehicle's search, keeping SearchBase's contract: it hands back its way as
 * a Way, which the smoother, speed profile and follower take on whatever
 * search found it.
 */
class VehicleSearch : public SearchBase
{
public:
  /**
   * The clear way so far, to the pose nearest a goal by its heuristic.
   * @return the way, with no goal
   */
  virtual Way bestSoFar() const = 0;

  /**
   * The way found, once run() has said Found.
   * @return the way, to its goal
   */
  virtual Way found() const = 0;

  /**
   * Whether run() stopped for coming no nearer a goal
   * (SearchContext::stall), when a bigger budget won't soon help.
   * @return true if it did
   */
  virtual bool stalled() const { return false; }
};

/** Makes a search for a plan. */
using SearchFactory =
    std::function<std::unique_ptr<VehicleSearch>(const SearchContext&)>;

/** The vehicle kind's searches by name, besides the built-in one. */
using Searches = NamedRegistry<SearchFactory>;

/**
 * A new search for a plan: the built-in hybrid A* for DEFAULT_SEARCH, else the
 * one the request's state's searches() has by its name.
 * @param q the plan, naming its search
 * @param context where the search looks
 * @return the search; null for a name none has
 */
std::unique_ptr<VehicleSearch> makeSearch(const PlanRequest& q,
                                          const SearchContext& context);

/**
 * The vehicle kind's searches a game adds by name to a scene, besides the
 * built-in "hybridAStar": a request picks one by its `search`.
 * @param state the scene's planning state
 * @return the registry
 */
Searches& searches(PlanningState& state);

} // namespace sfs::nav::vehicle
