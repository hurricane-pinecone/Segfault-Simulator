#include "engine/runtime/navigation/vehicle/laneTrip.h"

#include "engine/core/util/stopwatch.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/laneGraph.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"

#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cstddef>
#include <deque>
#include <optional>
#include <utility>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

/**
 * Rounds one stretch may take at most: past that, the rest of it is left to
 * the next window.
 */
constexpr int MOST_ROUNDS = 16;

/**
 * A stretch's poses' distances along it from its first.
 * @param s the stretch
 * @return metres, one for each pose
 */
std::vector<float> alongOf(const LaneGraph::Stretch& s)
{
  std::vector<float> out{0.0f};
  out.reserve(s.poses.size());

  for (std::size_t k = 1; k < s.poses.size(); ++k)
    out.push_back(out.back() +
                  glm::distance(s.poses[k].position, s.poses[k - 1].position));

  return out;
}

/**
 * Poses a..b of a stretch, both in.
 * @param s the stretch
 * @param a the first pose's index
 * @param b the last's
 * @return the shorter stretch
 */
LaneGraph::Stretch
slice(const LaneGraph::Stretch& s, std::size_t a, std::size_t b)
{
  LaneGraph::Stretch out;
  out.speed = s.speed;
  out.tags = s.tags;
  out.poses.assign(s.poses.begin() + static_cast<std::ptrdiff_t>(a),
                   s.poses.begin() + static_cast<std::ptrdiff_t>(b + 1));
  out.curvature.assign(
      s.curvature.begin() + static_cast<std::ptrdiff_t>(a),
      s.curvature.begin() + static_cast<std::ptrdiff_t>(b + 1));
  return out;
}

/**
 * A stretch as drivenSteps() lays it: forward, each step its poses' distance
 * apart. A game lays its route's points from the poses, and its look-ahead
 * checks them, the same way.
 * @param poses the stretch's poses
 * @param along their distances along it, alongOf()'s
 * @return the steps
 */
std::vector<Segment> stepsOf(const std::vector<Pose2>& poses,
                             const std::vector<float>& along)
{
  return drivenSteps(poses, along, std::vector<int>(poses.size(), 1));
}

/**
 * A trailer's angle at the end of some steps.
 * @param v the vehicle; with no trailer, 0
 * @param hitch the trailer's angle where the steps start
 * @param steps the steps
 * @param count how many of them are driven
 * @return its angle after them
 */
float swungAlong(const VehicleModel& v,
                 float hitch,
                 const std::vector<Segment>& steps,
                 std::size_t count)
{
  if (!v.trailer)
    return 0.0f;

  for (std::size_t k = 0; k < std::min(count, steps.size()); ++k)
    hitch = hitchStep(*v.trailer,
                      hitch,
                      static_cast<float>(steps[k].gear) * steps[k].length,
                      steps[k].k0);

  return hitch;
}

} // namespace

