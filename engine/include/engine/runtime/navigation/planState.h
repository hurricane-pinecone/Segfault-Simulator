#pragma once

#include <cstdint>

namespace sfs::nav
{

/** Where a plan is (every agent kind's). */
enum class PlanState
{
  Pending, // not in yet (on the planning scheduler)
  Partial, // out of budget: `path` is the clear way so far; asked again, it
           // plans with a bigger budget
  Found,
  Blocked, // no way: the start or a goal can't be stood at, the 2D
           // relaxation finds none, or the search is exhausted
};

/** What a plan cost to make, for diagnostics. */
struct PlanStats
{
  /** Nodes the search grew. */
  uint32_t nodes = 0;
  /** Analytic shots tried. */
  uint32_t shots = 0;
  /** Whether the shot from the start reached the goal, with no search. */
  bool plain = false;
  /**
   * Bounded searches the two-tier planner ran along its route, each area
   * searched again when grown counted again.
   */
  uint32_t areas = 0;
  /** Whether the plan fell back to one search over the whole trip. */
  bool wholeTrip = false;
  /** Poses the turning guides settled; 0 where none was made. */
  uint32_t guidePoses = 0;
  /** Cells the obstacle heuristic settled. */
  uint32_t heuristicCells = 0;
  /** Metres of the way driven along lanes; 0 off them. */
  float laneMetres = 0.0f;
  /**
   * Whether the lanes were the quicker way but a window onto, between or off
   * them wasn't found, so the way goes off them.
   */
  bool lanesFailed = false;
  /** Checks the broad phase settled, and exact tests run (checkStats()). */
  uint64_t broadChecks = 0, checks = 0;
  /** The cost layer's prices asked. */
  uint64_t costCalls = 0;
  /**
   * Wall clock milliseconds, diagnostics only, never a limit: the whole plan
   * less tableMs, then its parts. tableMs is getting the distance table
   * (read from the cache, or made once for every plan after it).
   */
  double ms = 0.0, tableMs = 0.0;
  /**
   * The plan's set-up, the obstacle heuristic, the search's growing and its
   * shots, and laying the coarse route and its corners.
   */
  double setupMs = 0.0, heuristicMs = 0.0, growMs = 0.0, shotMs = 0.0,
         routeMs = 0.0;
  /** After the search: the smoother, the final check and the speed profile. */
  double smoothMs = 0.0, exactMs = 0.0, profileMs = 0.0;
  /** Milliseconds in the collision checks and in the cost layer's prices. */
  double checkMs = 0.0, costMs = 0.0;
};

} // namespace sfs::nav
