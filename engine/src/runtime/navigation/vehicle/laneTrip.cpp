#include "engine/runtime/navigation/vehicle/laneTrip.h"

#include "engine/core/util/stopwatch.h"
#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/laneCost.h"
#include "engine/runtime/navigation/laneGraph.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/vehicle/fold.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/rig.h"
#include "engine/runtime/navigation/vehicle/speedProfile.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "obstacleHeuristic.h"

#include <glm/glm/common.hpp>
#include <glm/glm/exponential.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

/**
 * The least m/s a way off the lanes is timed at, so a vehicle authored with
 * no speed still has a finite time.
 */
constexpr float LEAST_SPEED = 0.1f;
/**
 * Turning radii round the stretch a Round window leaves the lane for that it
 * keeps within: along it past both ends, and to either side of it.
 */
constexpr float ROUND_RADII = 2.0f;
/**
 * Turning radii longer than the straight line that the off-lane 2D way a
 * trip's lanes are weighed against is first looked for.
 */
constexpr float FREE_PAD_RADII = 4.0f;
/** The eight neighbours of a cell, in cells. */
const std::array<glm::vec2, 8> AROUND{glm::vec2(1, 0),
                                      glm::vec2(1, 1),
                                      glm::vec2(0, 1),
                                      glm::vec2(-1, 1),
                                      glm::vec2(-1, 0),
                                      glm::vec2(-1, -1),
                                      glm::vec2(0, -1),
                                      glm::vec2(1, -1)};

/**
 * Newton steps the clothoid fit takes at most: from its first guess it
 * settles in a handful.
 */
constexpr int FIT_STEPS = 20;
/**
 * How far off its chord's line a fitted clothoid may end, as a share of its
 * length, and still be taken.
 */
constexpr float FIT_TOLERANCE = 1.0e-5f;

/**
 * How many times its first budget a window's search may grow to: a window is
 * short, so one that needs more has no way worth finding.
 */
constexpr uint32_t WINDOW_BUDGETS = 8;

/** Turning radii a way onto or off a lane takes along it, besides LEAD_ROOM. */
constexpr float LEAD_RADII = 1.6f;

/** Metres a way onto or off a lane takes along it, besides LEAD_RADII. */
constexpr float LEAD_ROOM = 4.0f;

/** A clothoid fit's integrals over its unit length (fresnel()). */
struct Fresnel
{
  /** The integral of cos(theta(t)). */
  float x = 0.0f;
  /** The integral of sin(theta(t)). */
  float y = 0.0f;
  /** y's derivative by the fit's unknown, A. */
  float dy = 0.0f;
};

/**
 * Poses a..b of a stretch, both in.
 * @param s the stretch
 * @param a the first pose's index
 * @param b the last's
 * @return the shorter stretch, its distances from its own first pose
 */
LaneTrip::Stretch
slice(const LaneTrip::Stretch& s, std::size_t a, std::size_t b)
{
  const auto first = static_cast<std::ptrdiff_t>(a);
  const auto last = static_cast<std::ptrdiff_t>(b + 1);
  LaneTrip::Stretch out{.speed = s.speed, .tags = s.tags};
  out.poses.assign(s.poses.begin() + first, s.poses.begin() + last);
  out.curvature.assign(s.curvature.begin() + first, s.curvature.begin() + last);
  out.along.reserve(b + 1 - a);

  for (std::size_t k = a; k <= b; ++k)
    out.along.push_back(s.along[k] - s.along[a]);

  return out;
}

/**
 * A stretch as drivenSteps() lays it: forward, each step its poses' distance
 * along apart. A game lays its route's points from the poses, and its
 * look-ahead checks them, the same way.
 * @param s the stretch
 * @return the steps
 */
std::vector<Segment> stepsOf(const LaneTrip::Stretch& s)
{
  return drivenSteps(s.poses, s.along, std::vector<int>(s.poses.size(), 1));
}

