#include "engine/runtime/navigation/footprintCheck.h"

#include "engine/core/util/stopwatch.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/ground.h"
#include "engine/runtime/navigation/shape.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/matrix_float3x3.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace sfs::nav
{
namespace
{

/** The mask naming every box. */
constexpr uint64_t EVERY_BOX = ~uint64_t{0};

/** Metres a box is at least thick, as an engine collider's box is. */
constexpr float LEAST_HALF_HEIGHT = 0.005f;

/** The most cover discs one box is given; a longer box's discs are wider. */
constexpr int MOST_DISCS = 64;

/**
 * The shortest a cross product of two unit edge directions is taken as an
 * axis at: the sine of about a hundredth of a degree.
 */
constexpr float PARALLEL = 2.0e-4f;

/**
 * Calls `f` with each box a mask names.
 * @param count how many boxes there are
 * @param boxes the mask, every bit past the 64th standing for the rest
 * @param f a bool(std::size_t) returning false to stop
 */
template <typename F>
void forBoxes(std::size_t count, uint64_t boxes, F&& f)
{
  for (std::size_t i = 0; i < count; ++i)
  {
    const bool named = i >= 64 ? boxes == EVERY_BOX : ((boxes >> i) & 1u) != 0;

    if (named && !f(i))
      return;
  }
}

/**
 * The box round a box's footprint on the ground.
 * @param box the box
 * @return its bounds
 */
Rect groundBoundsOf(const Obb& box)
{
  const glm::vec2 reach{box.half.x * std::abs(box.axes[0].x) +
                            box.half.y * std::abs(box.axes[1].x) +
                            box.half.z * std::abs(box.axes[2].x),
                        box.half.x * std::abs(box.axes[0].y) +
                            box.half.y * std::abs(box.axes[1].y) +
                            box.half.z * std::abs(box.axes[2].y)};
  const glm::vec2 middle(box.centre);
  return {middle - reach, middle + reach};
}

/**
 * Whether a solid is left out.
 * @param ignore the entities left out
 * @param entity the solid's entity
 * @return true when it's among them
 */
bool ignored(std::span<const uint64_t> ignore, uint64_t entity)
{
  return std::find(ignore.begin(), ignore.end(), entity) != ignore.end();
}

/**
 * A point in a box's own frame: its distances along the box's axes from its
 * middle.
 * @param box the box
 * @param point the point in the world
 * @return the point in the box's frame
 */
glm::vec3 localOf(const Obb& box, glm::vec3 point)
{
  const glm::vec3 p = point - box.centre;
  return {glm::dot(p, box.axes[0]),
          glm::dot(p, box.axes[1]),
          glm::dot(p, box.axes[2])};
}

/**
 * How far a box reaches along a unit direction from its middle.
 * @param box the box
 * @param n the direction
 * @return metres
 */
float radiusAlong(const Obb& box, glm::vec3 n)
{
  return box.half.x * std::abs(glm::dot(box.axes[0], n)) +
         box.half.y * std::abs(glm::dot(box.axes[1], n)) +
         box.half.z * std::abs(glm::dot(box.axes[2], n));
}

/**
 * How far a shape reaches from its middle at most: the sphere round it.
 * @param shape the shape
 * @return metres
 */
float sphereRound(const Shape& shape)
{
  switch (shape.kind)
  {
  case ShapeKind::Box:
    return glm::length(shape.half);
  case ShapeKind::Sphere:
    return shape.half.x;
  case ShapeKind::Capsule:
    return shape.half.x + shape.half.z;
  }

  return 0.0f;
}

/**
 * The squared distance from a box to a point in the box's own frame.
 * @param half the box's half sizes
 * @param local the point in its frame
 * @return square metres
 */
float squaredOutside(glm::vec3 half, glm::vec3 local)
{
  const glm::vec3 out = glm::max(glm::abs(local) - half, glm::vec3(0.0f));
  return glm::dot(out, out);
}

/**
 * Whether a box overlaps a shape, by the exact test, after the spheres round
 * the two have been seen to meet. Counted into this thread's checkStats().
 * @param box the box
 * @param boxReach the box's half diagonal
 * @param shape the shape
 * @return the depth; none when they're apart
 */
std::optional<float>
testedDepth(const Obb& box, float boxReach, const Shape& shape)
{
  const glm::vec3 apart = shape.centre - box.centre;
  const float most = boxReach + sphereRound(shape);

  if (glm::dot(apart, apart) >= most * most)
    return std::nullopt;

  ++checkStats().exact;
  return overlapDepth(box, shape);
}

} // namespace

float broadClearance(const CheckBody& body,
                     Pose2 pose,
                     float lean,
                     float swell,
                     const Obstacles& obstacles)
{
  if (!obstacles.map && (!obstacles.overlay || obstacles.overlay->empty()))
    return std::numeric_limits<float>::infinity();

  const Frame2 frame = frameOf(pose.heading);
  float least = std::numeric_limits<float>::infinity();

  for (const CoverDisc& disc : body.discs)
  {
    const glm::vec2 at = toWorld(pose.position, frame, disc.centre);
    float d = DISTANCE_MOST;

    if (obstacles.map)
      d = std::min(obstacles.map->clearance(at),
                   obstacles.map->overheadClearance(at, body.top + lean));

    if (obstacles.overlay && !obstacles.overlay->empty())
      d = std::min(d, obstacles.overlay->distance(at, std::max(d, 0.0f)));

    least = std::min(least, d - disc.radius - lean - swell);
  }

  return least;
}

CheckBody checkBodyOf(std::span<const Box3> boxes, float grow)
{
  CheckBody body;
  body.span = boundsOf(boxes);
  body.boxes.reserve(boxes.size());
  glm::vec2 lo{std::numeric_limits<float>::infinity()};
  glm::vec2 hi{-std::numeric_limits<float>::infinity()};

  for (std::size_t i = 0; i < boxes.size(); ++i)
  {
    Box3 b = boxes[i];
    b.back -= grow;
    b.front += grow;
    b.half = std::max(b.half + grow, 0.0f);
    body.boxes.push_back(b);
    body.top = std::max(body.top, b.top);
    body.height = std::max({body.height, std::abs(b.top), std::abs(b.bottom)});

    for (const float x : {b.back, b.front})
      for (const float y : {b.shift - b.half, b.shift + b.half})
        body.reach = std::max(body.reach, glm::length(glm::vec2(x, y)));

    // Discs down the box's middle line, each round its stretch of the box, so
    // spaced that their sides sag no more than COVER_SAG inside the box's.
    const float length = std::max(b.front - b.back, 0.0f);
    const float side = std::max(b.half, 1.0e-3f);
    const float spacing =
        2.0f * std::sqrt((side + COVER_SAG) * (side + COVER_SAG) - side * side);
    const int n = std::clamp(
        static_cast<int>(std::ceil(length / spacing)), 1, MOST_DISCS);
    const float stretch = length / static_cast<float>(n);
    const float radius = std::sqrt(side * side + 0.25f * stretch * stretch);

    for (int k = 0; k < n; ++k)
    {
      const glm::vec2 centre{
          b.back + (static_cast<float>(k) + 0.5f) * stretch, b.shift};
      body.discs.push_back({.centre = centre,
                            .box = static_cast<uint32_t>(i),
                            .radius = radius});
      lo = glm::min(lo, centre);
      hi = glm::max(hi, centre);
    }
  }

  if (body.discs.empty())
    return body;

  body.coverCentre = 0.5f * (lo + hi);

  for (const CoverDisc& disc : body.discs)
    body.coverRadius =
        std::max(body.coverRadius,
                 glm::length(disc.centre - body.coverCentre) + disc.radius);

  return body;
}

float distanceTo(const Obb& box, glm::vec3 point)
{
  return std::sqrt(squaredOutside(box.half, localOf(box, point)));
}

float distanceTo(const Obb& box, glm::vec3 a, glm::vec3 b)
{
  const glm::vec3 from = localOf(box, a);
  const glm::vec3 along = localOf(box, b) - from;
  // Along the segment each axis's distance outside the box is 0 or linear in
  // t, changing where the segment crosses one of the box's face planes; so
  // between those crossings the squared distance is one quadratic, whose
  // least is at its vertex or an end.
  std::array<float, 8> breaks{0.0f, 1.0f};
  std::size_t count = 2;

  for (int i = 0; i < 3; ++i)
  {
    if (std::abs(along[i]) < 1.0e-12f)
      continue;

    for (const float face : {-box.half[i], box.half[i]})
    {
      const float t = (face - from[i]) / along[i];

      if (t > 0.0f && t < 1.0f)
        breaks[count++] = t;
    }
  }

  // An insertion sort: there are at most eight.
  for (std::size_t i = 1; i < count; ++i)
    for (std::size_t k = i; k > 0 && breaks[k - 1] > breaks[k]; --k)
      std::swap(breaks[k - 1], breaks[k]);

  float best = std::numeric_limits<float>::infinity();

  for (std::size_t k = 0; k + 1 < count; ++k)
  {
    const float t0 = breaks[k];
    const float t1 = breaks[k + 1];
    const float middle = 0.5f * (t0 + t1);
    float squares = 0.0f;
    float cross = 0.0f;

    for (int i = 0; i < 3; ++i)
    {
      const float p = from[i] + middle * along[i];

      if (p > box.half[i])
      {
        squares += along[i] * along[i];
        cross += (from[i] - box.half[i]) * along[i];
      }
      else if (p < -box.half[i])
      {
        squares += along[i] * along[i];
        cross += (from[i] + box.half[i]) * along[i];
      }
    }

    const float t = squares > 0.0f ? std::clamp(-cross / squares, t0, t1) : t0;
    best = std::min(best, squaredOutside(box.half, from + t * along));
  }

  return std::sqrt(best);
}

std::optional<Hit> exactHit(const CheckBody& body,
                            uint64_t boxes,
                            const Stance& stance,
                            glm::vec2 swell,
                            const Obstacles& obstacles)
{
  std::optional<Hit> hit;
  forBoxes(body.boxes.size(),
           boxes,
           [&](std::size_t i)
           {
             const Obb box = obbOf(body.boxes[i], stance, swell);
             const float reach = glm::length(box.half);
             const Rect area = groundBoundsOf(box);
             const auto test = [&](uint32_t, const Shape& shape)
             {
               if (hit || ignored(obstacles.ignore, shape.entity) ||
                   !testedDepth(box, reach, shape))
                 return;

               hit = Hit{.id = shape.entity,
                         .part = shape.part,
                         .point = nearestOn(shape, box.centre)};
             };

             if (obstacles.map)
               obstacles.map->forShapesIn(area, test);

             if (obstacles.overlay)
               obstacles.overlay->forShapesIn(area, test);

             return !hit;
           });
  return hit;
}

void exactOverlaps(const CheckBody& body,
                   uint64_t boxes,
                   const Stance& stance,
                   glm::vec2 swell,
                   const Obstacles& obstacles,
                   std::vector<Overlap>& out)
{
  forBoxes(body.boxes.size(),
           boxes,
           [&](std::size_t i)
           {
             const Obb box = obbOf(body.boxes[i], stance, swell);
             const float reach = glm::length(box.half);
             const auto test = [&](uint32_t, const Shape& shape)
             {
               if (ignored(obstacles.ignore, shape.entity))
                 return;

               const std::optional<float> depth =
                   testedDepth(box, reach, shape);

               if (!depth)
                 return;

               const auto same = std::find_if(
                   out.begin(),
                   out.end(),
                   [&](const Overlap& o)
                   { return o.id == shape.entity && o.part == shape.part; });

               if (same != out.end())
               {
                 same->depth = std::max(same->depth, *depth);
                 return;
               }

               out.push_back({.depth = *depth,
                              .id = shape.entity,
                              .part = shape.part,
                              .point = nearestOn(shape, box.centre)});
             };
             const Rect area = groundBoundsOf(box);

             if (obstacles.map)
               obstacles.map->forShapesIn(area, test);

             if (obstacles.overlay)
               obstacles.overlay->forShapesIn(area, test);

             return true;
           });
}

float heightReach(const Shape& shape)
{
  const glm::mat3 axes = glm::mat3_cast(shape.rotation);

  switch (shape.kind)
  {
  case ShapeKind::Box:
    return shape.half.x * std::abs(axes[0].z) +
           shape.half.y * std::abs(axes[1].z) +
           shape.half.z * std::abs(axes[2].z);
  case ShapeKind::Sphere:
    return shape.half.x;
  case ShapeKind::Capsule:
    return shape.half.x + shape.half.z * std::abs(axes[2].z);
  }

  return 0.0f;
}

std::optional<Hit> hitAt(const CheckBody& body,
                         Pose2 pose,
                         const Ground* ground,
                         glm::vec2 swell,
                         const Obstacles& obstacles)
{
  // One check in 8 is timed and counted for 8: reading the clock twice costs
  // about as much as a broad-phase answer.
  CheckStats& stats = checkStats();
  const StopwatchScope<8> timed(stats.ms, stats.exact + stats.broad);
  const Stance stance = stanceOf(pose, body.span, ground);
  const uint64_t near = nearBoxes(
      body, pose, leanOf(body, stance), std::max(swell.x, swell.y), obstacles);

  if (near == 0)
  {
    ++stats.broad;
    return std::nullopt;
  }

  return exactHit(body, near, stance, swell, obstacles);
}

float leanOf(const CheckBody& body, const Stance& stance)
{
  const float tilt = std::min(std::abs(stance.pitch) + std::abs(stance.roll),
                              0.5f * std::numbers::pi_v<float>);

  if (tilt <= 0.0f)
    return 0.0f;

  return body.height * std::sin(tilt) + body.reach * (1.0f - std::cos(tilt));
}

uint64_t nearBoxes(const CheckBody& body,
                   Pose2 pose,
                   float lean,
                   float swell,
                   const Obstacles& obstacles)
{
  const bool overlay = obstacles.overlay && !obstacles.overlay->empty();

  if (body.discs.empty() || (!obstacles.map && !overlay))
    return 0;

  const auto clearanceAt = [&](glm::vec2 at, float most)
  {
    float d = DISTANCE_MOST;

    if (obstacles.map)
      d = std::min(obstacles.map->clearance(at),
                   obstacles.map->overheadClearance(at, body.top + lean));

    if (overlay)
      d = std::min(
          d,
          obstacles.overlay->distance(at, std::min(std::max(d, 0.0f), most)));

    return d;
  };
  const Frame2 frame = frameOf(pose.heading);
  const float grown = lean + swell;
  // The circumscribed early-out: a body whose whole circle is clear needs
  // nothing more.
  const float round = body.coverRadius + grown;

  if (clearanceAt(toWorld(pose.position, frame, body.coverCentre), round) >=
      round)
    return 0;

  uint64_t near = 0;

  for (const CoverDisc& disc : body.discs)
  {
    const uint64_t bit = disc.box < 64 ? uint64_t{1} << disc.box : EVERY_BOX;

    if ((near & bit) == bit)
      continue;

    const float radius = disc.radius + grown;

    if (clearanceAt(toWorld(pose.position, frame, disc.centre), radius) <
        radius)
      near |= bit;
  }

  return near;
}

glm::vec2 nearestOn(const Shape& shape, glm::vec3 point)
{
  const auto towards = [&](glm::vec3 middle, float radius)
  {
    const glm::vec3 d = point - middle;
    const float length = glm::length(d);

    if (length <= radius)
      return glm::vec2(point);

    return glm::vec2(middle + d * (radius / length));
  };

  switch (shape.kind)
  {
  case ShapeKind::Box:
  {
    const glm::mat3 axes = glm::mat3_cast(shape.rotation);
    const glm::vec3 p = point - shape.centre;
    const glm::vec3 local = glm::clamp(
        glm::vec3(
            glm::dot(p, axes[0]), glm::dot(p, axes[1]), glm::dot(p, axes[2])),
        -shape.half,
        shape.half);
    return glm::vec2(shape.centre + axes * local);
  }
  case ShapeKind::Sphere:
    return towards(shape.centre, shape.half.x);
  case ShapeKind::Capsule:
  {
    const glm::vec3 axis = shape.rotation * glm::vec3(0.0f, 0.0f, shape.half.z);
    const glm::vec3 a = shape.centre - axis;
    const glm::vec3 ab = 2.0f * axis;
    const float along = glm::dot(ab, ab);
    const float t =
        along > 0.0f ? std::clamp(glm::dot(point - a, ab) / along, 0.0f, 1.0f)
                     : 0.0f;
    return towards(a + ab * t, shape.half.x);
  }
  }

  return glm::vec2(shape.centre);
}

Obb obbOf(const Box3& box, Pose2 pose, float grow)
{
  const Frame2 frame = frameOf(pose.heading);
  const glm::vec2 middle =
      toWorld(pose.position, frame, {0.5f * (box.back + box.front), box.shift});
  Obb out;
  out.axes = glm::mat3(glm::vec3(frame.forward, 0.0f),
                       glm::vec3(frame.left, 0.0f),
                       glm::vec3(0.0f, 0.0f, 1.0f));
  out.centre = {middle, 0.5f * (box.bottom + box.top)};
  out.half = glm::max(glm::vec3(0.5f * (box.front - box.back) + grow,
                                box.half + grow,
                                0.5f * (box.top - box.bottom)),
                      glm::vec3(0.0f));
  return out;
}

Obb obbOf(const Shape& shape)
{
  Obb out;
  out.axes = glm::mat3_cast(shape.rotation);
  out.centre = shape.centre;
  const float radius = std::max(shape.half.x, 0.0f);

  switch (shape.kind)
  {
  case ShapeKind::Box:
    out.half = glm::max(shape.half, glm::vec3(0.0f));
    break;
  case ShapeKind::Sphere:
    out.half = glm::vec3(radius);
    break;
  case ShapeKind::Capsule:
    out.half = {radius, radius, radius + std::max(shape.half.z, 0.0f)};
    break;
  }

  return out;
}

Obb obbOf(const Box3& box, const Stance& stance, glm::vec2 swell)
{
  const glm::vec3 middle{
      0.5f * (box.back + box.front), box.shift, 0.5f * (box.bottom + box.top)};
  Obb out;
  out.axes = glm::mat3_cast(stance.rotation);
  out.centre = stance.position + out.axes * middle;
  out.half = glm::max(
      glm::vec3(0.5f * (box.front - box.back) + swell.x,
                box.half + swell.y,
                std::max(0.5f * (box.top - box.bottom), LEAST_HALF_HEIGHT)),
      glm::vec3(0.0f));
  return out;
}

std::optional<Hit> oracleHit(std::span<const Box3> boxes,
                             float grow,
                             Pose2 pose,
                             const Ground* ground,
                             std::span<const Shape> shapes,
                             std::span<const uint64_t> ignore)
{
  const Stance stance = stanceOf(pose, boundsOf(boxes), ground);
  std::vector<Obb> stood;
  stood.reserve(boxes.size());

  for (Box3 b : boxes)
  {
    b.back -= grow;
    b.front += grow;
    b.half = std::max(b.half + grow, 0.0f);
    stood.push_back(obbOf(b, stance, glm::vec2(0.0f)));
  }

  for (const Shape& shape : shapes)
  {
    if (ignored(ignore, shape.entity))
      continue;

    for (const Obb& box : stood)
      if (overlapDepth(box, shape))
        return Hit{.id = shape.entity,
                   .part = shape.part,
                   .point = nearestOn(shape, box.centre)};
  }

  return std::nullopt;
}

std::optional<float> overlapDepth(const Obb& a, const Obb& b)
{
  const glm::vec3 between = b.centre - a.centre;
  float least = std::numeric_limits<float>::infinity();
  // Whether an axis parts the boxes, keeping the least overlap along those
  // that don't.
  const auto parts = [&](glm::vec3 axis)
  {
    const float length = glm::length(axis);

    if (length < PARALLEL)
      return false;

    const glm::vec3 n = axis / length;
    const float depth =
        radiusAlong(a, n) + radiusAlong(b, n) - std::abs(glm::dot(between, n));

    if (depth <= 0.0f)
      return true;

    least = std::min(least, depth);
    return false;
  };

  for (int i = 0; i < 3; ++i)
    if (parts(a.axes[i]) || parts(b.axes[i]))
      return std::nullopt;

  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      if (parts(glm::cross(a.axes[i], b.axes[j])))
        return std::nullopt;

  return least;
}

std::optional<float>
overlapDepth(const Obb& box, glm::vec3 centre, float radius)
{
  const float depth = radius - distanceTo(box, centre);

  if (depth <= 0.0f)
    return std::nullopt;

  return depth;
}

std::optional<float>
overlapDepth(const Obb& box, glm::vec3 a, glm::vec3 b, float radius)
{
  const float depth = radius - distanceTo(box, a, b);

  if (depth <= 0.0f)
    return std::nullopt;

  return depth;
}

std::optional<float> overlapDepth(const Obb& box, const Shape& shape)
{
  switch (shape.kind)
  {
  case ShapeKind::Box:
    return overlapDepth(box, obbOf(shape));
  case ShapeKind::Sphere:
    return overlapDepth(box, shape.centre, shape.half.x);
  case ShapeKind::Capsule:
  {
    const glm::vec3 axis = shape.rotation * glm::vec3(0.0f, 0.0f, shape.half.z);
    return overlapDepth(
        box, shape.centre - axis, shape.centre + axis, shape.half.x);
  }
  }

  return std::nullopt;
}

std::optional<float>
overlapDepth(const Footprint& box, glm::vec2 centre, float radius)
{
  const Frame2 frame = frameOf(box.heading);
  const glm::vec2 p = centre - box.centre;
  const glm::vec2 out = glm::max(
      glm::abs(glm::vec2(glm::dot(p, frame.forward), glm::dot(p, frame.left))) -
          box.half,
      glm::vec2(0.0f));
  const float depth = radius - glm::length(out);

  if (depth <= 0.0f)
    return std::nullopt;

  return depth;
}

} // namespace sfs::nav
