#pragma once

#include "engine/runtime/navigation/space.h"

#include <cstdint>
#include <vector>

namespace sfs::nav
{

/**
 * THE interface a path search meets, for every agent kind (each kind derives
 * its own from it, adding how it hands back its way: vehicle::VehicleSearch).
 * Searches are added by name to the kind's own registry in the scene's
 * PlanningState and picked by the request (the kind's parameters name it;
 * the vehicle kind's built-in "hybridAStar"). The stages round it stay the same
 * for every search: the steering (continuous-curvature words), the smoother,
 * the speed profile, the follower. Its contract:
 *
 * - It plans what the kind's request asks over the request's Space and
 *   CostLayer, through the kind's one check of a motion, and hands back the
 *   kind's own types.
 * - Budgets are NODES (whatever its unit of work is), never the clock: run(n)
 *   with the same inputs does the same work and gives the same answer on any
 *   machine at any load. run() again with a bigger budget continues where it
 *   stopped (the same answer as one run with the bigger budget).
 * - Budget: out of budget, bestSoFar() is a clear way from the start (to
 *   drive meanwhile), possibly empty.
 * - Exhausted means every reachable state within its area (a window round
 *   the stretch it repairs) was tried and none gets there; leftArea() says
 *   whether the area's edge hemmed it in. The planner grows a window that's
 *   exhausted once, then routes round it. A search that gives up otherwise
 *   (sampling, RRT and the like) answers Unknown, never Exhausted.
 */
class SearchBase
{
public:
  enum class Status
  {
    Found,
    Budget,    // out of budget: run again with more
    Exhausted, // proven: none (within its area)
    Unknown,   // gave up without proof (a search that can't prove)
  };

  virtual ~SearchBase() = default;
  /** Exhausted: what hems it in (for the debug marker). */
  virtual std::vector<Space::Hit> blockers() const { return {}; }
  virtual uint32_t grown() const = 0;
  /** Whether its area's edge, not only what's solid, hemmed it in. */
  virtual bool leftArea() const = 0;
  /** Grow up to `budget` nodes in all (counting earlier runs). */
  virtual Status run(uint32_t budget) = 0;
  virtual uint32_t shots() const { return 0; }
};

} // namespace sfs::nav