/**
 * A trailer's angle at the end of some steps, by THE motion model
 * (TrailerAlong), as the check of the steps had it.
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
    hitch = TrailerAlong(&*v.trailer, steps[k], hitch).end();

  return hitch;
}

/** A lane trip being planned: what it has so far, and where it's got to. */
class TripPlanner
{
public:
  using Window = LaneTripRequest::Window;

  /**
   * Starts a trip where its request has the vehicle.
   * @param request the trip
   */
  explicit TripPlanner(const LaneTripRequest& request)
      : m_at(request.plan.from), m_hitch(request.plan.hitch),
        m_request(request), m_rolling(request.plan.startSpeed)
  {
  }

  /**
   * Drives a stretch: a window onto it, then the stretch, leaving it round
   * whatever it touches by a Round window back onto it past that.
   * @param stretch the stretch
   * @param kind the window onto it: On for the first, Corner after
   * @return false when a window found no way, which ends the trip
   */
  bool drive(LaneTrip::Stretch stretch, Window kind)
  {
    const PlanRequest& q = m_request.plan;
    std::deque<LaneTrip::Stretch> pieces;
    pieces.push_back(std::move(stretch));
    int rounds = 0;

    while (!pieces.empty())
    {
      LaneTrip::Stretch piece = std::move(pieces.front());
      pieces.pop_front();

      if (!window({Goal{.pose = piece.poses.front()}},
                  kind == Window::On && m_request.reverseOn,
                  kind))
        return false;

      kind = Window::Round;
      // The stretch as it's driven, checked whole by THE check of a laid way,
      // its trailer swung from where the window left it.
      const std::vector<Segment> steps = stepsOf(piece);
      const std::optional<float> touch =
          touchesAlong(q, piece.poses.front(), m_hitch, steps);

      if (!touch)
      {
        const float swung = swungAlong(q.vehicle, m_hitch, steps, steps.size());
        const float metres = piece.along.back();
        driven(std::move(piece), swung, metres);
        continue;
      }

      const std::size_t resume = roundTouch(piece, steps, *touch);

      if (resume > 0 &&
          piece.along.back() - piece.along[resume] >= m_request.lanes.least &&
          ++rounds <= m_request.mostRounds)
        pieces.push_front(slice(piece, resume, piece.poses.size() - 1));
    }

    return true;
  }

  /**
   * The trip as planned so far.
   * @return the trip
   */
  LaneTrip& trip() { return m_trip; }

  /**
   * A window from where it is to some goals, where it is moved on to its end.
   * @param goals where it may go
   * @param reverse whether it may back up
   * @param kind which window it is
   * @return true when it's found
   */
  bool window(std::vector<Goal> goals, bool reverse, Window kind)
  {
    const PlanRequest& q = m_request.plan;
    PlanRequest r = q;
    r.from = m_at;
    r.hitch = m_hitch;
    r.startSpeed = m_rolling;
    r.goals = std::move(goals);

    if (m_request.windowCost)
      r.cost = m_request.windowCost;

    r.vehicle.mayReverse = q.vehicle.mayReverse && reverse;

    // Only the first window starts where the trip's way out was held to.
    if (!m_trip.parts.empty())
      r.startIn = nullptr;

    // Round what's too near the lane, it keeps to a zone round the stretch it
    // leaves the lane for, as a driver pulls out round a parked car and back
    // in, never off across the country.
    if (kind == Window::Round)
      r.cost = keptRound(r, m_at, r.goals.front().pose.position);

    LaneTrip::Part part;
    part.window = kind;
    part.to = r.goals.front().pose;
    const Stopwatch started;
    part.found = m_request.search ? m_request.search(r, kind) : planNow(r);
    m_trip.windowMs += started.milliseconds();
    const bool found = part.found.state == PlanState::Found;

    if (found && !part.found.path.empty())
    {
      m_at = part.found.path.end();
      m_hitch = part.found.path.points.back().hitch;
      m_rolling = 0.0f;
    }

    part.hitch = m_hitch;
    m_trip.state = part.found.state;
    m_trip.parts.push_back(std::move(part));
    return found;
  }

private:
  /**
   * The keep-in zone of a Round window (WindowCost): the stretch from where
   * it leaves the lane to where it's back on, ROUND_RADII turning radii past
   * both ends and to either side, the trip's own ground inside.
   * @param q the window's request
   * @param from where it leaves the lane
   * @param to where it's back on
   * @return the cost layer
   */
  static std::shared_ptr<const CostLayer>
  keptRound(const PlanRequest& q, Pose2 from, glm::vec2 to)
  {
    const float pad = ROUND_RADII * std::max(q.vehicle.minRadius, 1.0f);
    const glm::vec2 d = to - from.position;
    const float run = glm::length(d);
    const Pose2 frame{
        from.position, run > 1e-3f ? std::atan2(d.y, d.x) : from.heading};
    const float side = pad + q.vehicle.halfWidth();
    return std::make_shared<WindowCost>(
        q.cost, frame, glm::vec2(-pad, -side), glm::vec2(run + pad, side));
  }

