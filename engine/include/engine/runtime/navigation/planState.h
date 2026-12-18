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
  Blocked, // no way: none on the coarse routes tried, each window round a
           // failing stretch grown once and searched through
};

/** What a plan cost to make, for diagnostics. */
struct PlanStats
{
  uint32_t nodes = 0; // poses the window searches grew
  uint32_t shots = 0; // analytic shots tried
  int windows = 0;    // window searches run, growths included
  int reroutes = 0;   // times the coarse route was planned again
  int stretches = 0;  // drivable curves laid along the route
  bool plain = false; // drivable curves alone, no window searched
  double ms = 0.0;    // wall clock (diagnostics only, never a limit), less
                      // tableMs
  // (Getting the free-space tables: read from the cache, or made once for
  // every plan after it; off `ms` and heuristicMs.)
  double tableMs = 0.0;
  // (Where the time went, diagnostics only: the windows' heuristics built,
  // analytic shots, the coarse graph's routes, the final check and profile,
  // setup, and the drivable curves laid along the route.)
  double heuristicMs = 0.0, shotMs = 0.0, graphMs = 0.0, finishMs = 0.0,
         setupMs = 0.0, curvesMs = 0.0;
  // (finishMs's parts: the smoother, the final check, the speed profile.)
  double smoothMs = 0.0, exactMs = 0.0, profileMs = 0.0;
  // (The window searches' own work: growing primitives from nodes, their
  // checks and prices among it, and reading nodes' heuristics. Sampled one
  // call in 8.)
  double growMs = 0.0, lookupMs = 0.0;
  // (Its collision queries (nav::checkStats()): answered exactly, settled by
  // the broad phase, and the milliseconds in them all.)
  uint64_t checks = 0, broadChecks = 0;
  double checkMs = 0.0;
  // (The cost layer's prices: asked, and their milliseconds.)
  double costMs = 0.0;
  uint64_t costCalls = 0;
  // (The clearances read pricing the room it keeps, and the milliseconds in
  // that pricing.)
  uint64_t roomReads = 0;
  double roomMs = 0.0;
};

} // namespace sfs::nav
