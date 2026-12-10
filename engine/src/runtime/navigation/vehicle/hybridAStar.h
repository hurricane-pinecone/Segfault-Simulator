#pragma once

#include "engine/runtime/navigation/vehicle/vehicleSearch.h"

// The built-in vehicle search, defined in hybridAStar.cpp, as the planner
// registers it. Internal to the vehicle planner.
namespace sfs::nav::vehicle
{

/**
 * Registers the built-in search as "hybridAStar": hybrid A* over
 * continuous-curvature motions, with analytic continuous-curvature shots to
 * the goal, after Dolgov, Thrun, Montemerlo and Diebel, "Path Planning for
 * Autonomous Vehicles in Unknown Semi-structured Environments", IJRR 2010.
 * @param searches the registry to add it to
 */
void addHybridAStar(Searches& searches);

/**
 * Hands over where this thread's searches spent their time since the last
 * call, for PlanStats, and starts counting afresh.
 * @param heur milliseconds building heuristics
 * @param shot milliseconds trying shots
 * @param heading milliseconds building the heading-aware heuristic
 * @param words milliseconds laying out shots' words
 * @param near milliseconds pricing the words near a goal
 */
void takeProfTimes(double& heur,
                   double& shot,
                   double& heading,
                   double& words,
                   double& near);

} // namespace sfs::nav::vehicle
