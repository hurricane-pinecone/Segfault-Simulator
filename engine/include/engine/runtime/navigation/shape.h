#pragma once

#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <cstdint>

namespace sfs::nav
{

/** The kinds of solid shape navigation plans round. */
enum class ShapeKind : uint8_t
{
  /** A box: Shape::half holds its half sizes along its own axes. */
  Box,
  /** A sphere: Shape::half's x is its radius. */
  Sphere,
  /**
   * A capsule along its own z axis: Shape::half's x is its radius and its z
   * half the length of its middle line, from one end's centre to the other's.
   */
  Capsule,
};

/**
 * One solid shape in the world, as navigation plans round it: a box, a sphere
 * or a capsule placed in the world, with its height band over the ground and
 * the entity and part it belongs to. Plain data, 64 bytes, so a world's
 * shapes are one contiguous array a check streams through.
 */
struct Shape
{
  /** Metres above the ground at its centre to its lowest point. */
  float bottom = 0.0f;
  /** Its middle in the world. */
  glm::vec3 centre{0.0f};
  /** The entity it belongs to, as a hit names it. */
  uint64_t entity = 0;
  /** Its sizes, read as its kind says (ShapeKind). */
  glm::vec3 half{0.5f};
  /** What kind of shape it is. */
  ShapeKind kind = ShapeKind::Box;
  /** Which of its entity's shapes it is, from 0. */
  uint32_t part = 0;
  /** How it's turned in the world. */
  glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
  /** Metres above the ground at its centre to its highest point. */
  float top = 0.0f;
};

static_assert(sizeof(Shape) == 64, "a Shape is 64 bytes");

} // namespace sfs::nav
