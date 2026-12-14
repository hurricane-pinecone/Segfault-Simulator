#pragma once

#include "engine/core/math/angles.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>

// Random draws from a generator the caller keeps (std::minstd_rand,
// std::mt19937, any standard uniform random bit generator), so a seeded
// generator gives the same draws on every platform and every run. Each draw
// is a few calls of the generator: no state, nothing allocated.
namespace sfs::math
{

/**
 * A number in [0, 1), from one call of the generator.
 * @param generator a uniform random bit generator
 * @return the number
 */
template <typename Generator>
float random01(Generator& generator)
{
  const double span =
      static_cast<double>(Generator::max() - Generator::min()) + 1.0;
  const double drawn = static_cast<double>(generator() - Generator::min());
  const auto value = static_cast<float>(drawn / span);
  // Rounding a draw just below 1 to float can give 1 itself.
  return value < 1.0f ? value : 0x1.fffffep-1f;
}

/**
 * A number in [low, high) (Unity's Random.Range for floats).
 * @param generator a uniform random bit generator
 * @param low the lowest it can be
 * @param high above the highest it can be
 * @return the number
 */
template <typename Generator>
float randomRange(Generator& generator, float low, float high)
{
  return low + (high - low) * random01(generator);
}

/**
 * Whether something with a chance happens.
 * @param generator a uniform random bit generator
 * @param chance from 0 (never) to 1 (always)
 * @return true with that chance
 */
template <typename Generator>
bool randomChance(Generator& generator, float chance)
{
  return random01(generator) < chance;
}

/**
 * An index into a list of `count` items, each as likely as the others (unlike
 * `generator() % count`).
 * @param generator a uniform random bit generator
 * @param count how many items; 0 gives 0
 * @return an index in [0, count)
 */
template <typename Generator>
std::size_t randomIndex(Generator& generator, std::size_t count)
{
  if (count == 0)
    return 0;

  const auto index =
      static_cast<std::size_t>(random01(generator) * static_cast<float>(count));
  return index < count ? index : count - 1;
}

/**
 * An angle, any way round.
 * @param generator a uniform random bit generator
 * @return radians in [0, 2 pi)
 */
template <typename Generator>
float randomAngle(Generator& generator)
{
  return TWO_PI * random01(generator);
}

/**
 * A point on a circle's edge.
 * @param generator a uniform random bit generator
 * @param radius the circle's radius
 * @return the point, around the origin
 */
template <typename Generator>
glm::vec2 randomOnCircle(Generator& generator, float radius = 1.0f)
{
  return directionOf(randomAngle(generator)) * radius;
}

/**
 * A point in a ring, spread evenly over its area (not bunched at the middle):
 * somewhere between `inner` and `outer` from the origin. An inner of 0 is a
 * whole disc (Unity's Random.insideUnitCircle, scaled).
 * @param generator a uniform random bit generator
 * @param inner the ring's inner radius
 * @param outer its outer radius
 * @return the point, around the origin
 */
template <typename Generator>
glm::vec2 randomInRing(Generator& generator, float inner, float outer)
{
  const float heading = randomAngle(generator);
  const float lo = inner * inner;
  const float distance =
      std::sqrt(lo + (outer * outer - lo) * random01(generator));
  return directionOf(heading) * distance;
}

/**
 * A point in a disc, spread evenly over its area.
 * @param generator a uniform random bit generator
 * @param radius the disc's radius
 * @return the point, around the origin
 */
template <typename Generator>
glm::vec2 randomInCircle(Generator& generator, float radius = 1.0f)
{
  return randomInRing(generator, 0.0f, radius);
}

/**
 * A point on a sphere's surface, spread evenly (Unity's
 * Random.onUnitSphere, scaled).
 * @param generator a uniform random bit generator
 * @param radius the sphere's radius
 * @return the point, around the origin
 */
template <typename Generator>
glm::vec3 randomOnSphere(Generator& generator, float radius = 1.0f)
{
  const float z = randomRange(generator, -1.0f, 1.0f);
  const glm::vec2 around =
      directionOf(randomAngle(generator)) * std::sqrt(1.0f - z * z);
  return glm::vec3(around, z) * radius;
}

/**
 * A point inside a ball, spread evenly over its volume (Unity's
 * Random.insideUnitSphere, scaled).
 * @param generator a uniform random bit generator
 * @param radius the ball's radius
 * @return the point, around the origin
 */
template <typename Generator>
glm::vec3 randomInSphere(Generator& generator, float radius = 1.0f)
{
  return randomOnSphere(generator, radius * std::cbrt(random01(generator)));
}

/**
 * Which of `count` items a number in [0, 1) lands on when each item takes a
 * share as big as its weight (Godot's rand_weighted): for a pick whose draw
 * comes from somewhere other than a generator, such as a hash of a place.
 * Walks the weights twice; allocates nothing.
 * @param count how many items
 * @param weightOf gives item i's weight (a float); none, zero or less never
 *        lands
 * @param unit the number, in [0, 1)
 * @return the index; `count` if no item has any weight
 */
template <typename WeightOf>
std::size_t weightedIndex(std::size_t count, WeightOf&& weightOf, float unit)
{
  float total = 0.0f;

  for (std::size_t i = 0; i < count; ++i)
  {
    const float weight = static_cast<float>(weightOf(i));
    total += weight > 0.0f ? weight : 0.0f;
  }

  if (total <= 0.0f)
    return count;

  float left = unit * total;
  std::size_t last = count;

  for (std::size_t i = 0; i < count; ++i)
  {
    const float weight = static_cast<float>(weightOf(i));

    if (weight <= 0.0f)
      continue;

    last = i;

    if (left < weight)
      return i;

    left -= weight;
  }

  // Rounding can leave a sliver past the last weight: it's the last item's.
  return last;
}

/**
 * A random one of `count` items, each as likely as its weight (Godot's
 * rand_weighted): weightedIndex() with a draw of the generator.
 *
 *   const std::size_t loot = randomWeighted(m_random, drops.size(),
 *       [&](std::size_t i) { return drops[i].weight; });
 *
 * @param generator a uniform random bit generator
 * @param count how many items
 * @param weightOf gives item i's weight; none, zero or less is never picked
 * @return the index; `count` if no item has any weight
 */
template <typename Generator, typename WeightOf>
std::size_t
randomWeighted(Generator& generator, std::size_t count, WeightOf&& weightOf)
{
  return weightedIndex(count, weightOf, random01(generator));
}

} // namespace sfs::math
