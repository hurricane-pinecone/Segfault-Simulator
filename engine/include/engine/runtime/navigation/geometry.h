#pragma once

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <cmath>

/**
 * sfs::nav: navigation for AI agents, run by NavigationSystem for each
 * NavAgentComponent. This folder holds what every agent kind shares: the
 * world it plans in, its Space and CostLayer, the search interface and its
 * registry, plan states, Traffic and the coarse graph. Each kind's own
 * planning lives in its folder, vehicle/ now and walker/ later, and depends
 * on this, never the other way round.
 *
 * Frames: the ground is the XY plane, Z up; a heading is radians about +Z,
 * 0 facing +X.
 */
namespace sfs::nav
{

/** Pi, for angles in radians. */
constexpr float PI = 3.14159265358979f;
/** A whole turn in radians. */
constexpr float TWO_PI = 2.0f * PI;

/**
 * One of an agent's boxes, in its reference point's frame: from `back` to
 * `front` along it, `back` being the lesser, `half` either side of a middle
 * line `shift` to its left, from `bottom` to `top` above the ground.
 */
struct Box3
{
  bool operator==(const Box3&) const = default;

  /** Metres along the agent to the box's back end. */
  float back = -1.0f;
  /** Metres above the ground to the box's underside. */
  float bottom = 0.0f;
  /** Metres along the agent to the box's front end. */
  float front = 1.0f;
  /** Metres from its middle line to either side. */
  float half = 1.0f;
  /** Metres its middle line is to the agent's left. */
  float shift = 0.0f;
  /** Metres above the ground to the box's top. */
  float top = 2.0f;
};

/**
 * Where an agent's reference point is and which way it faces. Its fields keep
 * the order of a position then its heading, as every positional use of it
 * reads.
 */
struct Pose2
{
  bool operator==(const Pose2&) const = default;

  /** The reference point on the ground. */
  glm::vec2 position{0.0f};
  /** Radians about +Z, 0 facing +X. */
  float heading = 0.0f;
};

/**
 * An axis-aligned rectangle of ground. Its corners keep the order low then
 * high, as every positional use of it reads.
 */
struct Rect
{
  /**
   * Whether a point is inside it or on its edge.
   * @param p the point
   * @return true inside or on the edge
   */
  bool contains(glm::vec2 p) const
  {
    return p.x >= lo.x && p.y >= lo.y && p.x <= hi.x && p.y <= hi.y;
  }

  bool operator==(const Rect&) const = default;

  /** Its lowest corner, least x and least y. */
  glm::vec2 lo{0.0f};
  /** Its highest corner, most x and most y. */
  glm::vec2 hi{0.0f};
};

/**
 * A direction turned a quarter turn to the left.
 * @param f the direction
 * @return the same length, pointing to its left
 */
inline glm::vec2 leftOf(glm::vec2 f) { return {-f.y, f.x}; }

/**
 * THE measure of a mounted part's box as planned, one function for an
 * agent's boxes, Traffic's and a game's own planners alike: the box lo..hi of
 * a collider whose frame is `inAgent` in the agent's own frame, bounded there
 * exactly where it's held. The agent's frame is level, its origin the
 * reference point, x along it and heights up from that origin. It is the
 * box's true size: no tilt is ever baked in, as stanceOf() puts the ground's
 * tilt on per checked pose.
 * @param inAgent the collider's frame in the agent's
 * @param lo the collider's low corner, in its own frame
 * @param hi its high corner
 * @return the box, its bottom never below 0
 */
Box3 mountedBox(const glm::mat4& inAgent,
                const glm::vec3& lo,
                const glm::vec3& hi);

/**
 * The unit direction of a heading.
 * @param angle radians about +Z, 0 facing +X
 * @return the unit vector it faces
 */
inline glm::vec2 unit(float angle)
{
  return {std::cos(angle), std::sin(angle)};
}

/**
 * An angle brought into (-pi, pi].
 * @param a radians, any size
 * @return the same direction in (-pi, pi]
 */
inline float wrapAngle(float a)
{
  // An angle is usually a turn or less off already, so no division is needed.
  if (a > -PI && a <= PI)
    return a;

  if (a > PI && a <= 3.0f * PI)
    return a - TWO_PI;

  if (a <= -PI && a > -3.0f * PI)
    return a + TWO_PI;

  a = std::fmod(a + PI, TWO_PI);

  if (a <= 0.0f)
    a += TWO_PI;

  return a - PI;
}

/**
 * An angle brought into [0, 2 pi).
 * @param a radians, any size
 * @return the same direction in [0, 2 pi)
 */
inline float wrapPositive(float a)
{
  if (a >= 0.0f && a < TWO_PI)
    return a;

  if (a < 0.0f && a >= -TWO_PI)
    return a + TWO_PI < TWO_PI ? a + TWO_PI : 0.0f;

  a = std::fmod(a, TWO_PI);
  return a < 0.0f ? a + TWO_PI : a;
}

} // namespace sfs::nav
