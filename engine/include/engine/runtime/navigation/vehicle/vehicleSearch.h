#pragma once

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/namedRegistry.h"
#include "engine/runtime/navigation/planningState.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/search.h"
#include "engine/runtime/navigation/vehicle/motions.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <any>
#include <cstddef>
#include <functional>
#include <memory>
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
  /** The window the search keeps within. */
  Rect area;
  /**
   * A search's own data kept across the windows of one plan, for it to reuse
   * where what it's built from is the same: the built-in search keeps its
   * heuristic's parts there, shared with every plan over the same space and
   * cost for the same vehicle when the request has a state. Null: nothing
   * kept.
   */
  std::any* kept = nullptr;
  /** The request's vehicle, its space and costs. */
  const Motions& motions;
};

/**
 * A vehicle's window search, keeping SearchBase's contract: it hands back its
 * way as a Way of zero-curvature joints, which the smoother, speed profile and
 * follower take on whatever search found it.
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
};

/** Makes a search for a plan. */
using SearchFactory =
    std::function<std::unique_ptr<VehicleSearch>(const SearchContext&)>;

/** The vehicle kind's searches by name, besides the built-in one. */
using Searches = NamedRegistry<SearchFactory>;

/** The built-in search's heuristic's seconds where no way gets. */
constexpr float UNKNOWN = 1.0e5f;

/**
 * The window a plan's search covers round some points: their box with
 * `margin` round it.
 * @param points the points, such as a stretch's ends and the route between
 * @param margin metres round them
 * @return the window
 */
Rect windowRound(std::span<const glm::vec2> points, float margin);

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
