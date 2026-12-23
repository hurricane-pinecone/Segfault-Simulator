#include "engine/runtime/navigation/ground.h"

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/systems/collisionWorld3D.h"

#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/quaternion_trigonometric.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <numbers>
#include <utility>

namespace sfs::nav
{

namespace
{
/**
 * Metres: a span shorter or narrower than this is stood untilted by
 * stanceOf().
 */
constexpr float LEAST_SPAN = 0.01f;
} // namespace

GroundRelief Ground::reliefIn(const Rect&) const
{
  const float inf = std::numeric_limits<float>::infinity();
  return {.high = inf, .low = -inf, .slope = inf};
}

FunctionGround::FunctionGround(std::function<float(glm::vec2)> height,
                               float steepest)
    : m_height(std::move(height)), m_steepest(steepest)
{
}

float FunctionGround::heightAt(glm::vec2 point) const
{
  return m_height(point);
}

GroundRelief FunctionGround::reliefIn(const Rect&) const
{
  const float inf = std::numeric_limits<float>::infinity();
  return {.high = inf, .low = -inf, .slope = m_steepest};
}

LevelGround::LevelGround(float height) : m_height(height) {}

float LevelGround::heightAt(glm::vec2) const { return m_height; }

GroundRelief LevelGround::reliefIn(const Rect&) const
{
  return {.high = m_height, .low = m_height, .slope = 0.0f};
}

Stance stanceOf(Pose2 pose, const BoxBounds& span, const Ground* ground)
{
  const glm::quat yaw = yawRotation(pose.heading);

  if (!ground)
    return {.position = {pose.position, 0.0f}, .rotation = yaw};

  const glm::vec2 f = math::directionOf(pose.heading);
  const glm::vec2 l = math::leftOf(f);
  const float z = ground->heightAt(pose.position);
  const float length = span.front - span.back;
  const float width = 2.0f * span.half;

  if (length < LEAST_SPAN || width < LEAST_SPAN)
    return {.position = {pose.position, z}, .rotation = yaw};

  const auto cornerAt = [&](float along, float across)
  { return ground->heightAt(pose.position + f * along + l * across); };
  const float backLeft = cornerAt(span.back, span.half);
  const float backRight = cornerAt(span.back, -span.half);
  const float frontLeft = cornerAt(span.front, span.half);
  const float frontRight = cornerAt(span.front, -span.half);
  const float zBack = 0.5f * (backLeft + backRight);
  const float zFront = 0.5f * (frontLeft + frontRight);
  const float zLeft = 0.5f * (backLeft + frontLeft);
  const float zRight = 0.5f * (backRight + frontRight);
  // Nose up turns +x towards +z, a negative turn about +y. Left side up turns
  // +y towards +z, a positive turn about +x.
  const float pitch = -std::atan2(zFront - zBack, length);
  const float roll = std::atan2(zLeft - zRight, width);
  return {.pitch = pitch,
          .position = {pose.position, z},
          .roll = roll,
          .rotation = yaw * glm::angleAxis(pitch, glm::vec3(0.0f, 1.0f, 0.0f)) *
                      glm::angleAxis(roll, glm::vec3(1.0f, 0.0f, 0.0f))};
}

float stanceReach(const BoxBounds& span)
{
  return glm::length(glm::vec2(
      std::max(std::abs(span.back), std::abs(span.front)), span.half));
}

Tilt tiltIn(const GroundRelief& relief, const BoxBounds& span)
{
  const float length = span.front - span.back;
  const float width = 2.0f * span.half;

  if (length < LEAST_SPAN || width < LEAST_SPAN)
    return {};

  // The heights' difference over a distance is at most the range and at
  // most the slope times the distance; an unknown range or slope is no bound.
  const float range = relief.high - relief.low;
  const auto most = [&](float apart)
  {
    const float rise = std::min(range, relief.slope * apart);
    return std::isnan(rise) ? std::numbers::pi_v<float> * 0.5f
                            : std::atan2(rise, apart);
  };
  return {.pitch = most(length), .roll = most(width)};
}

} // namespace sfs::nav