  /**
   * A stretch, or what's left of one, `metres` long, driven: its part, and
   * on from its end at the most it may go there: the lane's speed and the
   * trip's cap, slowed for the lane's curvature as the speed profile slows.
   * A window, by contrast, ends standing, as every plan does.
   * @param stretch the stretch
   * @param swung the trailer's angle at its end
   * @param metres its length
   */
  void driven(LaneTrip::Stretch stretch, float swung, float metres)
  {
    const PlanRequest& q = m_request.plan;
    const float bend = stretch.curvature.back();
    m_trip.laneMetres += metres;
    m_at = stretch.poses.back();
    m_hitch = swung;
    m_rolling =
        std::min({stretch.speed, q.speedCap, q.vehicle.speedAt(1, bend, 0.0f)});
    LaneTrip::Part part;
    part.stretch = std::move(stretch);
    part.hitch = swung;
    m_trip.parts.push_back(std::move(part));
    ++m_trip.stretches;
  }

  /**
   * Where a stretch touches something `touch` metres on: it's driven up to a
   * lead short of it, and a window takes it round back onto the lane a lead
   * past it, where the rig stands clear.
   * @param piece the stretch
   * @param steps its steps, stepsOf()'s
   * @param touch metres along it to the touch
   * @return the pose it's back on the lane at; 0 for none
   */
  std::size_t roundTouch(const LaneTrip::Stretch& piece,
                         const std::vector<Segment>& steps,
                         float touch)
  {
    const PlanRequest& q = m_request.plan;
    const std::vector<float>& along = piece.along;
    const float lead = std::max(m_request.lanes.lead, 1.0f);
    std::size_t keep = 0;

    while (keep + 1 < along.size() && along[keep + 1] <= touch - lead)
      ++keep;

    std::size_t resume = 0;

    for (std::size_t k = keep + 1; k < along.size() && !resume; ++k)
      if (along[k] >= touch + lead && !touches(q, piece.poses[k], 0.0f))
        resume = k;

    ++m_trip.rounds;

    // A step a pose after the first: a stretch's poses are evenly spaced,
    // none dropped.
    if (keep > 0 && along[keep] >= m_request.lanes.least)
      driven(slice(piece, 0, keep),
             swungAlong(q.vehicle, m_hitch, steps, keep),
             along[keep]);

    return resume;
  }

  /** Where it's got to. */
  Pose2 m_at;
  /** The trailer's angle on its hitch there. */
  float m_hitch = 0.0f;
  /** The trip. */
  const LaneTripRequest& m_request;
  /**
   * How fast it's going there: getting on, as fast as the trip starts; after
   * a window, standing; after a stretch, as driven() has it.
   */
  float m_rolling = 0.0f;
  /** What it has so far. */
  LaneTrip m_trip;
};

/**
 * Adds what a window's plan cost to make to a trip's.
 * @param to the trip's
 * @param from the window's
 */
