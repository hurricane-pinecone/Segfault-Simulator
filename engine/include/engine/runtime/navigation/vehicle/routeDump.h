#pragma once

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicle/planner.h"

#include <nlohmann/json.hpp>

#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <tuple>

namespace sfs::nav::vehicle
{

/**
 * What a dumped plan read that its request alone doesn't hold, for its dump
 * to replay: each pose its goal test was asked about and the answer, and the
 * area it read its cost layer over. Filled through the request
 * captureReads() makes, from any of the plan's threads.
 */
class RouteReads
{
public:
  /**
   * Records the goal test's answer for a pose.
   * @param pose the pose asked about
   * @param accepted the answer
   */
  void answer(Pose2 pose, bool accepted);

  /**
   * The goal test's answers.
   * @return each pose asked about, by its bits, and the answer
   */
  std::map<std::tuple<float, float, float>, bool> answers() const;

  /**
   * The area the cost layer was read over.
   * @return the area; nothing when it wasn't read
   */
  std::optional<Rect> costArea() const;

  /**
   * Records a read of the cost layer.
   * @param area the area read: a pose's point, or a raster's cells
   */
  void read(Rect area);

private:
  std::map<std::tuple<float, float, float>, bool> m_answers;
  std::optional<Rect> m_costArea;
  mutable std::mutex m_mutex;
};

/**
 * Makes the request a plan's made with while plans are dumped: its goal test
 * and cost layer wrapped so what they're asked goes to a RouteReads as well,
 * answering just as they do.
 * @param request what was asked
 * @param out given the request to plan with, when plans are dumped
 * @return what the plan reads; null, `out` untouched, when they aren't
 */
std::shared_ptr<RouteReads> captureReads(const PlanRequest& request,
                                         PlanRequest& out);

/**
 * The route dump, a debug feature. With SFS_ROUTE_DUMP set to a folder, read
 * once through debugFeatures::environment() in development builds and the
 * editor only, every plan planNow() makes is written there as one JSON file,
 * route-<n>.json, the first SFS_ROUTE_DUMP_MOST of a run (500 when it isn't
 * set): its whole request and the world it saw, and what it found, as
 * routeJson() writes them. A dump that fails is warned of and never reaches
 * the plan. routeRequest() makes the request again from one, to plan it again
 * in a test or a tool; the navigation tests replay every dump in
 * SFS_ROUTE_REPLAY. A folder that can't be written is warned of once, and
 * nothing more is dumped that run. Nothing otherwise, one load once the
 * setting's read.
 * @param request what was asked
 * @param result what was found
 * @param reads what the plan read, from captureReads(); null for none
 */
void dumpRoute(const PlanRequest& request,
               const PlanResult& result,
               const RouteReads* reads = nullptr);

/**
 * A plan's dump as JSON: "request", the vehicle, tunables, start, goals and
 * the rest; "world", the shapes and the captured cost layer; and, given a
 * result, "result": its state, cost, seconds, the goal reached, the poses
 * grown and why, and the way it found: "start", "startHitch" and its
 * "segments", each [gear, length, k0, k1].
 *
 * The world is captured as its costmap's shapes and its overlay's, exactly,
 * and replayed as one costmap of them all on level ground; a dump written
 * before shapes were has its solids' outlines read as the shapes they stood
 * for. A cost layer is captured at the heuristic's cells over the turning
 * room round its start and goals, and the whole area the plan read it over,
 * from `reads`: its factor at each cell's middle facing heading 0, which a pose
 * anywhere in the cell is priced by on replay whatever its heading, its
 * raster() over the same cells, and its floor(), which the replay caps at 1.
 * Outside those cells the replay prices ordinary ground. A cost that depends on
 * the heading, or that changes within a cell, is replayed as near as that. A
 * layer with cells of its own (CostLayer::costCells()) has them captured as
 * they are over the same area, with what a footprint pays over them, and
 * replayed exactly; off them it's ordinary ground. A goal
 * region is captured as its answers, from `reads`, a pose it was never asked
 * about refused on replay. The ground's heights, the costmap's settings, a
 * kept heuristic, a cancel flag and the cost layer's noWait() aren't
 * captured.
 * @param request what was asked
 * @param result what was found, or null
 * @param reads what the plan read, from captureReads(); null for none
 * @return the dump
 */
nlohmann::json routeJson(const PlanRequest& request,
                         const PlanResult* result = nullptr,
                         const RouteReads* reads = nullptr);

/**
 * A plan request made again from a dump's JSON, as routeJson() wrote it: its
 * world a costmap of the shapes, its cost layer the captured one, its goal
 * region its captured answers. A dump that can't be read, whose cost layer's
 * grid isn't whole, or whose request had a goal region without its answers
 * captured, is refused with a warning.
 * @param dump a dump's JSON
 * @return the request; nothing for a dump refused
 */
std::optional<PlanRequest> routeRequest(const nlohmann::json& dump);

} // namespace sfs::nav::vehicle
