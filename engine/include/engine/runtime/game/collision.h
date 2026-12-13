#pragma once

#include "engine/core/ecs/entity.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

namespace sfs
{

/**
 * What a game object is told when its entity touches another (see
 * GameObject::onCollisionEnter).
 */
struct Collision3D
{
  /** The entity it touched. */
  Entity other;
  /**
   * How fast the other was moving against it where they first touched, in
   * world units a second (zero for a trigger and for an exit).
   */
  glm::vec3 relativeVelocity{0.0f};
};

/**
 * What a game object is told when its entity touches another in a 2D game
 * (see GameObject::onCollisionEnter2D).
 */
struct Collision2D
{
  /**
   * Which way the other pushed it, on the game's plane (e.g. (0, 1) standing
   * on a floor, if y runs up); zero for a trigger's overlap.
   */
  glm::vec2 normal{0.0f};
  /** The entity it touched. */
  Entity other;
};

} // namespace sfs