void add(PlanStats& to, const PlanStats& from)
{
  to.areas += from.areas;
  to.guidePoses += from.guidePoses;
  to.broadChecks += from.broadChecks;
  to.checkMs += from.checkMs;
  to.checks += from.checks;
  to.costCalls += from.costCalls;
  to.costMs += from.costMs;
  to.exactMs += from.exactMs;
  to.growMs += from.growMs;
  to.heuristicCells += from.heuristicCells;
  to.heuristicMs += from.heuristicMs;
  to.ms += from.ms;
  to.nodes += from.nodes;
  to.profileMs += from.profileMs;
  to.routeMs += from.routeMs;
  to.setupMs += from.setupMs;
  to.shotMs += from.shotMs;
  to.shots += from.shots;
  to.smoothMs += from.smoothMs;
  to.tableMs += from.tableMs;
}

/**
 * Joins a sampled way onto the end of another.
 * @param whole the way so far
 * @param next the way that goes on from its end
 */
void join(VehiclePath& whole, const VehiclePath& next)
{
  if (next.empty())
    return;

  const float before = whole.length();
  // Where they meet is one point, or two at a change of gear.
  const bool rollsOn = !whole.points.empty() &&
                       whole.points.back().gear == next.points.front().gear;
  whole.segments.insert(
      whole.segments.end(), next.segments.begin(), next.segments.end());
  whole.points.reserve(whole.points.size() + next.points.size());

  for (std::size_t k = rollsOn ? 1 : 0; k < next.points.size(); ++k)
  {
    whole.points.push_back(next.points[k]);
    whole.points.back().s += before;
  }
}

/**
 * A lane stretch as a sampled way, along the steps it was checked by, its
 * curvature the fitted line's.
 * @param s the stretch
 * @param hitch the trailer's angle where it starts
 * @param request the vehicle and how finely ways are sampled
 * @return the way
 */
VehiclePath
sampled(const LaneTrip::Stretch& s, float hitch, const PlanRequest& request)
{
  const std::optional<Towed>& trailer = request.vehicle.trailer;
  VehiclePath out;
  out.start = s.poses.front();
  out.startHitch = hitch;
  out.segments = stepsOf(s);
  sample(out, request.tunables.sampleStep, trailer ? &*trailer : nullptr);
  std::size_t k = 0;

  for (PathPoint& p : out.points)
  {
    while (k + 2 < s.along.size() && s.along[k + 1] < p.s)
      ++k;

    const float run = s.along[k + 1] - s.along[k];
    const float t =
        run > 0.0f ? glm::clamp((p.s - s.along[k]) / run, 0.0f, 1.0f) : 0.0f;
    p.curvature = glm::mix(s.curvature[k], s.curvature[k + 1], t);
  }

  return out;
}

/**
 * The integrals a G1 clothoid fit solves (Bertolazzi and Frego 2015): over
 * t in 0..1 of cos and sin of theta(t) = A t^2 + (delta - A) t + phi0, and of
 * (t^2 - t) cos(theta(t)), the derivative of the sine's by A. By 3-point
 * Gauss-Legendre over pieces the angle turns little in.
 * @param a A
 * @param delta the turn from the start's angle to the end's
 * @param phi0 the start's angle to the chord
 * @return the integrals
 */
Fresnel fresnel(float a, float delta, float phi0)
{
  // The outer Gauss nodes' offset from a piece's middle, as a share of the
  // piece: sqrt(3/5) / 2.
  constexpr float NODE = 0.38729833f;
  constexpr float WEIGHTS[3] = {5.0f / 18.0f, 8.0f / 18.0f, 5.0f / 18.0f};
  const int pieces = 2 + static_cast<int>(std::min(
                             4.0f * (std::abs(a) + std::abs(delta)), 200.0f));
  const float h = 1.0f / static_cast<float>(pieces);
  Fresnel out;

  for (int i = 0; i < pieces; ++i)
  {
    const float m = (static_cast<float>(i) + 0.5f) * h;

    for (int k = 0; k < 3; ++k)
    {
      const float t = m + static_cast<float>(k - 1) * NODE * h;
      const float theta = a * t * t + (delta - a) * t + phi0;
      const float w = WEIGHTS[k] * h;
      out.x += w * std::cos(theta);
      out.y += w * std::sin(theta);
      out.dy += w * (t * t - t) * std::cos(theta);
    }
  }

  return out;
}

