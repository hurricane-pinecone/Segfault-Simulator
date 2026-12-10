#pragma once

#include "engine/runtime/navigation/vehicle/planner.h"

#include <nlohmann/json.hpp>

#include <optional>

namespace sfs::nav::vehicle
{

/** Files a run writes at most. */
inline constexpr int ROUTE_DUMP_MOST = 500;

/**
 * The route dump, a debug feature. With SFS_ROUTE_DUMP set to a folder, read
 * once through debugFeatures::environment() in development builds and the
 * editor only, every plan planNow() makes is written there as one JSON file,
 * route-<n>.json, the first ROUTE_DUMP_MOST of a run: its whole request and
 * the world it saw, and what it found, as routeJson() writes them. A dump
 * that fails is warned of and never reaches the plan. routeRequest() makes the
 * request again from one, to plan it again in a test or a tool; the
 * navigation tests replay every dump in SFS_ROUTE_REPLAY. A folder that can't
 * be written is warned of once, and nothing more is dumped that run. Nothing
 * otherwise, one load once the setting's read.
 * @param request what was asked
 * @param result what was found
 */
void dumpRoute(const PlanRequest& request, const PlanResult& result);

/**
 * A plan's dump as JSON: "request", the vehicle, tunables, start, goals and
 * the rest; "world", the solids' outlines and the captured cost layer; and,
 * given a result, "result": its state, seconds, the goal reached, the poses
 * grown and why.
 *
 * The world is captured as its solids' outlines, Space::outlines()'s, replayed
 * in a BoxSpace: exact for upright boxes and round colliders on flat ground,
 * as near as their footprints for the rest. A cost layer is captured over the
 * area the plan's first search covers before any coarse graph's way is laid,
 * searchArea() with the request's margin and corridor, at the heuristic's
 * cells: its factor at each cell's middle facing heading 0, which a pose
 * anywhere in the cell is priced by on replay whatever its heading, its
 * raster() over the same cells, and its floor(), which the replay caps at 1.
 * Outside those cells the replay prices ordinary ground, so a plan that
 * strayed past them, along a coarse graph's way or once widened, is replayed
 * as near as that. A cost that depends on the heading, or that changes within
 * a cell, is replayed as near as that too. A goal region, a coarse graph, a
 * cancel flag and the cost layer's noWait() aren't captured.
 * @param request what was asked
 * @param result what was found, or null
 * @return the dump
 */
nlohmann::json routeJson(const PlanRequest& request,
                         const PlanResult* result = nullptr);

/**
 * A plan request made again from a dump's JSON, as routeJson() wrote it: its
 * world a BoxSpace of the outlines, its cost layer the captured one. A dump
 * that can't be read, whose cost layer's grid isn't whole, or whose request
 * had a goal region, which isn't captured, is refused with a warning.
 * @param dump a dump's JSON
 * @return the request; nothing for a dump refused
 */
std::optional<PlanRequest> routeRequest(const nlohmann::json& dump);

} // namespace sfs::nav::vehicle
