#pragma once

#include <glm/glm/ext/vector_float3.hpp>

namespace sfs
{

/**
 * Earth's standard gravity, m/s^2: what a scene's gravity pulls with, down
 * -Z, until it's set.
 */
inline constexpr float STANDARD_GRAVITY = 9.81f;

/**
 * The scene's gravity: what physics pulls bodies with and what anything
 * deriving motion from weight (a vehicle's grip, its cornering) reads, so a
 * scene with no physics still has one. Its writer is physics
 * (Physics3D::setGravity()); everything else reads it live with
 * requireSceneData<const Gravity>().
 */
struct [[sfs::scene_data]] Gravity
{
  /** World units a second squared. */
  glm::vec3 acceleration{0.0f, 0.0f, -STANDARD_GRAVITY};
};

} // namespace sfs