/**
 * The clothoid from one pose to another (G1 Hermite interpolation,
 * Bertolazzi and Frego 2015): its curvature going linearly from k0 to k1.
 * @param from where it starts and its heading there
 * @param to where it ends and its heading there
 * @return the segment, forward; nothing when the two can't be joined so
 */
std::optional<Segment> clothoidBetween(Pose2 from, Pose2 to)
{
  const glm::vec2 d = to.position - from.position;
  const float r = glm::length(d);

  if (r < 1.0e-6f)
    return std::nullopt;

  const float chord = std::atan2(d.y, d.x);
  const float phi0 = math::wrapAngle(from.heading - chord);
  const float phi1 = math::wrapAngle(to.heading - chord);
  const float delta = phi1 - phi0;
  float a = 3.0f * (phi0 + phi1);
  Fresnel f = fresnel(a, delta, phi0);

  for (int k = 0; k < FIT_STEPS && std::abs(f.y) > FIT_TOLERANCE; ++k)
  {
    if (std::abs(f.dy) < 1.0e-12f)
      return std::nullopt;

    a -= f.y / f.dy;
    f = fresnel(a, delta, phi0);
  }

  if (std::abs(f.y) > FIT_TOLERANCE || f.x <= 0.0f)
    return std::nullopt;

  const float length = r / f.x;
  return Segment{.gear = 1,
                 .length = length,
                 .k0 = (delta - a) / length,
                 .k1 = (delta + a) / length};
}

/**
 * Where the circle through three points heads at one of them, going from
 * the first to the last; along the line through them when they're in line.
 * @param a the first point
 * @param b the middle one
 * @param c the last
 * @param at the one of them it's wanted at
 * @return radians
 */
float circleHeading(glm::vec2 a, glm::vec2 b, glm::vec2 c, glm::vec2 at)
{
  const glm::vec2 u = a - b;
  const glm::vec2 v = c - b;
  const float det = 2.0f * (u.x * v.y - u.y * v.x);
  const float scale = glm::length(u) * glm::length(v);

  if (std::abs(det) <= 1.0e-6f * scale)
  {
    const glm::vec2 way = c - a;
    return std::atan2(way.y, way.x);
  }

  // The centre from b, and the way round it the points go.
  const float uu = glm::dot(u, u);
  const float vv = glm::dot(v, v);
  const glm::vec2 centre{
      (uu * v.y - vv * u.y) / det, (vv * u.x - uu * v.x) / det};
  const glm::vec2 out = (at - b) - centre;
  // det is twice the cross of b - a and c - b, flipped: below 0 the points
  // go anticlockwise.
  const glm::vec2 way = det < 0.0f ? math::leftOf(out) : -math::leftOf(out);
  return std::atan2(way.y, way.x);
}

/**
 * A lane stretch's line fitted with clothoids, as it's driven: through each
 * of its points (those a tenth of a step apart or more) at the heading of
 * the circle through it and its neighbours, sampled every `step` metres over
 * the part of it driven. Where two points can't be joined by a clothoid, a
 * straight joins them.
 * @param s the stretch
 * @param step metres between its poses
 * @return the stretch as it's driven; no poses for a line of no length
 */
