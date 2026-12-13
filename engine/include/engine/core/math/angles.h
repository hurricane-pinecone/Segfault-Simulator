#pragma once

#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/quaternion_trigonometric.hpp>
#include <glm/glm/ext/scalar_constants.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/gtc/quaternion.hpp>

#include <cmath>

// Angles and headings, in radians. A heading is a turn about +Z (up), 0
// facing +X and growing towards +Y, as TransformComponent::yaw() reads it.
namespace sfs::math
{

/** Pi, as a float. */
inline constexpr float PI = glm::pi<float>();
/** A whole turn, 2 pi. */
inline constexpr float TWO_PI = 2.0f * glm::pi<float>();

/**
 * An angle brought into (-pi, pi]: the same direction, turned the short way.
 * @param radians any angle
 * @return it in (-pi, pi]
 */
inline float wrapAngle(float radians)
{
  // An angle is usually a turn or less off already, so no division is needed.
  if (radians > -PI && radians <= PI)
    return radians;

  if (radians > PI && radians <= 3.0f * PI)
    return radians - TWO_PI;

  if (radians <= -PI && radians > -3.0f * PI)
    return radians + TWO_PI;

  radians = std::fmod(radians + PI, TWO_PI);

  if (radians <= 0.0f)
    radians += TWO_PI;

  return radians - PI;
}

/**
 * An angle brought into [0, 2 pi).
 * @param radians any angle
 * @return the same direction in [0, 2 pi)
 */
inline float wrapAnglePositive(float radians)
{
  if (radians >= 0.0f && radians < TWO_PI)
    return radians;

  if (radians < 0.0f && radians >= -TWO_PI)
    return radians + TWO_PI < TWO_PI ? radians + TWO_PI : 0.0f;

  radians = std::fmod(radians, TWO_PI);
  return radians < 0.0f ? radians + TWO_PI : radians;
}

/**
 * The shortest turn from one angle to another (Unity's Mathf.DeltaAngle).
 * @param from the angle turned from
 * @param to the angle turned to
 * @return the turn, in (-pi, pi]: positive turns towards +Y
 */
inline float deltaAngle(float from, float to) { return wrapAngle(to - from); }

/**
 * An angle turned towards another the short way, by at most `maxStep`
 * (Unity's Mathf.MoveTowardsAngle): a turret or a body turning at a rate.
 * @param from the angle now
 * @param to the angle to turn to
 * @param maxStep the most it turns, radians (rate times the step's time)
 * @return the angle turned to, `to` itself once within reach
 */
inline float moveTowardsAngle(float from, float to, float maxStep)
{
  const float turn = deltaAngle(from, to);

  if (std::abs(turn) <= maxStep)
    return to;

  return wrapAngle(from + (turn > 0.0f ? maxStep : -maxStep));
}

/**
 * The heading a flat direction faces.
 * @param direction any length; a zero direction gives 0
 * @return its heading, in (-pi, pi]
 */
inline float headingOf(const glm::vec2& direction)
{
  return std::atan2(direction.y, direction.x);
}

/**
 * The unit direction a heading faces.
 * @param heading radians about +Z, 0 facing +X
 * @return the unit vector it faces
 */
inline glm::vec2 directionOf(float heading)
{
  return {std::cos(heading), std::sin(heading)};
}

/**
 * A rotation that turns +X to face a heading, about +Z.
 * @param heading radians about +Z
 * @return the rotation
 */
inline glm::quat yawRotation(float heading)
{
  return glm::angleAxis(heading, glm::vec3(0.0f, 0.0f, 1.0f));
}

/**
 * The heading a rotation turns +X to, about +Z (its yaw).
 * @param rotation any rotation
 * @return the heading of its +X axis, flattened onto the ground, in
 *         (-pi, pi]
 */
inline float yawOf(const glm::quat& rotation)
{
  const glm::vec3 forward = rotation * glm::vec3(1.0f, 0.0f, 0.0f);
  return std::atan2(forward.y, forward.x);
}

} // namespace sfs::math
