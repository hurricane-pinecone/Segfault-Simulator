#pragma once

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>

#include <cmath>

// Moving a value towards a target over time, and mapping between ranges.
namespace sfs::math
{

/**
 * A value moved towards a target by at most `maxStep` (Unity's
 * Mathf.MoveTowards): a steady rate that never overshoots.
 * @param current the value now
 * @param target where it's going
 * @param maxStep the most it moves (rate times the step's time)
 * @return the value moved, `target` itself once within reach
 */
inline float moveTowards(float current, float target, float maxStep)
{
  const float gap = target - current;

  if (std::abs(gap) <= maxStep)
    return target;

  return current + (gap > 0.0f ? maxStep : -maxStep);
}

/**
 * A point moved straight towards a target by at most `maxStep` (Unity's
 * Vector3.MoveTowards).
 * @param current the point now
 * @param target where it's going
 * @param maxStep the most it moves, as a distance
 * @return the point moved, `target` itself once within reach
 */
template <glm::length_t L>
glm::vec<L, float> moveTowards(const glm::vec<L, float>& current,
                               const glm::vec<L, float>& target,
                               float maxStep)
{
  const glm::vec<L, float> gap = target - current;
  const float distance = glm::length(gap);

  if (distance <= maxStep || distance <= 0.0f)
    return target;

  return current + gap * (maxStep / distance);
}

/**
 * A value eased towards a target, the same over any step length: what's left
 * of the gap shrinks by e^(-rate * dt) (Unreal's FMath::FInterpTo, done
 * exactly). A rate of 0 stays put; the higher it is, the faster it closes.
 * Damping a speed towards 0 is drag.
 * @param current the value now (a float or a glm vector)
 * @param target where it's going
 * @param rate how fast the gap closes, per second (at 1, about 63% a second)
 * @param dt the step's time, seconds
 * @return the value eased
 */
template <typename T>
T damp(const T& current, const T& target, float rate, float dt)
{
  return target + (current - target) * std::exp(-rate * dt);
}

/**
 * Where a value lies between two others, 0 at `a` and 1 at `b` (Unity's
 * Mathf.InverseLerp, unclamped): the inverse of glm::mix.
 * @param a the value that gives 0
 * @param b the value that gives 1
 * @param value the value
 * @return its place, past 0..1 outside them; 0 when a == b
 */
inline float inverseLerp(float a, float b, float value)
{
  return a == b ? 0.0f : (value - a) / (b - a);
}

/**
 * A value mapped from one range to another, unclamped: remap(5, 0, 10, 100,
 * 200) is 150. Clamp the result (glm::clamp) to keep it inside.
 * @param value the value
 * @param fromLow the value that maps to `toLow`
 * @param fromHigh the value that maps to `toHigh`
 * @param toLow where `fromLow` goes
 * @param toHigh where `fromHigh` goes
 * @return the mapped value
 */
inline float
remap(float value, float fromLow, float fromHigh, float toLow, float toHigh)
{
  return toLow + (toHigh - toLow) * inverseLerp(fromLow, fromHigh, value);
}

} // namespace sfs::math