LaneTrip::Stretch fitted(const LaneGraph::Stretch& s, float step)
{
  LaneTrip::Stretch out{.speed = s.speed, .tags = s.tags};
  std::vector<glm::vec2> points;
  points.reserve(s.line.size());

  for (std::size_t k = 0; k < s.line.size(); ++k)
  {
    if (points.empty() ||
        glm::distance(points.back(), s.line[k]) >= 0.1f * step)
    {
      points.push_back(s.line[k]);
      continue;
    }

    // Its end is kept where it is.
    if (k + 1 == s.line.size() && points.size() > 1)
      points.back() = s.line[k];
  }

  const std::size_t n = points.size();

  if (n < 2)
    return out;

  std::vector<Pose2> at(n);

  for (std::size_t k = 0; k < n; ++k)
  {
    // The middle point of the three the circle's taken through.
    const std::size_t m =
        std::clamp<std::size_t>(k, 1, std::max<std::size_t>(n - 2, 1));
    at[k].position = points[k];
    at[k].heading =
        n == 2
            ? std::atan2(points[1].y - points[0].y, points[1].x - points[0].x)
            : circleHeading(points[m - 1], points[m], points[m + 1], points[k]);
  }

  // Sampled from s.from to s.to along the fitted line, every step and at the
  // end.
  float start = 0.0f;
  float next = s.from;
  const auto add = [&](const Pose2& from, const Segment& seg, float along)
  {
    const float ds = along - start;
    const Pose2 pose = advance(from, seg, ds);
    out.poses.push_back({pose.position, math::wrapAngle(pose.heading)});
    out.curvature.push_back(seg.length > 0.0f
                                ? seg.k0 + (seg.k1 - seg.k0) * ds / seg.length
                                : seg.k0);
    out.along.push_back(along - s.from);
  };

  for (std::size_t k = 0; k + 1 < n && next <= s.to; ++k)
  {
    Pose2 from = at[k];
    std::optional<Segment> seg = clothoidBetween(at[k], at[k + 1]);

    if (!seg)
    {
      const glm::vec2 d = points[k + 1] - points[k];
      from.heading = std::atan2(d.y, d.x);
      seg = Segment{.gear = 1, .length = glm::length(d)};
    }

    const float end = k + 2 == n ? s.to : std::min(start + seg->length, s.to);

    for (; next < end; next += step)
      add(from, *seg, next);

    if (end == s.to)
    {
      add(from, *seg, s.to);
      break;
    }

    start += seg->length;
  }

  return out;
}

/**
 * The box round the ellipse every way between two points no longer than some
 * metres keeps within.
 * @param from one point
 * @param to the other
 * @param metres the longest way, at least the straight one
 * @return the box
 */
Rect withinReach(glm::vec2 from, glm::vec2 to, float metres)
{
  const float apart = glm::distance(from, to);
  const glm::vec2 way =
      apart > 0.0f ? (to - from) / apart : glm::vec2(1.0f, 0.0f);
  const glm::vec2 squared = way * way;
  // Along the line between them it's half the metres long, and narrower
  // across it.
  const float along = 0.25f * metres * metres;
  const float across = glm::max(along - 0.25f * apart * apart, 0.0f);
  const glm::vec2 half =
      glm::sqrt(along * squared + across * (glm::vec2(1.0f) - squared));
  const glm::vec2 middle = 0.5f * (from + to);
  return {middle - half, middle + half};
}

/**
 * How long the 2D way to a request's first goal is over its costmap, the
 * obstacle heuristic's (Silver's), read off its cost field by steepest descent
 * from the start.
 * @param rig the request's rig
 * @param q the request
 * @param touching whether it starts touching something
 * @param area the ground looked at
 * @return metres; infinite when none gets there within the area
 */
float freeMetres(const RigCheck& rig,
                 const PlanRequest& q,
                 bool touching,
                 const Rect& area)
{
  const Pose2 goal = q.goals.front().pose;
  const glm::vec2 from = q.from.position;
  const glm::vec2 to = goal.position;
  const float cell = std::max(q.tunables.heuristicCell, 0.1f);
  ObstacleHeuristic field;
  field.reset(
      rig, area, cell, std::span<const Pose2>(&goal, 1), from, touching);
  float here = field.at(from);

  if (!std::isfinite(here))
    return FOREVER;

  // Down the cost field a cell at a time, to the neighbour it falls most to,
  // until it's in the goal's cell or falls no further.
  const glm::vec2 cells = (area.hi - area.lo) / cell;
  const std::size_t most =
      4 * static_cast<std::size_t>(std::max(cells.x, cells.y));
  glm::vec2 at = from;
  float metres = 0.0f;

  for (std::size_t i = 0; i < most && glm::distance(at, to) > 1.5f * cell; ++i)
  {
    glm::vec2 next = at;
    float lowest = here;

    for (const glm::vec2& d : AROUND)
    {
      const glm::vec2 p = at + d * cell;
      const float there = field.at(p);

      if (there < lowest)
      {
        lowest = there;
        next = p;
      }
    }

    if (next == at)
      break;

    metres += glm::distance(at, next);
    at = next;
    here = lowest;
  }

  return metres + glm::distance(at, to);
}

