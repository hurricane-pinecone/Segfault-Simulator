#pragma once

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/laneGraph.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/vehicle/planner.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace sfs::nav::vehicle
{

/**
 * A long trip along a LaneGraph, the textbook split. The graph search,
 * LaneGraph::route(), finds the lanes to take in milliseconds, by time: the
 * vehicle's corners priced from its own turning radius and speeds, and the
 * lanes taken only when quicker than going there off them, by the obstacle
 * heuristic's 2D way timed by the speed profile; along each stretch the vehicle
 * drives the lanes' own line, fitted with continuous-curvature segments, with
 * no search; and the vehicle planner's hybrid A* searches only the short
 * windows between: getting on, from where it stands to the first stretch; round
 * each corner from one stretch to the next, forward; and getting off to the
 * goal. Every window is a plain planNow() of the trip's own request, with the
 * same vehicle, costmap and CostLayer: one model.
 *
 * Each stretch is checked whole, as it's driven, by the planner's own check of
 * a laid way, touchesAlong(): the exact boxes, and the trailer swung on its
 * hitch from its angle where the stretch starts. Where it touches something,
 * such as a tree the lane line passes too near or a trailer cutting in on a
 * bend, the trip leaves the lane there: the stretch ends short of it and a
 * forward Window::Round searches round it, back onto the lane past it, kept
 * to a zone round the stretch it leaves (WindowCost), the textbook local
 * repair of a global route. The lane graph stays the game's
 * plain geometry, whatever stands beside it and whatever rig drives it;
 * nothing that touches is ever handed back, so planning again never returns
 * the same blocked way.
 */
struct LaneTripRequest
{
  /** Which kind of window a search is for. */
  enum class Window
  {
    /** Getting on, from where it stands to the first stretch. */
    On,
    /** Round a corner, from one stretch to the next. */
    Corner,
    /** Getting off, from the last stretch to the goal. */
    Off,
    /** Off the lane round what's too near it, back on past it. */
    Round,
  };

  /** The lane graph's options for the trip's route. */
  LaneGraph::Options lanes;
  /**
   * Round windows one stretch may take at most: past that, the rest of it is
   * left to the next window.
   */
  int mostRounds = 16;
  /**
   * The vehicle, its costmap and CostLayer, where it is and its goal. The
   * way off the lanes the lanes are weighed against is searched over its
   * costmap.
   */
  PlanRequest plan;
  /** Whether getting off may back up, as into a spot. */
  bool reverseOff = false;
  /** Whether getting on may back up; corners never do. */
  bool reverseOn = false;
  /**
   * Each window's search, planNow() when empty: a game may wrap it, for its
   * own logging or a retry. It's given the window's request and which window
   * it is.
   */
  std::function<PlanResult(const PlanRequest&, Window)> search;
  /** Metres between a lane stretch's poses. */
  float step = 0.5f;
  /**
   * What the windows' ground costs, such as the plan's own with the lanes
   * priced in (LaneCost); null for the plan's own, which the way off the lanes
   * is always priced by.
   */
  std::shared_ptr<const CostLayer> windowCost;
};

/** A trip along lanes: its parts in order, and what planning it took. */
struct LaneTrip
{
  /**
   * A lane stretch as it's driven: its line fitted with clothoids, each
   * from one of its points to the next at the heading of the circle through
   * it and its neighbours (G1 Hermite, Bertolazzi and Frego 2015), so its
   * curvature runs on smoothly with no kinks at the points, sampled.
   */
  struct Stretch
  {
    /** Metres along it at each pose, from its first. */
    std::vector<float> along;
    /** 1/m at each pose, + to the left. */
    std::vector<float> curvature;
    /** A pose every LaneTripRequest::step metres, and one at its end. */
    std::vector<Pose2> poses;
    /** m/s: the least of its lanes' speeds. */
    float speed = 10.0f;
    /** Its lanes' tags, in order. */
    std::vector<uint32_t> tags;
  };

  /** A part of the trip, in order: a searched window or a lane stretch. */
  struct Part
  {
    /** A window's search result; unused for a lane stretch. */
    PlanResult found;
    /** The trailer's angle on its hitch where the part ends. */
    float hitch = 0.0f;
    /** A lane stretch; unused for a window. */
    Stretch stretch;
    /** Where a window went; unused for a lane stretch. */
    Pose2 to;
    /** Which window the part is; none for a lane stretch. */
    std::optional<LaneTripRequest::Window> window;
  };

  /** Milliseconds the graph search took. */
  double graphMs = 0.0;
  /** Metres driven along lanes. */
  float laneMetres = 0;
  /** The trip's parts, in order. */
  std::vector<Part> parts;
  /** How many windows went round something too near a lane. */
  int rounds = 0;
  /**
   * Found when every part's in. Otherwise the state of the window that wasn't
   * found: the parts before it are good, driven up to, and the rest is planned
   * again from there.
   */
  PlanState state = PlanState::Pending;
  /** How many lane stretches it drives. */
  int stretches = 0;
  /** Milliseconds the windows' searches took. */
  double windowMs = 0.0;
};

/**
 * Plans a trip along a lane graph: its lanes, and a window searched onto,
 * between and off them.
 * @param graph the lanes
 * @param request the trip
 * @return the trip; nothing when the lanes aren't quicker than going off
 * them or there are none near, to plan it as any other way
 */
std::optional<LaneTrip> planLaneTrip(const LaneGraph& graph,
                                     const LaneTripRequest& request);

/**
 * Plans a way to a request's goals along lanes where they're quicker, as one
 * way to drive: planLaneTrip()'s parts joined end to end under one speed
 * profile, so it rolls on from each to the next. Along a lane, and wherever a
 * window runs on one, it goes at most the lane's speed and `laneSpeed`; off
 * them, at most the vehicle's own top speed. Its windows are priced with the
 * lanes' costs (LaneCost) on top of the request's.
 * @param graph the lanes
 * @param request the way: its vehicle, world, start and goals
 * @param laneSpeed m/s: the most the vehicle goes along a lane
 * @return the way, Found; Pending when there's none by the lanes, to plan it
 * as any other way: they aren't quicker, or a window wasn't found
 * (PlanStats::lanesFailed)
 */
PlanResult planByLanes(const std::shared_ptr<const LaneGraph>& graph,
                       const PlanRequest& request,
                       float laneSpeed);

} // namespace sfs::nav::vehicle
