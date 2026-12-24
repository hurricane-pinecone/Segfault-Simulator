#pragma once

#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planningState.h"
#include "engine/runtime/navigation/planScheduler.h"
#include "engine/runtime/navigation/planState.h"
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
#include <string_view>
#include <vector>

namespace sfs::nav::vehicle
{

class RigCheck;

/**
 * A plan's obstacle heuristic, kept between plans of one agent
 * (PlanRequest::heuristicKeep): the settled 2D field toward its goals and
 * what it was made for. Made and read by the planner only; safe to hand to
 * one plan at a time.
 */
struct HeuristicKeep;

/** The most nodes a search's budget is doubled up to, unless asked otherwise.
 */
inline constexpr uint32_t DEFAULT_BUDGET_CAP = 1u << 20;
/** The nodes a search may first grow, unless asked otherwise. */
inline constexpr uint32_t DEFAULT_NODE_BUDGET = 20000;
/** The search a plan uses unless asked otherwise: the built-in one. */
inline constexpr std::string_view DEFAULT_SEARCH = "hybridAStar";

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
  /**
   * Whether the trailer's angle there is near enough `hitch`, if it matters.
   * @param angle the trailer's angle on its hitch, radians
   * @return true within `hitchTolerance`, or when `hitch` doesn't matter
   */
  bool hitchOk(float angle) const;

  bool operator==(const Goal&) const = default;

