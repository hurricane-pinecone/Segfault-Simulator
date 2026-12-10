#pragma once

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/laneGraph.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/vehicle/planner.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace sfs::nav::vehicle
{

/**
 * A long trip along a LaneGraph, the textbook split. The graph search,
 * LaneGraph::route(), finds the lanes to take in milliseconds; along each
 * stretch the vehicle drives the lane's own line with no search; and the
 * vehicle planner's hybrid A* searches only the short windows between: getting
 * on, from where it stands to the first stretch; round each corner from one
 * stretch to the next, forward; and getting off to the goal. Every window is a
 * plain planNow() of the trip's own request, with the same vehicle, Space and
 * CostLayer: one model.
 *
 * Each stretch is checked whole, as it's driven, by the planner's own check of
 * a laid way, touchesAlong(): the boxes, THE gap, and the trailer swung on its
 * hitch from its angle where the stretch starts. Where it touches something,
 * such as a tree the lane line passes too near or a trailer cutting in on a
 * bend, the trip leaves the lane there: the stretch ends short of it and a
 * forward Window::Round searches round it, back onto the lane past it, the
 * textbook local repair of a global route. The lane graph stays the game's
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
  /** The vehicle, its Space and CostLayer, where it is and its goal. */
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
  /**
   * The most poses a window's search grows, once a way's found, looking for a
   * quicker one: its Tunables::improveNodes. The windows are short joins over
   * ground cheap along the lanes, so the heuristic prunes little.
   */
  uint32_t windowImprove = 400;
};

/** A trip along lanes: its parts in order, and what planning it took. */
struct LaneTrip
{
  /** A part of the trip, in order: a searched window or a lane stretch. */
  struct Part
  {
    /** A window's search result; unused for a lane stretch. */
    PlanResult found;
    /** The trailer's angle on its hitch where the part ends. */
    float hitch = 0.0f;
    /** A lane stretch's poses; unused for a window. */
    LaneGraph::Stretch stretch;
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
 * @return the trip; nothing when the lanes aren't worth taking or there are
 * none near, to plan it as any other way
 */
std::optional<LaneTrip> planLaneTrip(const LaneGraph& graph,
                                     const LaneTripRequest& request);

} // namespace sfs::nav::vehicle