std::optional<LaneTrip> planLaneTrip(const LaneGraph& graph,
                                     const LaneTripRequest& request)
{
  using Window = LaneTripRequest::Window;
  const PlanRequest& q = request.plan;

  if (q.goals.empty())
    return std::nullopt;

  const Stopwatch start;
  const std::optional<std::vector<LaneGraph::Stretch>> way = graph.route(
      q.from.position, q.goals.front().pose.position, request.lanes);
  LaneTrip trip;
  trip.graphMs = start.milliseconds();

  if (!way)
    return std::nullopt;

  const auto search = [&](const PlanRequest& r, Window w)
  {
    const Stopwatch started;
    PlanResult out = request.search ? request.search(r, w) : planNow(r);
    trip.windowMs += started.milliseconds();
    return out;
  };
  Pose2 at = q.from;
  float hitch = q.hitch;
  // How fast it's going at `at`: getting on, as fast as the trip starts. A
  // window ends standing, as every plan does, and a stretch driven ends at the
  // most it may go there: the lane's speed and the trip's cap, slowed for the
  // lane's curvature as the speed profile slows.
  float rolling = q.startSpeed;
  // A window from where it is to `goals`, `at` moved on to its end: true if
  // it's found.
  const auto window = [&](std::vector<Goal> goals, bool reverse, Window kind)
  {
    PlanRequest r = q;
    r.from = at;
    r.hitch = hitch;
    r.startSpeed = rolling;
    r.goals = std::move(goals);
    r.vehicle.mayReverse = q.vehicle.mayReverse && reverse;
    r.tunables.improveNodes =
        std::min(r.tunables.improveNodes, request.windowImprove);
    LaneTrip::Part part;
    part.window = kind;
    part.to = r.goals.front().pose;
    part.found = search(r, kind);
    const bool found = part.found.state == PlanState::Found;

    if (found && !part.found.path.empty())
    {
      at = part.found.path.end();
      hitch = part.found.path.points.back().hitch;
      rolling = 0.0f;
    }

    part.hitch = hitch;
    trip.state = part.found.state;
    trip.parts.push_back(std::move(part));
    return found;
  };
  // A stretch, or what's left of one, `metres` long, driven: its part, and on
  // from its end.
  const auto drive = [&](LaneGraph::Stretch stretch, float swung, float metres)
  {
    const float bend =
        stretch.curvature.empty() ? 0.0f : stretch.curvature.back();
    trip.laneMetres += metres;
    at = stretch.poses.back();
    hitch = swung;
    rolling =
        std::min({stretch.speed, q.speedCap, q.vehicle.speedAt(1, bend, 0.0f)});
    LaneTrip::Part part;
    part.stretch = std::move(stretch);
    part.hitch = swung;
    trip.parts.push_back(std::move(part));
    ++trip.stretches;
  };

  for (std::size_t s = 0; s < way->size(); ++s)
  {
    std::deque<LaneGraph::Stretch> pieces{(*way)[s]};
    Window kind = s == 0 ? Window::On : Window::Corner;
    int rounds = 0;

    while (!pieces.empty())
    {
      LaneGraph::Stretch piece = std::move(pieces.front());
      pieces.pop_front();

      if (!window({Goal{.pose = piece.poses.front()}},
                  kind == Window::On && request.reverseOn,
                  kind))
        return trip;

      kind = Window::Round;
      // The stretch as it's driven, checked whole by THE check of a laid way,
      // its trailer swung from where the window left it.
      const std::vector<float> along = alongOf(piece);
      const std::vector<Segment> steps = stepsOf(piece.poses, along);
      const std::optional<float> touch =
          q.space ? touchesAlong(q, piece.poses.front(), hitch, steps)
                  : std::nullopt;

      if (!touch)
      {
        const float swung = swungAlong(q.vehicle, hitch, steps, steps.size());
        drive(std::move(piece), swung, along.back());
        continue;
      }

      // It touches `touch` m on: it's driven up to a lead short of it, a
      // window takes it round back onto the lane a lead past it, where the rig
      // stands clear, and the rest is checked the same.
      const float lead = std::max(request.lanes.lead, 1.0f);
      std::size_t keep = 0;

      while (keep + 1 < along.size() && along[keep + 1] <= *touch - lead)
        ++keep;

      std::size_t resume = 0;

      for (std::size_t k = 0; k < along.size() && !resume; ++k)
        if (along[k] >= *touch + lead && k > keep &&
            !touches(q, piece.poses[k], 0.0f))
          resume = k;

      ++trip.rounds;

      if (keep > 0 && along[keep] >= request.lanes.least)
      {
        // A step per pose after the first: a lane's poses are evenly spaced,
        // none dropped.
        const float swung = swungAlong(q.vehicle, hitch, steps, keep);
        drive(slice(piece, 0, keep), swung, along[keep]);
      }

      if (resume > 0 && along.back() - along[resume] >= request.lanes.least &&
          ++rounds <= MOST_ROUNDS)
        pieces.push_front(slice(piece, resume, piece.poses.size() - 1));
    }
  }

  window(q.goals, request.reverseOff, Window::Off);
  return trip;
}

} // namespace sfs::nav::vehicle
