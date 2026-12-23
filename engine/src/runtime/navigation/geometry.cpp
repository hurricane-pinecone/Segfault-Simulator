#include "engine/runtime/navigation/geometry.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numbers>
#include <optional>
#include <span>
#include <vector>

namespace sfs::nav
{

namespace
{
// Bounds from rounded corners may come out a little short of what the exact
// test finds: the broad phase lets that much more through.
constexpr float BOUNDS_SLACK = 1.0e-3f;
} // namespace

BoxBounds boundsOf(std::span<const Box3> boxes)
{
  if (boxes.empty())
    return {};

  const Box3& first = boxes.front();
  BoxBounds out{.back = first.back,
                .bottom = first.bottom,
                .front = first.front,
                .half = 0.0f,
                .top = first.top};

  for (const Box3& b : boxes)
  {
    out.back = std::min(out.back, b.back);
    out.bottom = std::min(out.bottom, b.bottom);
    out.front = std::max(out.front, b.front);
    out.half = std::max(out.half, std::abs(b.shift) + b.half);
    out.top = std::max(out.top, b.top);
  }

  return out;
}

Rect boundsOf(std::span<const Footprint> boxes)
{
  Rect out{.lo = glm::vec2(FOREVER), .hi = glm::vec2(-FOREVER)};

  for (const Footprint& f : boxes)
    for (const glm::vec2& corner : cornersOf(f))
    {
      out.lo = glm::min(out.lo, corner);
      out.hi = glm::max(out.hi, corner);
    }

  return out;
}

std::array<glm::vec2, 4> cornersOf(const Footprint& f)
{
  const Frame2 frame = frameOf(f.heading);
  const glm::vec2 x = f.half.x * frame.forward;
  const glm::vec2 y = f.half.y * frame.left;
  return {
      f.centre + x + y, f.centre - x + y, f.centre - x - y, f.centre + x - y};
}

std::vector<float> cumulativeLength(std::span<const glm::vec2> points)
{
  std::vector<float> out;
  out.reserve(points.size());

  for (std::size_t k = 0; k < points.size(); ++k)
    out.push_back(
        k == 0 ? 0.0f : out.back() + glm::distance(points[k - 1], points[k]));

  return out;
}

bool footprintBoundsNear(const Rect& a, const Rect& b, float margin)
{
  // footprintsMeet() grows each box by half the margin either side, which
  // grows its bounds by at most that times the square root of 2.
  return rectsNear(a, b, margin * std::numbers::sqrt2_v<float> + BOUNDS_SLACK);
}

Footprint footprintOf(const Box3& box, Pose2 pose)
{
  const Frame2 frame = frameOf(pose.heading);
  return {.centre = pose.position +
                    frame.forward * (0.5f * (box.back + box.front)) +
                    frame.left * box.shift,
          .half = {0.5f * (box.front - box.back), box.half},
          .heading = pose.heading};
}

bool footprintsMeet(const Footprint& a, const Footprint& b, float margin)
{
  const float grow = 0.5f * margin;
  Footprint ga = a;
  Footprint gb = b;
  ga.half += grow;
  gb.half += grow;
  return overlapDepth(ga, gb).has_value();
}

bool footprintsMeet(std::span<const Footprint> a,
                    std::span<const Footprint> b,
                    float margin)
{
  for (const Footprint& p : a)
    for (const Footprint& q : b)
      if (footprintsMeet(p, q, margin))
        return true;

  return false;
}

bool footprintsMeet(const Rect& aBounds,
                    std::span<const Footprint> a,
                    const Rect& bBounds,
                    std::span<const Footprint> b,
                    float margin)
{
  return footprintBoundsNear(aBounds, bBounds, margin) &&
         footprintsMeet(a, b, margin);
}

Frame2 frameOf(float heading)
{
  const glm::vec2 forward = math::directionOf(heading);
  return {.forward = forward, .left = math::leftOf(forward)};
}

std::array<glm::vec2, GROUND_SAMPLES> groundSamples(const Box3& box)
{
  std::array<glm::vec2, GROUND_SAMPLES> points;
  std::size_t i = 0;

  for (const float along : {box.front, 0.5f * (box.front + box.back), box.back})
    for (const float side :
         {box.shift - box.half, box.shift, box.shift + box.half})
      points[i++] = {along, side};

  return points;
}

std::array<glm::vec2, GROUND_SAMPLES> groundSamples(const Box3& box, Pose2 pose)
{
  const Frame2 frame = frameOf(pose.heading);
  std::array<glm::vec2, GROUND_SAMPLES> points = groundSamples(box);

  for (glm::vec2& p : points)
    p = toWorld(pose.position, frame, p);

  return points;
}

Box3 mountedBox(const glm::mat4& inAgent,
                const glm::vec3& lo,
                const glm::vec3& hi,
                float sink)
{
  glm::vec3 a(std::numeric_limits<float>::infinity());
  glm::vec3 b(-std::numeric_limits<float>::infinity());

  for (int corner = 0; corner < 8; ++corner)
  {
    const glm::vec3 c((corner & 1) ? hi.x : lo.x,
                      (corner & 2) ? hi.y : lo.y,
                      (corner & 4) ? hi.z : lo.z);
    const glm::vec3 p(inAgent * glm::vec4(c, 1.0f));
    a = glm::min(a, p);
    b = glm::max(b, p);
  }

  Box3 box;
  box.back = a.x;
  box.front = b.x;
  box.half = 0.5f * (b.y - a.y);
  box.shift = 0.5f * (b.y + a.y);
  box.bottom = glm::max(a.z - sink, 0.0f);
  box.top = b.z;
  return box;
}

std::optional<float> overlapDepth(const Footprint& a, const Footprint& b)
{
  return overlapDepth(a, frameOf(a.heading), b, frameOf(b.heading));
}

std::optional<float> overlapDepth(const Footprint& a,
                                  const Frame2& fa,
                                  const Footprint& b,
                                  const Frame2& fb)
{
  const std::array<glm::vec2, 4> axes{fa.forward, fa.left, fb.forward, fb.left};
  const glm::vec2 d = b.centre - a.centre;
  float least = std::numeric_limits<float>::infinity();

  for (const glm::vec2& ax : axes)
  {
    const float ra = a.half.x * std::abs(glm::dot(fa.forward, ax)) +
                     a.half.y * std::abs(glm::dot(fa.left, ax));
    const float rb = b.half.x * std::abs(glm::dot(fb.forward, ax)) +
                     b.half.y * std::abs(glm::dot(fb.left, ax));
    const float over = ra + rb - std::abs(glm::dot(d, ax));

    if (over < 0.0f)
      return std::nullopt;

    least = std::min(least, over);
  }

  return least;
}

glm::vec2 pointAlong(std::span<const glm::vec2> points,
                     std::span<const float> along,
                     float at)
{
  at = std::clamp(at, 0.0f, along.back());
  const auto above = std::upper_bound(along.begin(), along.end(), at);
  const std::size_t i =
      std::min(static_cast<std::size_t>(
                   std::max<std::ptrdiff_t>(above - along.begin(), 1)) -
                   1,
               points.size() - 2);
  const float span = std::max(along[i + 1] - along[i], 1.0e-6f);
  return glm::mix(points[i], points[i + 1], (at - along[i]) / span);
}

float projectOnSegment(glm::vec2 p, glm::vec2 a, glm::vec2 b)
{
  const glm::vec2 d = b - a;
  const float length2 = glm::dot(d, d);
  return length2 > 0.0f ? std::clamp(glm::dot(p - a, d) / length2, 0.0f, 1.0f)
                        : 0.0f;
}

bool rectsNear(const Rect& a, const Rect& b, float gap)
{
  return a.lo.x - b.hi.x <= gap && b.lo.x - a.hi.x <= gap &&
         a.lo.y - b.hi.y <= gap && b.lo.y - a.hi.y <= gap;
}

glm::vec2 toLocal(Pose2 pose, glm::vec2 world)
{
  const Frame2 frame = frameOf(pose.heading);
  const glm::vec2 d = world - pose.position;
  return {glm::dot(d, frame.forward), glm::dot(d, frame.left)};
}

glm::vec2 toWorld(Pose2 pose, glm::vec2 local)
{
  return toWorld(pose.position, frameOf(pose.heading), local);
}

} // namespace sfs::nav
