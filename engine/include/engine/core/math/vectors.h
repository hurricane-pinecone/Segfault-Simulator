#pragma once

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>

// Vector helpers glm doesn't have.
namespace sfs::math
{

/**
 * A vector made unit length, or `fallback` when it's too short to have a
 * direction (glm::normalize would give NaNs).
 * @param v the vector (a glm vec2, vec3 or vec4)
 * @param fallback what a near-zero vector gives
 * @param shortest the shortest length that has a direction
 * @return v at length 1, or `fallback`
 */
template <glm::length_t L>
glm::vec<L, float> normalizeOr(const glm::vec<L, float>& v,
                               const glm::vec<L, float>& fallback,
                               float shortest = 1e-6f)
{
  const float length = glm::length(v);
  return length > shortest ? v / length : fallback;
}

/**
 * A flat direction turned a quarter turn to the left (towards +Y from +X).
 * @param v the direction
 * @return the same length, pointing to its left
 */
inline glm::vec2 leftOf(const glm::vec2& v) { return {-v.y, v.x}; }

} // namespace sfs::math