/**
 * The seconds a trip takes off the lanes, its lanes are weighed against: the
 * length of the 2D way there, at LaneGraph::Options::offSpeed. It's looked for
 * near the straight line first, then over wider ground till one is found that
 * none outside could be shorter than, or till any further out would take as
 * long as the lanes.
 * @param request the trip
 * @param byLanes the seconds it takes by the lanes
 * @return seconds; infinite when no 2D way as quick as the lanes gets there
 */
float freeSecondsOf(const LaneTripRequest& request, float byLanes)
{
  const PlanRequest& q = request.plan;
  const RigCheck rig(q);
  const bool touching = rig.touches(q.from, q.hitch).has_value();
  const glm::vec2 from = q.from.position;
  const glm::vec2 to = q.goals.front().pose.position;
  const float speed = std::max(request.lanes.offSpeed, LEAST_SPEED);
  const float pad = FREE_PAD_RADII * std::max(rig.minRadius, 1.0f);
  const float longest = byLanes * speed;
  // Room for its body, and for the cells its two ends are in.
  const float edge = rig.inscribed + 2.0f * q.tunables.heuristicCell;

  for (float reach = glm::distance(from, to) + pad;; reach *= 1.5f)
  {
    reach = std::min(reach, longest);
    Rect area = withinReach(from, to, reach);
    area.lo -= edge;
    area.hi += edge;
    const float metres = freeMetres(rig, q, touching, area);

    if (metres <= reach || reach >= longest)
      return metres / speed;
  }
}

} // namespace

std::optional<LaneTrip> planLaneTrip(const LaneGraph& graph,
                                     const LaneTripRequest& request)
{
  using Window = LaneTripRequest::Window;
  const PlanRequest& q = request.plan;

  if (q.goals.empty())
    return std::nullopt;

  // A corner at the junction of two lanes is priced as the vehicle drives
  // it: round an arc of the trip's radius at the speed that allows, slowing
  // to it from the lane it comes off and getting up again onto the next,
  // over driving the lanes' lines it cuts across.
  const VehicleModel& v = q.vehicle;
  const LaneGraph::Options& lanes = request.lanes;
  const float radius = std::max(lanes.radius, 0.1f);
  const float corner = std::max(
      std::min(v.speedAt(1, 1.0f / radius, 0.0f), q.speedCap), LEAST_SPEED);
  const auto turnSeconds = [&](float turn, float in, float out)
  {
    const float cut =
        radius * std::tan(0.5f * std::min(turn, lanes.cutTurnMost));
    float seconds = radius * turn / corner - cut / in - cut / out;

    if (in > corner)
    {
      float speed = in;
      seconds += v.speedChangeSeconds(corner, radius * turn, speed);
    }

    return seconds + v.pullAwaySeconds(out, corner);
  };

  const Stopwatch start;
  const std::optional<std::vector<LaneGraph::Stretch>> way = graph.route(
      q.from.position,
      q.goals.front().pose.position,
      lanes,
      [&](float byLanes) { return freeSecondsOf(request, byLanes); },
      turnSeconds);
  TripPlanner planner(request);
  planner.trip().graphMs = start.milliseconds();

  if (!way)
    return std::nullopt;

  Window onto = Window::On;

  for (const LaneGraph::Stretch& lane : *way)
  {
    LaneTrip::Stretch stretch = fitted(lane, std::max(request.step, 0.05f));

    if (stretch.poses.size() < 2)
      continue;

    if (!planner.drive(std::move(stretch), onto))
      return std::move(planner.trip());

    onto = Window::Corner;
  }

  planner.window(q.goals, request.reverseOff, Window::Off);
  return std::move(planner.trip());
}

