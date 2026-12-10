#pragma once

#include "engine/runtime/navigation/coarseGraph.h"
#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planScheduler.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace sfs::nav::vehicle
{

class Motions;

/**
 * A pose to get to, and, towing, the trailer's angle there if it matters.
 * `arriveGear` says how the last stretch into it is driven: 0 either way, 1
 * forward, -1 backing. A parking spot a rig is reversed into is come to in
 * reverse, whatever it drove before, over at least the rig's own length, so
 * the whole rig comes into its spot that way rather than shuffling back at
 * the end.
 */
struct Goal
{
  bool operator==(const Goal&) const = default;

  /** The gear the last stretch into it is driven in: 0 either, 1 forward, -1
   * backing. */
  int arriveGear = 0;
  /** The trailer's angle on its hitch there, when it matters. */
  std::optional<float> hitch;
  /** Radians the trailer's angle may be off `hitch` by. */
  float hitchTolerance = 0.08f;
  /** Where the reference point is to stop and which way it faces. */
  Pose2 pose;
};

/**
 * One plan: a vehicle from where it is to any of its goals, or anywhere
 * `goalTest` accepts ("anywhere off this other vehicle's way"), over a Space
 * and a CostLayer. How long it may search is a budget of nodes, never the
 * clock, so how busy the machine is never changes the answer.
 */
struct PlanRequest
{
  /** The most nodes the search's budget is doubled up to. */
  uint32_t budgetCap = 1u << 20;
  /** Set by the job running the plan to stop it; null when it can't be
   * cancelled. */
  const std::atomic<bool>* cancel = nullptr;
  /**
   * A corridor to plan along (CoarseGraph::route() for a long trip): the
   * search keeps within `corridorWidth` of the polyline. Not finding a way
   * in it is no proof; the search goes on without it.
   */
  std::vector<glm::vec2> corridor;
  /** Metres of the coarse graph's way from which a trip keeps to it. */
  float corridorFrom = 80.0f;
  /** Metres either side of a corridor or coarse way the search takes in. */
  float corridorWidth = 8.0f;
  /** The ground's costs; null for ordinary ground everywhere. */
  std::shared_ptr<const CostLayer> cost;
  /** Where the vehicle starts. */
  Pose2 from;
  /** A goal region besides `goals`: any pose it accepts is a goal. */
  std::function<bool(Pose2)> goalTest;
  /** The poses it may plan to; the way found reaches one of them. */
  std::vector<Goal> goals;
  /**
   * The coarse graph (NavigationSystem's). Its way from the start to the
   * first goal is in the first area searched (searchArea()), and a trip
   * whose way is longer than `corridorFrom`, with no corridor given, takes
   * that way as its corridor.
   */
  std::shared_ptr<const CoarseGraph> graph;
  /** The trailer's angle on its hitch at `from`. */
  float hitch = 0.0f;
  /** Metres round the start and goals the first search covers. */
  float margin = 25.0f;
  /** The vehicle's mode it's driven in: 0 travel, 1 and up its modes. */
  int mode = 0;
  /** The first search's node budget. */
  uint32_t nodeBudget = 20000;
  /**
   * Names the request so a search left at its budget cap goes on when it's
   * asked again; 0, the default, for one that never does. A request with a
   * key that ends out of budget keeps its search, and the same request asked
   * again with that key and a larger `budgetCap` goes on growing it where it
   * stopped instead of starting over, as incremental searches do. Whoever
   * sets it vouches that the space, cost and coarse graph are the same when
   * it asks again, and gives a new key when they aren't; the rest of the
   * request is compared, and a request that differs or has a goal test starts
   * over. Only the latest few searches are kept, for a minute.
   */
  uint64_t resumeKey = 0;
  /** The path search to use, by its name in searches(). */
  std::string search = "hybridAStar";
  /** Whether the way found is smoothed before it's laid. */
  bool smooth = true;
  /** What's solid. Required: a request with none is Blocked. */
  std::shared_ptr<const Space> space;
  /** m/s the vehicle never goes faster than, whatever its model allows. */
  float speedCap = std::numeric_limits<float>::infinity();
  /**
   * The shapes, with their depths, a way out of a touch was held to where an
   * earlier plan of the same way started: that plan's PlanResult::startIn. A
   * replan of the way from a stand within its reach hands them on, so a chain
   * of restarts can't go deeper a little each time: a shape touched here no
   * deeper than it was held to, give or take the depth's rounding, is held
   * to its earlier depth. Null, the default, holds the way to where this plan
   * starts.
   */
  std::shared_ptr<const std::vector<Space::Overlap>> startIn;
  /**
   * How fast the vehicle is going at `from`, in m/s along its heading, less
   * than 0 backing; 0, the default, from a stand. A way that starts on the
   * move in that gear pays only what's left of pulling away to its first
   * motion's speed, nothing once it's going that fast, and one that starts in
   * the other gear pays stopping from this speed first, a change of
   * direction. A plan for a window that starts while the vehicle rolls, such
   * as a road trip's next stretch or a replan on the move, sets it, so its
   * way isn't priced as from a stand.
   */
  float startSpeed = 0.0f;
  /** The costs the plan is priced by. */
  Tunables tunables;
  /** The vehicle planned for. */
  VehicleModel vehicle;
};

/** What a plan came to. */
struct PlanResult
{
  /** When Blocked: what hems it in. */
  std::vector<Space::Hit> blockers;
  /** The index in the request's goals of the goal reached; -1 for none or a
   * goalTest pose. */
  int goal = -1;
  /** The way, sampled, its speed profile laid. */
  VehiclePath path;
  /** How long the way takes by its speed profile. */
  float seconds = 0.0f;
  /**
   * The shapes, with their depths, its way out of a touch was held to where
   * it starts, to hand on as PlanRequest::startIn when the way is planned
   * again from a stand within its reach; null when it starts clear.
   */
  std::shared_ptr<const std::vector<Space::Overlap>> startIn;
  /** Found, Partial or Blocked. */
  PlanState state = PlanState::Pending;
  /** What the plan cost to make, for diagnostics. */
  PlanStats stats;
  /** Why it came to its state, for logs. */
  std::string why;
};

/**
 * Whether a way's last stretch is driven as the goal asks.
 * @param goal the goal reached
 * @param segments the way
 * @param run the least metres it must run in that gear: the rig's length
 * @return true when the goal asks no gear, or the last stretch is in that
 * gear and at least `run` long
 */
bool arrivesAsAsked(const Goal& goal,
                    std::span<const Segment> segments,
                    float run);

/**
 * The gear the last stretch of a way is driven in.
 * @param segments the way
 * @return 1 forward, -1 backing, 0 for a way with no length
 */
int lastGear(std::span<const Segment> segments);

/**
 * How far the last stretch of a way runs in its gear.
 * @param segments the way
 * @return metres
 */
float lastRun(std::span<const Segment> segments);

/**
 * Plans on this thread. Out of budget it calls `onPartial` with the clear way
 * so far and goes on with twice the budget, up to budgetCap, where it ends
 * Partial.
 * @param request the plan
 * @param onPartial called with each clear way so far; may be empty
 * @return the plan's result
 */
PlanResult
planNow(const PlanRequest& request,
        const std::function<void(const PlanResult&)>& onPartial = {});

/**
 * How long a way takes for the vehicle over the cost layer: the planner's
 * price, in seconds, backing up dearer and a change of gear at each cusp.
 * @param request the vehicle, its space and costs
 * @param from where the way starts
 * @param hitch a trailer's angle there
 * @param segments the way
 * @param check whether to check it against solids as well
 * @return seconds; infinite through anything solid when `check`, or past the
 * trailer's limits
 */
float priceOf(const PlanRequest& request,
              Pose2 from,
              float hitch,
              const std::vector<Segment>& segments,
              bool check);

/**
 * Plans on the planning scheduler (nav::PlanScheduler): a one-step job whose
 * one leg is the PlanResult planNow() gives, never the clear way so far, so
 * no partial leg is published. Its cancel is the job's.
 * @param scheduler the scheduler to run it on
 * @param owner the agent whose plan it is
 * @param label a name for logs
 * @param deadline when the vehicle needs it: now when it stands, else when it
 * runs out of path
 * @param request the plan
 * @param lookAhead whether it's a look-ahead job (the next leg of a vehicle
 * with plenty of path left), held back first under load
 * @return the job's id
 */
PlanScheduler::JobId submitPlan(PlanScheduler& scheduler,
                                uint64_t owner,
                                std::string label,
                                PlanScheduler::Clock::time_point deadline,
                                PlanRequest request,
                                bool lookAhead = false);

/**
 * The stand-here check: what the vehicle standing at `pose` touches in the
 * request's space, its boxes and the gap round them (Tunables::gap), its
 * trailer at `hitch` when given, else free to swing. planNow() starts by it
 * and refuses a goal by it ("something stands where it's to stop"); a game's
 * own "can it stop here" asks this, never a check of its own.
 * @param request the vehicle and its space
 * @param pose where it would stand
 * @param hitch the trailer's angle there, if known
 * @return what it touches; nothing when it stands clear or there's no space
 */
std::optional<Space::Hit>
touches(const PlanRequest& request, Pose2 pose, std::optional<float> hitch);

/**
 * The check of a way a game laid itself (a patrol route, its own sampled
 * curve, a straight onto a hitch): the planner's final check, its boxes and
 * the gap at `Tunables::exactStep`, the trailer swung on its hitch from
 * `hitch` and kept within its limits, either gear allowed. Getting out of a
 * touch at its start, within ESCAPE_REACH, goes by the rule planNow()'s ways
 * out go by (Motions::escapeStep()): it may touch only the shapes it stands
 * touching there, and get no deeper into any of them. A way that ends against
 * what it's meant to meet, such as backing onto what it hitches, names it:
 * touches with those solids are let off in its last ESCAPE_REACH metres, and
 * with nothing else.
 * @param request the vehicle and the space
 * @param from where the way starts
 * @param hitch a trailer's angle there
 * @param segments the way
 * @param endAgainst the ids of the solids its end is meant to meet
 * (Space::Hit::id); none for a way that ends clear
 * @return where it first touches, in metres along it, driven either way;
 * nothing when it's clear
 */
std::optional<float> touchesAlong(const PlanRequest& request,
                                  Pose2 from,
                                  float hitch,
                                  std::span<const Segment> segments,
                                  std::span<const uint64_t> endAgainst = {});

/**
 * touchesAlong() with a check made once and kept, its probes prepared once,
 * as a live look-ahead checks every frame. The motion between two steps is
 * swept, as the search's check is, so nothing slips between them.
 * @param rig the check, made from a request whose vehicle may reverse, as the
 * way is the game's
 * @param from where the way starts
 * @param hitch a trailer's angle there
 * @param segments the way
 * @param endAgainst the ids of the solids its end is meant to meet; none for
 * a way that ends clear
 * @param step metres between the poses checked
 * @return where it first touches, in metres along it; nothing when it's clear
 */
std::optional<float> touchesAlong(const Motions& rig,
                                  Pose2 from,
                                  float hitch,
                                  std::span<const Segment> segments,
                                  std::span<const uint64_t> endAgainst,
                                  float step);

} // namespace sfs::nav::vehicle
