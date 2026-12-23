#include "behaviourChecks.h"

#include "engine/core/math/angles.h"
#include "engine/runtime/navigation/footprintCheck.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/shape.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicleParams.h"
#include "navBench.h"
#include "vehicle/wayChecks.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <queue>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace sfs;
using namespace sfs::nav;
using namespace sfs::nav::vehicle;
using wayChecks::Finding;
using wayChecks::findingOf;
using wayChecks::text;
using wayChecks::Verdict;

namespace navBench
{
namespace
{

/** Metres across a cell of the 2D reference way's grid. */
constexpr float DETOUR_CELL = 0.5f;
/** Metres round a trip's ends its 2D reference grid reaches. */
constexpr float DETOUR_MARGIN = 40.0f;
/** Metres a way's length may differ by for rounding. */
constexpr float LENGTH_ROUNDING = 0.05f;
/** Radians a way's turning may differ by for rounding. */
constexpr float LOOP_ROUNDING = 0.01f;

/** How far a shape reaches: the sphere round it, for the oracle's reject. */
struct Reach
{
  /** The sphere's centre. */
  glm::vec3 centre{0.0f};
  /** Its radius. */
  float radius = 0.0f;
};

/**
 * The radians a segment turns the vehicle by, every bend counted whichever
 * way it turns.
 * @param seg the segment
 * @return radians, at least 0
 */
float turnOf(const Segment& seg)
{
  if (seg.k0 * seg.k1 >= 0.0f)
    return 0.5f * seg.length * (std::abs(seg.k0) + std::abs(seg.k1));

  // The curvature crosses 0 along it: the two triangles either side.
  return 0.5f * seg.length * (seg.k0 * seg.k0 + seg.k1 * seg.k1) /
         std::abs(seg.k1 - seg.k0);
}

/**
 * The first shape a box overlaps, every shape tested whose sphere it could
 * reach.
 * @param shapes the shapes
 * @param reaches their spheres
 * @param box the box
 * @return the shape touched; none when the box is clear
 */
std::optional<Touch> firstTouch(std::span<const Shape> shapes,
                                std::span<const Reach> reaches,
                                const Obb& box)
{
  const float radius = glm::length(box.half);

  for (std::size_t i = 0; i < shapes.size(); ++i)
  {
    const float apart = radius + reaches[i].radius;

    if (glm::dot(box.centre - reaches[i].centre,
                 box.centre - reaches[i].centre) >= apart * apart)
      continue;

    if (const std::optional<float> depth = overlapDepth(box, shapes[i]))
      return Touch{
          .depth = *depth, .entity = shapes[i].entity, .part = shapes[i].part};
  }

  return std::nullopt;
}

/**
 * The spheres round some shapes.
 * @param shapes the shapes
 * @return a sphere a shape
 */
std::vector<Reach> reachesOf(std::span<const Shape> shapes)
{
  std::vector<Reach> out;
  out.reserve(shapes.size());

  for (const Shape& shape : shapes)
    out.push_back(
        {.centre = shape.centre, .radius = glm::length(obbOf(shape).half)});

  return out;
}

/**
 * How far two segments come to each other, by the closest points of their
 * lines clamped to the segments (Ericson, Real-Time Collision Detection,
 * 5.1.9).
 * @param p1 one segment's start
 * @param q1 its end
 * @param p2 the other's start
 * @param q2 its end
 * @return metres
 */
float segmentDistance(glm::vec3 p1, glm::vec3 q1, glm::vec3 p2, glm::vec3 q2)
{
  const glm::vec3 d1 = q1 - p1;
  const glm::vec3 d2 = q2 - p2;
  const glm::vec3 r = p1 - p2;
  const float a = glm::dot(d1, d1);
  const float e = glm::dot(d2, d2);
  const float f = glm::dot(d2, r);
  constexpr float TINY = 1e-12f;
  float s = 0.0f;
  float t = 0.0f;

  if (a <= TINY && e <= TINY)
    return glm::distance(p1, p2);

  if (a <= TINY)
    t = std::clamp(f / e, 0.0f, 1.0f);
  else
  {
    const float c = glm::dot(d1, r);

    if (e <= TINY)
      s = std::clamp(-c / a, 0.0f, 1.0f);
    else
    {
      const float b = glm::dot(d1, d2);
      const float denom = a * e - b * b;
      s = denom > TINY ? std::clamp((b * f - c * e) / denom, 0.0f, 1.0f) : 0.0f;
      t = (b * s + f) / e;

      if (t < 0.0f)
      {
        t = 0.0f;
        s = std::clamp(-c / a, 0.0f, 1.0f);
      }
      else if (t > 1.0f)
      {
        t = 1.0f;
        s = std::clamp((b - c) / a, 0.0f, 1.0f);
      }
    }
  }

  return glm::distance(p1 + d1 * s, p2 + d2 * t);
}

/**
 * Whether an upright disc of a radius, standing from the ground to a height
 * at a point, meets a shape: an upright capsule round that line against the
 * shape, exactly by its kind.
 * @param shape the shape
 * @param at where the disc stands
 * @param radius its radius
 * @param top metres up to its top
 * @return true when they meet
 */
bool discMeets(const Shape& shape, glm::vec2 at, float radius, float top)
{
  const glm::vec3 a{at, 0.0f};
  const glm::vec3 b{at, top};

  switch (shape.kind)
  {
  case ShapeKind::Box:
    return overlapDepth(obbOf(shape), a, b, radius).has_value();
  case ShapeKind::Sphere:
    return segmentDistance(a, b, shape.centre, shape.centre) <
           radius + shape.half.x;
  case ShapeKind::Capsule:
  {
    const glm::vec3 axis = shape.rotation * glm::vec3(0.0f, 0.0f, shape.half.z);
    return segmentDistance(a, b, shape.centre - axis, shape.centre + axis) <
           radius + shape.half.x;
  }
  }

  return false;
}

/**
 * The shortest way in 2D from a scenario's start to a pose round its solids,
 * for the rig's body half-width: an 8-connected grid search over cells a
 * disc of that radius at their middle keeps clear of every solid in the
 * body's height band, its path then pulled taut along clear lines of sight.
 * @param scenario the scenario
 * @param to where it ends
 * @return metres; 0 when the grid has no way
 */
float tautWay(const Scenario& scenario, Pose2 to)
{
  const glm::vec2 from = scenario.start.position;
  const glm::vec2 lo = glm::min(from, to.position) - DETOUR_MARGIN;
  const glm::vec2 hi = glm::max(from, to.position) + DETOUR_MARGIN;
  const int width = static_cast<int>(std::ceil((hi.x - lo.x) / DETOUR_CELL));
  const int height = static_cast<int>(std::ceil((hi.y - lo.y) / DETOUR_CELL));
  const VehicleModel& v = scenario.vehicle;
  const float half = v.boxes.empty() ? 0.0f : v.boxes.front().half;
  const float top = v.boxes.empty() ? 2.0f : v.boxes.front().top;
  std::vector<uint8_t> blocked(static_cast<std::size_t>(width) * height, 0);
  const auto centreOf = [&](int x, int y)
  { return lo + (glm::vec2(x, y) + 0.5f) * DETOUR_CELL; };

  for (const Shape& shape : *scenario.shapes)
  {
    if (shape.top <= 0.0f || shape.bottom >= top)
      continue;

    const float reach = glm::length(obbOf(shape).half) + half + DETOUR_CELL;
    const glm::ivec2 first =
        glm::max(glm::ivec2(glm::floor((glm::vec2(shape.centre) - reach - lo) /
                                       DETOUR_CELL)),
                 glm::ivec2(0));
    const glm::ivec2 last =
        glm::min(glm::ivec2(glm::floor((glm::vec2(shape.centre) + reach - lo) /
                                       DETOUR_CELL)),
                 glm::ivec2(width - 1, height - 1));

    for (int y = first.y; y <= last.y; ++y)
      for (int x = first.x; x <= last.x; ++x)
        if (discMeets(shape, centreOf(x, y), half, top))
          blocked[static_cast<std::size_t>(y) * width + x] = 1;
  }

  const auto cellOf = [&](glm::vec2 p)
  {
    const glm::ivec2 c =
        glm::clamp(glm::ivec2(glm::floor((p - lo) / DETOUR_CELL)),
                   glm::ivec2(0),
                   glm::ivec2(width - 1, height - 1));
    return c.y * width + c.x;
  };
  const int start = cellOf(from);
  const int goal = cellOf(to.position);
  blocked[static_cast<std::size_t>(start)] = 0;
  blocked[static_cast<std::size_t>(goal)] = 0;
  std::vector<float> cost(
      blocked.size(), std::numeric_limits<float>::infinity());
  std::vector<int> parent(blocked.size(), -1);
  using Open = std::pair<float, int>;
  std::priority_queue<Open, std::vector<Open>, std::greater<>> open;
  cost[static_cast<std::size_t>(start)] = 0.0f;
  open.push({0.0f, start});

  while (!open.empty())
  {
    const auto [g, at] = open.top();
    open.pop();

    if (at == goal)
      break;

    if (g > cost[static_cast<std::size_t>(at)])
      continue;

    const int ax = at % width;
    const int ay = at / width;

    for (int dy = -1; dy <= 1; ++dy)
      for (int dx = -1; dx <= 1; ++dx)
      {
        const int nx = ax + dx;
        const int ny = ay + dy;

        if ((dx == 0 && dy == 0) || nx < 0 || ny < 0 || nx >= width ||
            ny >= height)
          continue;

        const int next = ny * width + nx;

        if (blocked[static_cast<std::size_t>(next)])
          continue;

        const float step = (dx != 0 && dy != 0) ? std::sqrt(2.0f) : 1.0f;
        const float through = g + step * DETOUR_CELL;

        if (through >= cost[static_cast<std::size_t>(next)])
          continue;

        cost[static_cast<std::size_t>(next)] = through;
        parent[static_cast<std::size_t>(next)] = at;
        open.push({through, next});
      }
  }

  if (!std::isfinite(cost[static_cast<std::size_t>(goal)]))
    return 0.0f;

  std::vector<glm::vec2> points{to.position};

  for (int at = parent[static_cast<std::size_t>(goal)]; at >= 0 && at != start;
       at = parent[static_cast<std::size_t>(at)])
    points.push_back(centreOf(at % width, at / width));

  points.push_back(from);
  const auto sight = [&](glm::vec2 a, glm::vec2 b)
  {
    const int steps =
        static_cast<int>(std::ceil(4.0f * glm::distance(a, b) / DETOUR_CELL));

    for (int k = 1; k < steps; ++k)
      if (blocked[static_cast<std::size_t>(
              cellOf(a + (b - a) * (static_cast<float>(k) / steps)))])
        return false;

    return true;
  };
  float length = 0.0f;
  std::size_t i = 0;

  while (i + 1 < points.size())
  {
    std::size_t j = i + 1;

    while (j + 1 < points.size() && sight(points[i], points[j + 1]))
      ++j;

    length += glm::distance(points[i], points[j]);
    i = j;
  }

  return length;
}

/**
 * What a rig at a pose touches, the spheres round the shapes known.
 * @param shapes the shapes
 * @param reaches their spheres
 * @param vehicle the rig
 * @param pose where it stands
 * @param hitch its trailer's angle
 * @param keep metres added at each end and side of its boxes
 * @return the first shape touched; none when it stands clear
 */
std::optional<Touch> touchOf(std::span<const Shape> shapes,
                             std::span<const Reach> reaches,
                             const VehicleModel& vehicle,
                             Pose2 pose,
                             float hitch,
                             float keep)
{
  for (const Box3& box : vehicle.boxes)
    if (const std::optional<Touch> t =
            firstTouch(shapes, reaches, obbOf(box, pose, keep)))
      return t;

  if (!vehicle.trailer)
    return std::nullopt;

  const Pose2 towed = trailerPose(*vehicle.trailer, pose, hitch);

  for (const Box3& box : vehicle.trailer->boxes)
    if (const std::optional<Touch> t =
            firstTouch(shapes, reaches, obbOf(box, towed, keep)))
      return t;

  return std::nullopt;
}

/**
 * Whether a way stands clear by the oracle at every `step` along it, its boxes
 * exact as B-TOUCH takes them, its trailer swung as driven.
 * @param scenario the scenario, whose rig drives it from its start
 * @param reaches the world's shapes' reaches (reachesOf())
 * @param segments the way
 * @param step metres between the poses tested
 * @return true when it touches nothing
 */
bool clearLine(const Scenario& scenario,
               std::span<const Reach> reaches,
               std::span<const Segment> segments,
               float step)
{
  const VehicleModel& v = scenario.vehicle;
  VehiclePath line;
  line.start = scenario.start;
  line.startHitch = scenario.hitch;
  line.segments.assign(segments.begin(), segments.end());
  sample(line, step, v.trailer ? &*v.trailer : nullptr);
  const std::span<const Shape> shapes = *scenario.shapes;
  return std::none_of(
      line.points.begin(),
      line.points.end(),
      [&](const PathPoint& p) {
        return touchOf(shapes, reaches, v, p.pose, p.hitch, 0.0f).has_value();
      });
}

/**
 * The gentlest clear line from a scenario's start to a pose, as
 * detourReference() lays it.
 * @param scenario the scenario
 * @param reaches the world's shapes' reaches (reachesOf())
 * @param to where it ends
 * @param words which words it may be
 * @param level given the share of full lock it was laid at; 0 for none
 * @return its metres; 0 when no line is clear at any level
 */
float gentlestLine(const Scenario& scenario,
                   std::span<const Reach> reaches,
                   Pose2 to,
                   const Steering::Words& words,
                   float& level)
{
  const VehicleModel& v = scenario.vehicle;
  level = 0.0f;

  for (const float share : {0.25f, 0.5f, 1.0f})
  {
    const float kappa = share * v.maxCurvature();
    const float sigma =
        v.curvatureRate() / std::max(v.speedAt(1, kappa, 0.0f), 0.1f);
    std::vector<std::vector<Segment>> lines =
        Steering(kappa, sigma).paths(scenario.start, to, words);
    std::ranges::sort(
        lines,
        [](const std::vector<Segment>& a, const std::vector<Segment>& b)
        { return lengthOf(a) < lengthOf(b); });

    for (const std::vector<Segment>& line : lines)
    {
      if (!clearLine(scenario, reaches, line, DETOUR_STEP))
        continue;

      level = share;
      return lengthOf(line);
    }
  }

  return 0.0f;
}

} // namespace

float DetourReference::of(bool reverses) const
{
  return std::max(taut, reverses ? either : forward);
}

Finding checkArrival(const Scenario& scenario, const PlanResult& result)
{
  if (result.state != PlanState::Found || scenario.goals.empty())
    return findingOf("B-ARRIVE", Verdict::Pass, "no way to judge");

  const Pose2 end = result.path.end();
  std::size_t reached = 0;

  if (result.goal >= 0 &&
      static_cast<std::size_t>(result.goal) < scenario.goals.size())
    reached = static_cast<std::size_t>(result.goal);
  else
    for (std::size_t i = 1; i < scenario.goals.size(); ++i)
      if (glm::distance(scenario.goals[i].pose.position, end.position) <
          glm::distance(scenario.goals[reached].pose.position, end.position))
        reached = i;

  const Goal& goal = scenario.goals[reached];
  const float off = glm::distance(goal.pose.position, end.position);
  const float turned =
      std::abs(math::wrapAngle(goal.pose.heading - end.heading));
  const float at = result.path.length();

  if (off > ARRIVE_METRES || turned > ARRIVE_RADIANS)
    return findingOf("B-ARRIVE",
                     Verdict::Fail,
                     text("ends %.1f mm off its goal, facing %.4f rad off it",
                          1000.0f * off,
                          turned),
                     &result.path,
                     at);

  const float hitch = result.path.points.empty()
                          ? result.path.startHitch
                          : result.path.points.back().hitch;

  if (!goal.hitchOk(hitch))
    return findingOf("B-ARRIVE",
                     Verdict::Fail,
                     text("the trailer ends at %.3f rad, the goal asks %.3f "
                          "+- %.3f",
                          hitch,
                          goal.hitch.value_or(0.0f),
                          goal.hitchTolerance),
                     &result.path,
                     at);

  return findingOf("B-ARRIVE",
                   Verdict::Pass,
                   text("within %.2f mm and %.5f rad", 1000.0f * off, turned));
}

Finding checkCusps(const Scenario& scenario,
                   const PlanResult& result,
                   const std::optional<PlanResult>& forwardOnly)
{
  if (result.state != PlanState::Found)
    return findingOf("B-CUSP", Verdict::Pass, "no way to judge");

  const int cusps = wayChecks::cuspsOf(result.path.segments);

  if (cusps == 0)
    return findingOf("B-CUSP", Verdict::Pass, "no change of direction");

  float first = 0.0f;
  float s = 0.0f;
  int gear = 0;

  for (const Segment& seg : result.path.segments)
  {
    if (seg.length <= 0.0f)
      continue;

    if (gear != 0 && seg.gear != gear)
    {
      first = s;
      break;
    }

    gear = seg.gear;
    s += seg.length;
  }

  const std::string way =
      text("%d change(s) of direction, %.2f s", cusps, result.seconds);

  if (!scenario.vehicle.mayReverse)
    return findingOf("B-CUSP",
                     Verdict::Fail,
                     way + " for a rig that may only go forward",
                     &result.path,
                     first);

  if (!forwardOnly)
    return findingOf(
        "B-CUSP", Verdict::Unknown, way + "; forward only not planned");

  if (forwardOnly->state == PlanState::Blocked)
    return findingOf(
        "B-CUSP", Verdict::Pass, way + "; no way driven forward only");

  if (forwardOnly->state != PlanState::Found)
    return findingOf(
        "B-CUSP",
        Verdict::Unknown,
        way + "; forward only unsettled (" + forwardOnly->why + ")");

  if (forwardOnly->seconds <=
      (1.0f + FORWARD_LOSS) * result.seconds + SAME_SECONDS)
    return findingOf(
        "B-CUSP",
        Verdict::Fail,
        way + text(" where forward only takes %.2f s", forwardOnly->seconds),
        &result.path,
        first);

  return findingOf(
      "B-CUSP",
      Verdict::Pass,
      way + text("; forward only takes %.2f s", forwardOnly->seconds));
}

Finding checkDetour(const Scenario& scenario,
                    const PlanResult& result,
                    const DetourReference& reference)
{
  if (scenario.kind != Kind::OpenShort && scenario.kind != Kind::OpenLong)
    return findingOf("B-DETOUR", Verdict::Pass, "not open ground");

  if (result.state != PlanState::Found)
    return findingOf("B-DETOUR", Verdict::Pass, "no way to judge");

  const bool reverses = wayChecks::cuspsOf(result.path.segments) > 0;
  const float held = reference.of(reverses);

  if (held <= 0.0f)
    return findingOf("B-DETOUR", Verdict::Unknown, "no reference way");

  const float length = result.path.length();
  const float level = reverses ? reference.eitherLevel : reference.forwardLevel;
  const std::string shortest = reverses ? "Reeds-Shepp" : "Dubins";
  const std::string line =
      level > 0.0f
          ? text("the gentlest clear line, at %.0f%% lock,", 100.0f * level)
          : shortest;
  const std::string detail =
      text("%.1f m against a reference of %.1f m (2D %.1f m, %s %.1f m)",
           length,
           held,
           reference.taut,
           line.c_str(),
           reverses ? reference.either : reference.forward);

  if (length > DETOUR_SHARE * held + LENGTH_ROUNDING)
    return findingOf("B-DETOUR", Verdict::Fail, detail);

  return findingOf("B-DETOUR", Verdict::Pass, detail);
}

Finding checkGate(const PlanResult& result, const Finding& touch)
{
  if (result.state != PlanState::Found)
    return findingOf(
        "B-GATE",
        Verdict::Fail,
        text("not found: state %d, ", static_cast<int>(result.state)) +
            result.why);

  if (touch.verdict == Verdict::Fail)
    return findingOf("B-GATE", Verdict::Fail, "found, but " + touch.detail);

  return findingOf("B-GATE", Verdict::Pass, "through, clear");
}

Finding checkLock(const Scenario& scenario,
                  const PlanResult& result,
                  const std::optional<PlanResult>& halfLock)
{
  if (result.state != PlanState::Found)
    return findingOf("B-LOCK", Verdict::Pass, "no way to judge");

  const float lock = LOCK_SHARE * scenario.vehicle.maxCurvature();
  float at = -1.0f;
  float s = 0.0f;

  for (const Segment& seg : result.path.segments)
  {
    const float k0 = std::abs(seg.k0);
    const float k1 = std::abs(seg.k1);

    if (seg.length > 0.0f && std::max(k0, k1) >= lock)
    {
      // Where along the segment its curvature first comes to full lock.
      at = k0 >= lock ? s : s + seg.length * (lock - k0) / (k1 - k0);
      break;
    }

    s += std::max(seg.length, 0.0f);
  }

  if (at < 0.0f)
    return findingOf("B-LOCK", Verdict::Pass, "never at full lock");

  const float length = result.path.length();

  if (!halfLock)
    return findingOf(
        "B-LOCK", Verdict::Unknown, "full lock; half lock not planned");

  if (halfLock->state == PlanState::Blocked)
    return findingOf("B-LOCK", Verdict::Pass, "full lock; no way at half lock");

  if (halfLock->state != PlanState::Found)
    return findingOf("B-LOCK",
                     Verdict::Unknown,
                     "full lock; half lock unsettled (" + halfLock->why + ")");

  const float other = halfLock->path.length();
  const std::string detail =
      text("full lock %.1f m along a %.1f m way (%.1f s), the half-lock way "
           "%.1f m (%.1f s)",
           at,
           length,
           result.seconds,
           other,
           halfLock->seconds);

  if (other <= (1.0f + LOCK_GAIN) * length + LENGTH_ROUNDING)
    return findingOf("B-LOCK", Verdict::Fail, detail, &result.path, at);

  return findingOf("B-LOCK", Verdict::Pass, detail);
}

Finding checkLoops(const PlanResult& result)
{
  if (result.state != PlanState::Found)
    return findingOf("B-LOOP", Verdict::Pass, "no way to judge");

  float turned = 0.0f;

  for (const Segment& seg : result.path.segments)
    turned += turnOf(seg);

  const float asked = std::abs(
      math::wrapAngle(result.path.end().heading - result.path.start.heading));
  const std::string detail =
      text("turns %.2f rad all told, %.2f rad asked", turned, asked);

  if (turned > asked + TWO_PI + LOOP_ROUNDING)
    return findingOf("B-LOOP", Verdict::Fail, detail);

  return findingOf("B-LOOP", Verdict::Pass, detail);
}

Finding checkReverse(const Scenario& scenario,
                     const PlanResult& result,
                     const std::optional<PlanResult>& forwardOnly,
                     std::optional<float> backIn)
{
  if (result.state != PlanState::Found)
    return findingOf("B-REVERSE", Verdict::Pass, "no way to judge");

  const Reversing r = reversingOf(result.path);

  if (r.reversed <= 0.0f)
    return findingOf("B-REVERSE", Verdict::Pass, "never backs");

  const std::string way = text("backs %.1f m", r.reversed);

  if (!forwardOnly)
    return findingOf(
        "B-REVERSE", Verdict::Unknown, way + "; forward only not planned");

  if (forwardOnly->state == PlanState::Found &&
      forwardOnly->seconds <=
          (1.0f + FORWARD_LOSS) * result.seconds + SAME_SECONDS)
    return findingOf(
        "B-REVERSE",
        Verdict::Fail,
        way + text(" where forward only takes %.2f s against %.2f s",
                   forwardOnly->seconds,
                   result.seconds),
        &result.path,
        0.0f);

  const float span = spanOf(scenario.vehicle);

  if (r.firstBack >= 0.0f && r.forwardAfter > SWING_SPANS * span + 0.01f)
    return findingOf("B-REVERSE",
                     Verdict::Fail,
                     way + text(" and drives %.1f m forward after it first "
                                "backs, more than %.0f spans (%.1f m)",
                                r.forwardAfter,
                                SWING_SPANS,
                                SWING_SPANS * span),
                     &result.path,
                     r.firstBack);

  if (r.finalLeg <= 0.0f)
    return findingOf(
        "B-REVERSE", Verdict::Pass, way + ", coming to its end forward");

  if (!backIn)
    return findingOf(
        "B-REVERSE",
        Verdict::Pass,
        way + text(", its final leg %.1f m, shorter than any straight "
                   "backing-in that fits",
                   r.finalLeg));

  const std::string leg =
      way + text(", its final leg %.1f m against the shortest backing-in "
                 "that fits, %.0f m",
                 r.finalLeg,
                 *backIn);

  if (r.finalLeg > *backIn + BACK_IN_SPANS * span + 0.01f)
    return findingOf("B-REVERSE",
                     Verdict::Fail,
                     leg,
                     &result.path,
                     result.path.length() - r.finalLeg);

  return findingOf("B-REVERSE", Verdict::Pass, leg);
}

Finding checkSame(const PlanResult& first, const PlanResult& again)
{
  const auto same = [](float a, float b)
  { return std::bit_cast<uint32_t>(a) == std::bit_cast<uint32_t>(b); };

  if (first.state != again.state)
    return findingOf("B-SAME",
                     Verdict::Fail,
                     text("state %d, then %d",
                          static_cast<int>(first.state),
                          static_cast<int>(again.state)));

  const std::vector<Segment>& a = first.path.segments;
  const std::vector<Segment>& b = again.path.segments;

  if (a.size() != b.size())
    return findingOf("B-SAME",
                     Verdict::Fail,
                     text("%zu segments, then %zu", a.size(), b.size()));

  for (std::size_t i = 0; i < a.size(); ++i)
    if (a[i].gear != b[i].gear || !same(a[i].length, b[i].length) ||
        !same(a[i].k0, b[i].k0) || !same(a[i].k1, b[i].k1))
      return findingOf("B-SAME",
                       Verdict::Fail,
                       text("segment %zu differs: %.6f m at %.6f..%.6f, then "
                            "%.6f m at %.6f..%.6f",
                            i,
                            a[i].length,
                            a[i].k0,
                            a[i].k1,
                            b[i].length,
                            b[i].k0,
                            b[i].k1));

  if (!same(first.seconds, again.seconds) ||
      !same(first.path.startHitch, again.path.startHitch) ||
      first.path.start != again.path.start)
    return findingOf("B-SAME",
                     Verdict::Fail,
                     text("the same segments, but %.6f s, then %.6f s",
                          first.seconds,
                          again.seconds));

  return findingOf(
      "B-SAME", Verdict::Pass, text("the same %zu segments", a.size()));
}

Finding checkTouch(const Scenario& scenario, const VehiclePath& way)
{
  if (way.empty())
    return findingOf("B-TOUCH", Verdict::Pass, "no way to check");

  const VehicleModel& v = scenario.vehicle;
  VehiclePath fine;
  fine.start = way.start;
  fine.startHitch = way.startHitch;
  fine.segments = way.segments;
  sample(fine, ORACLE_STEP, v.trailer ? &*v.trailer : nullptr);
  const std::span<const Shape> shapes = *scenario.shapes;
  const std::vector<Reach> reaches = reachesOf(shapes);

  for (const PathPoint& p : fine.points)
  {
    const std::optional<Touch> touch =
        touchOf(shapes, reaches, v, p.pose, p.hitch, 0.0f);

    if (!touch)
      continue;

    return findingOf(
        "B-TOUCH",
        Verdict::Fail,
        text("touches entity %llu part %u by %.1f mm, %.2f m along",
             static_cast<unsigned long long>(touch->entity),
             touch->part,
             1000.0f * touch->depth,
             p.s),
        &way,
        p.s);
  }

  return findingOf(
      "B-TOUCH",
      Verdict::Pass,
      text(
          "clear at %zu poses along %.1f m", fine.points.size(), way.length()));
}

Finding checkWheel(const Scenario& scenario, const PlanResult& result)
{
  if (result.state != PlanState::Found)
    return findingOf("B-WHEEL", Verdict::Pass, "no way to judge");

  const float most = scenario.vehicle.maxCurvature();
  const Segment* last = nullptr;
  float s = 0.0f;

  for (const Segment& seg : result.path.segments)
  {
    if (seg.length <= 0.0f)
      continue;

    if (last && last->gear == seg.gear &&
        std::abs(last->k1 - seg.k0) > JUMP_SHARE * most)
      return findingOf("B-WHEEL",
                       Verdict::Fail,
                       text("the curvature jumps from %.3f to %.3f 1/m (full "
                            "lock %.3f)",
                            last->k1,
                            seg.k0,
                            most),
                       &result.path,
                       s);

    last = &seg;
    s += seg.length;
  }

  return findingOf("B-WHEEL", Verdict::Pass, "the curvature is continuous");
}

std::optional<Pose2>
backInFrom(const Scenario& scenario, std::size_t goal, float metres)
{
  if (goal >= scenario.goals.size() || !scenario.shapes)
    return std::nullopt;

  const Pose2 at = scenario.goals[goal].pose;
  const Pose2 from{
      at.position + metres * math::directionOf(at.heading), at.heading};
  Scenario straight = scenario;
  straight.start = from;
  straight.hitch = 0.0f;
  const Segment back{-1, metres, 0.0f, 0.0f};
  const std::vector<Reach> reaches = reachesOf(*scenario.shapes);

  if (!clearLine(
          straight, reaches, std::span<const Segment>(&back, 1), ORACLE_STEP))
    return std::nullopt;

  return from;
}

DetourReference detourReference(const Scenario& scenario)
{
  if (scenario.goals.empty() || !scenario.shapes)
    return {};

  const Pose2 to = scenario.goals.front().pose;
  const VehicleModel& v = scenario.vehicle;
  const float r = std::max(v.minRadius, 0.01f);
  const std::vector<Reach> reaches = reachesOf(*scenario.shapes);
  const bool backs = v.mayReverse && !v.trailer;
  DetourReference out{.taut = tautWay(scenario, to)};
  out.forward =
      gentlestLine(scenario,
                   reaches,
                   to,
                   {.cusps = false, .forward = true, .reverse = false},
                   out.forwardLevel);

  if (out.forwardLevel <= 0.0f)
    out.forward = dubinsLength(scenario.start, to, r);

  out.either = gentlestLine(scenario,
                            reaches,
                            to,
                            {.cusps = backs, .forward = true, .reverse = backs},
                            out.eitherLevel);

  if (out.eitherLevel <= 0.0f)
    out.either = backs ? reedsSheppLength(scenario.start, to, r) : out.forward;

  return out;
}

Scenario forwardOnlyOf(const Scenario& scenario)
{
  Scenario out = scenario;
  out.vehicle.mayReverse = false;
  return out;
}

Scenario forwardTo(const Scenario& scenario, Pose2 to)
{
  Scenario out = forwardOnlyOf(scenario);
  out.goals = {{.pose = to}};
  return out;
}

Scenario halfLockOf(const Scenario& scenario)
{
  Scenario out = scenario;
  out.vehicle.minRadius *= 2.0f;

  for (VehicleMode& mode : out.vehicle.modes)
    mode.minRadius *= 2.0f;

  return out;
}

bool holdsFullLock(const Scenario& scenario, const PlanResult& result)
{
  const float lock = LOCK_SHARE * scenario.vehicle.maxCurvature();
  return result.state == PlanState::Found &&
         std::any_of(result.path.segments.begin(),
                     result.path.segments.end(),
                     [&](const Segment& seg)
                     {
                       return seg.length > 0.0f &&
                              std::max(std::abs(seg.k0), std::abs(seg.k1)) >=
                                  lock;
                     });
}

Reversing reversingOf(const VehiclePath& path)
{
  Reversing out;
  float s = 0.0f;
  bool setOff = false;
  float leg = 0.0f;

  for (const Segment& seg : path.segments)
  {
    if (seg.length <= 0.0f)
      continue;

    if (seg.gear > 0)
    {
      setOff = true;
      leg = 0.0f;

      if (out.firstBack >= 0.0f)
        out.forwardAfter += seg.length;
    }

    if (seg.gear < 0)
    {
      out.reversed += seg.length;
      leg += seg.length;

      if (setOff && out.firstBack < 0.0f)
        out.firstBack = s;
    }

    s += seg.length;
  }

  out.finalLeg = leg;
  return out;
}

float spanOf(const VehicleModel& vehicle)
{
  const BoxBounds all = boundsOf(vehicle.boxes);
  float tail = std::max(0.0f, -all.back);

  if (vehicle.trailer)
  {
    const Towed& t = *vehicle.trailer;
    tail = std::max(
        tail,
        t.hitchBehind + t.drawbar - std::min(boundsOf(t.boxes).back, 0.0f));
  }

  return vehicle.minRadius + std::max(0.0f, all.front) + tail;
}

std::optional<Touch> touchAt(std::span<const Shape> shapes,
                             const VehicleModel& vehicle,
                             Pose2 pose,
                             float hitch,
                             float keep)
{
  const std::vector<Reach> reaches = reachesOf(shapes);
  return touchOf(shapes, reaches, vehicle, pose, hitch, keep);
}

} // namespace navBench