PlanResult planByLanes(const std::shared_ptr<const LaneGraph>& graph,
                       const PlanRequest& request,
                       float laneSpeed)
{
  PlanResult out;

  // A region has no one place to weigh the lanes for.
  if (!graph || request.goals.empty() || request.goalTest)
    return out;

  const VehicleModel& vehicle = request.vehicle;
  LaneTripRequest trip;
  trip.plan = request;
  trip.reverseOff = true;
  trip.reverseOn = true;
  trip.lanes.offSpeed = glm::min(vehicle.topSpeed, request.speedCap);
  trip.lanes.radius = glm::max(vehicle.minRadius, heldRadius(vehicle));
  trip.lanes.lead = LEAD_RADII * trip.lanes.radius + LEAD_ROOM;

  // What it tows needs its own length to swing in line behind it.
  if (vehicle.trailer)
    trip.lanes.lead += vehicle.trailer->hitchBehind + vehicle.trailer->drawbar;

  // Joined from anywhere: whether they're worth it is weighed by the time.
  trip.lanes.reach = FOREVER;
  trip.lanes.topSpeed = glm::min(laneSpeed, request.speedCap);

  const auto lanes = std::make_shared<const LaneCost>(
      graph, trip.lanes.offSpeed, trip.lanes.topSpeed, LaneCost::Prices{});
  trip.windowCost = lanes;

  if (request.cost)
    trip.windowCost = std::make_shared<const CombinedCost>(
        std::vector<std::shared_ptr<const CostLayer>>{request.cost, lanes});

  // What's kept between plans is the whole way's, never a window's.
  trip.plan.budgetCap = static_cast<uint32_t>(glm::min<uint64_t>(
      uint64_t{WINDOW_BUDGETS} * request.nodeBudget, request.budgetCap));
  trip.plan.heuristicKeep = nullptr;
  trip.plan.resumeKey = 0;

  const std::optional<LaneTrip> planned = planLaneTrip(*graph, trip);

  if (!planned || planned->stretches == 0)
    return out;

  if (planned->state != PlanState::Found)
  {
    out.stats.lanesFailed = true;
    return out;
  }

  out.path.start = request.from;
  out.path.startHitch = request.hitch;
  float hitch = request.hitch;
  // The most it goes at each point.
  std::vector<float> limits;

  for (const LaneTrip::Part& part : planned->parts)
  {
    if (part.window)
    {
      join(out.path, part.found.path);
      out.cost += part.found.cost;
      out.goal = part.found.goal;
      add(out.stats, part.found.stats);

      for (std::size_t k = limits.size(); k < out.path.points.size(); ++k)
      {
        const int lane = graph->laneUnder(out.path.points[k].pose.position);
        const float along =
            lane < 0
                ? 0.0f
                : glm::min(graph->lanes()[static_cast<std::size_t>(lane)].speed,
                           laneSpeed);
        limits.push_back(glm::max(along, vehicle.topSpeed));
      }
    }
    else
    {
      join(out.path, sampled(part.stretch, hitch, request));
      limits.resize(
          out.path.points.size(), glm::min(part.stretch.speed, laneSpeed));
    }

    hitch = part.hitch;
  }

  // The first window's way out is the trip's.
  out.startIn = planned->parts.front().found.startIn;
  VehicleModel onLanes = vehicle;
  onLanes.topSpeed = glm::max(laneSpeed, vehicle.topSpeed);
  profile(out.path,
          onLanes,
          request.speedCap,
          glm::max(request.startSpeed, 0.0f),
          &limits);
  out.seconds = out.path.duration();
  out.state = PlanState::Found;
  out.stats.laneMetres = planned->laneMetres;
  out.stats.routeMs += planned->graphMs;
  return out;
}

} // namespace sfs::nav::vehicle