  /**
   * The gear the last stretch into it is driven in: 0 either, 1 forward, -1
   * backing.
   */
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
 * `goalTest` accepts ("anywhere off this other vehicle's way"), over a
 * costmap, its overlay and a CostLayer. How long a search may run is a budget
 * of nodes, never the clock, so how busy the machine is never changes the
 * answer.
 */
struct PlanRequest
{
  /** The most nodes the search's budget is doubled up to. */
  uint32_t budgetCap = DEFAULT_BUDGET_CAP;
  /**
   * Set by the job running the plan to stop it; null when it can't be
   * cancelled.
   */
  const std::atomic<bool>* cancel = nullptr;
  /** The ground's costs; null for ordinary ground everywhere. */
  std::shared_ptr<const CostLayer> cost;
  /** Where the vehicle starts. */
  Pose2 from;
  /** A goal region besides `goals`: any pose it accepts is a goal. */
  std::function<bool(Pose2)> goalTest;
  /** The poses it may plan to; the way found reaches one of them. */
  std::vector<Goal> goals;
  /** The trailer's angle on its hitch at `from`. */
  float hitch = 0.0f;
  /**
   * The search's obstacle heuristic kept for the next plan of the same
   * requester to reuse when it's to the same goals over the same costmap
   * revision and costs (Nav2 Smac's cache_obstacle_heuristic): the agent's
   * NavAgentState holds it, and a plan reads it and leaves its own there.
   * Null: none kept.
   */
  std::shared_ptr<HeuristicKeep> heuristicKeep;
  /**
   * What's solid: the costmap, navigation's own from the scene's colliders
   * (facility::Navigation::world()) or one a test or tool built
   * (Costmap::build()). Null for nothing solid.
   */
  std::shared_ptr<const CostmapSnapshot> map;
  /** The vehicle's mode it's driven in: 0 travel, 1 and up its modes. */
  int mode = 0;
  /**
   * How many times a plan that ended out of budget has its cap doubled by
   * being asked again (`resumeKey`): the engine widening its own budget, up to
   * 2^mostDoublings times `budgetCap`. A plan grown that far is Partial,
   * never Blocked, with PlanResult::mayGrow false: only a change in the world
   * is worth asking again for.
   */
  uint32_t mostDoublings = 6;
  /** The search's first node budget. */
  uint32_t nodeBudget = DEFAULT_NODE_BUDGET;
  /**
   * Which of the vehicle's boxes, in the mode it's driven in, overhang: bit i
   * for its i-th. An overhanging box may reach over cells its cost layer bars
   * to the rest of its footprint (CostCells), each second it's over them
   * costing CostCells::overhang besides, as a raised part clears a low hedge
   * its wheels keep off. 0, the default, for none.
   */
  uint64_t overhangs = 0;
  /**
   * Who asks, such as the agent's entity, for its plans that ended out of
   * budget to be kept as its own: another's never pushes them out.
   */
  uint64_t requester = 0;
  /**
   * Names the request so a plan that ended out of budget plans with a bigger
   * one when it's asked again; 0, the default, for one that never does. The
   * same request asked again with that key plans with twice the cap it had
   * (`mostDoublings`). Whoever sets it vouches that the costmap, overlay and
   * cost are the same when it asks again, and gives a new key when
   * they aren't; the rest of the request but its budgets is compared, and a
   * request that differs or has a goal test starts at the first cap. Plans
   * are kept only with a `state`, the latest two of each `requester`, for the
   * state's PlanningState::Settings::keptSteps steps after the `step` of the
   * request that left them.
   */
  uint64_t resumeKey = 0;
  /**
   * The search to use: DEFAULT_SEARCH, built in, or one added by name
   * to the state's searches().
   */
  std::string search = std::string(DEFAULT_SEARCH);
  /** Whether the way found is smoothed before it's laid. */
  bool smooth = true;
  /** m/s the vehicle never goes faster than, whatever its model allows. */
  float speedCap = std::numeric_limits<float>::infinity();
  /**
   * The standing agents on top of the costmap, as the fleet sees them
   * (facility::Navigation::worldFor()); null for none.
   */
  std::shared_ptr<const Overlay> overlay;
  /**
   * The shapes, with their depths, a way out of a touch was held to where an
   * earlier plan of the same way started: that plan's PlanResult::startIn. A
   * replan of the way from a stand within its reach hands them on, so a chain
   * of restarts can't go deeper a little each time: a shape touched here no
   * deeper than it was held to, give or take the depth's rounding, is held
   * to its earlier depth. Null, the default, holds the way to where this plan
   * starts.
   */
  std::shared_ptr<const std::vector<Overlap>> startIn;
  /**
   * How fast the vehicle is going at `from`, in m/s along its heading, less
   * than 0 backing; 0, the default, from a stand. A way that starts on the
   * move is laid by the speed profile from this speed, and one that starts in
   * the other gear stops from it first, a change of direction the search
   * prices as a cusp. A plan that starts while the vehicle rolls, such as a
   * road trip's next stretch or a replan on the move, sets it.
   */
  float startSpeed = 0.0f;
  /**
   * The scene's planning state, NavigationSystem::planningState(): its
   * searches, what plans keep for later ones and the tables they share. Null:
   * nothing kept or shared.
   */
  std::shared_ptr<PlanningState> state;
  /**
   * The step it's asked at, the engine's step count (`time().step()`): a
   * plan that ends out of budget is kept from then.
   */
  uint64_t step = 0;
  /** The costs the plan is priced by. */
  Tunables tunables;
  /** The vehicle planned for. */
  VehicleModel vehicle;
  /**
   * The area its search keeps the vehicle's position to, such as one yard of a
   * big map, so a goal out of reach is known to be without searching the
   * rest. The start and the goals are always in it. A curve straight to a goal
   * may still swing past its edge. None, the default, for the whole map.
   */
  std::optional<Rect> within;
};

/** What a plan came to. */
struct PlanResult
{
  /** When Blocked: what hems it in. */
  std::vector<Hit> blockers;
  /**
   * The way's search cost: metres times its penalties, as the search priced
   * it (costOf()).
   */
  float cost = 0.0f;
  /**
   * When Partial at its budget cap: how many times asking again has doubled
   * the cap (PlanRequest::mostDoublings).
   */
  uint32_t doublings = 0;
  /**
   * The index in the request's goals of the goal reached; -1 for none or a
   * goalTest pose.
   */
  int goal = -1;
  /**
   * When Partial: whether the same request asked again plans with its budget
   * cap doubled; false when it can't be kept (no `state` or `resumeKey`) or
   * has grown as far as it may.
   */
  bool mayGrow = false;
  /** The way, sampled, its speed profile laid. */
  VehiclePath path;
  /** How long the way takes by its speed profile (timeOf()). */
  float seconds = 0.0f;
  /**
   * The shapes, with their depths, its way out of a touch was held to where
   * it starts, to hand on as PlanRequest::startIn when the way is planned
   * again from a stand within its reach; null when it starts clear.
   */
  std::shared_ptr<const std::vector<Overlap>> startIn;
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
 * Whether a way backs anywhere.
 * @param segments the way
 * @return true when a segment of it with length backs
 */
bool backs(std::span<const Segment> segments);

/**
 * The search cost of a way a game laid itself, as the search prices one
 * (RigCheck::walk()): metres times the ground's factor, the inflation, the
 * turn and the gear's penalties, and each cusp's metres.
 * @param request the vehicle, its costmap and costs
 * @param from where the way starts
 * @param hitch a trailer's angle there
 * @param segments the way
 * @param check whether to check it against solids as well
 * @return metres of cost; infinite through anything solid when `check`, over
 *   barred ground or past the trailer's limits
 */
float costOf(const PlanRequest& request,
             Pose2 from,
             float hitch,
             std::span<const Segment> segments,
             bool check);

/**
 * THE price of the ground under the vehicle standing at a pose, as the
 * planner prices every step: the cost layer's factor() there, times its
 * cells' factor where the reference point is, and infinite where its
 * footprint, its trailer's included when `hitch` is given, is over cells the
 * layer bars (RigCheck::groundAt()).
 * @param request the vehicle and its costs
 * @param pose where it would stand
 * @param hitch the trailer's angle there; none to judge it without its
 * trailer
 * @return the factor; 1 with no cost layer
 */
float groundAt(const PlanRequest& request,
               Pose2 pose,
               std::optional<float> hitch);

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
 * Plans on this thread: on a trip with lanes (laneTrip.h) the lanes and a
 * plan onto and off them; otherwise two tiers on the request's costmap,
 * overlay and costs, as shipped planners run hybrid A* only where it's
 * needed. First the direct curve, THE continuous-curvature Dubins or
 * Reeds-Shepp shot, from the start to a goal; else the obstacle heuristic's
 * 2D field toward the goals, descended from the start to a coarse route cut
 * to its corners by line of sight, then curves along it to the goal or the
 * farthest corner one reaches paying no more for room than the route there,
 * and Nav2 Smac's hybrid A* only in a bounded area round a stretch no curve
 * gets past, from where the way stands to a pose further along the route
 * (Tunables::areaSpans), within a budget of its own (Tunables::areaBudget).
 * Each search is priced by distance times penalties (RigCheck::stepCost()),
 * guided by the max of the distance table and the obstacle heuristic, its
 * bins closed once grown, with shots on Smac's schedule. Where an area
 * finds no way, a coarse search back from the goals, the way the vehicle faces
 * and its turning circle counted, leads one search over the plan's bounds;
 * where that doesn't reach the vehicle the area grows to twice its reach,
 * searching to the goals once that holds them; once it would be the
 * plan's bounds, the whole trip is searched from the start (a long trip's
 * downsampled first, then again at the fine cells). The way is smoothed to
 * curvature-continuous once over all of it, checked once more by THE check,
 * and laid by the speed profile. Every search's nodes count against the
 * budget: out of it, `onPartial` is called with the clear way so far and it
 * goes on with twice the budget, up to budgetCap, where the plan ends
 * Partial. Blocked when the start or a goal can't be stood at,
 * when the obstacle heuristic finds no 2D way, or when the whole-trip search
 * is exhausted; never from a budget. A towing rig drives ahead, and backs its
 * trailer only as its last move into a goal: one it's asked to back into, one
 * with no clear straight run in, or one no way ahead is soon found to; or
 * hemmed in, to where it can set off from, no further than that takes.
 * @param request the plan
 * @param onPartial called with each clear way so far; may be empty
 * @return the plan's result
 */
PlanResult
planNow(const PlanRequest& request,
        const std::function<void(const PlanResult&)>& onPartial = {});

/**
 * How long a way takes for the vehicle, by THE speed profile
 * (speedProfile.h): the seconds PlanResult::seconds gives a planned way, so a
 * game compares its own ways with planned ones in the same seconds.
 * @param request the vehicle and its speed cap
 * @param from where the way starts
 * @param hitch a trailer's angle there
 * @param segments the way
 * @return seconds; 0 for a way with no length
 */
float timeOf(const PlanRequest& request,
             Pose2 from,
             float hitch,
             std::span<const Segment> segments);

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
 * request's costmap and overlay, its exact boxes, stood at the ground's tilt,
 * its trailer at `hitch` when given, else free to swing. planNow() starts by it
 * and refuses a goal by it ("something stands where it's to stop"); a game's
 * own "can it stop here" asks this, never a check of its own.
 * @param request the vehicle and its costmap
 * @param pose where it would stand
 * @param hitch the trailer's angle there, if known
 * @param ignore the solids left out, such as what it's to hitch on to
 * @return what it touches; nothing when it stands clear
 */
std::optional<Hit> touches(const PlanRequest& request,
                           Pose2 pose,
                           std::optional<float> hitch,
                           std::span<const uint64_t> ignore = {});

/**
 * The check of a way a game laid itself (a patrol route, its own sampled
 * curve, a straight onto a hitch): THE check every plan is checked by
 * (RigCheck::walk()), its exact boxes, the trailer swung on its hitch
 * from `hitch` and kept within its limits, either gear allowed. Getting out of
 * a touch at its start, within ESCAPE_REACH, goes by the rule planNow()'s ways
 * out go by (RigCheck::escapeStep()): it may touch only the shapes it stands
 * touching there, and get no deeper into any of them. A way that ends against
 * what it's meant to meet, such as backing onto what it hitches, names it:
 * touches with those solids are let off in its last ESCAPE_REACH metres, and
 * with nothing else.
 * @param request the vehicle and its costmap
 * @param from where the way starts
 * @param hitch a trailer's angle there
 * @param segments the way
 * @param endAgainst the ids of the solids its end is meant to meet
 * (Hit::id); none for a way that ends clear
 * @return where it first touches, in metres along it, driven either way;
 * nothing when it's clear
 */
std::optional<float> touchesAlong(const PlanRequest& request,
                                  Pose2 from,
                                  float hitch,
                                  std::span<const Segment> segments,
                                  std::span<const uint64_t> endAgainst = {});

/**
 * touchesAlong() with a check made once and kept, as a live look-ahead checks
 * every frame: its motion stepped conservatively, as the search's check is,
 * so nothing slips between its steps.
 * @param rig the check, made from a request whose vehicle may reverse, as the
 * way is the game's
 * @param from where the way starts
 * @param hitch a trailer's angle there
 * @param segments the way
 * @param endAgainst the ids of the solids its end is meant to meet; none for
 * a way that ends clear
 * @return where it first touches, in metres along it; nothing when it's clear
 */
std::optional<float> touchesAlong(const RigCheck& rig,
                                  Pose2 from,
                                  float hitch,
                                  std::span<const Segment> segments,
                                  std::span<const uint64_t> endAgainst);

} // namespace sfs::nav::vehicle
