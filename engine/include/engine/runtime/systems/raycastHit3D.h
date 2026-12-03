#pragma once

#include "engine/core/ecs/entity.h"

#include <glm/glm/ext/vector_float3.hpp>

namespace sfs
{

/** Where a raycast hit a physics body. */
struct RaycastHit3D
{
  /**
   * The body's entity, read-only: it was reached, not handed over (a System
   * that means to change it takes its handle from the registry).
   */
  EntityView entity;
  /** Where the ray met the body, in world space. */
  glm::vec3 point{0.0f};
  /** The body's surface normal there. */
  glm::vec3 normal{0.0f, 0.0f, 1.0f};
  /** How far along the ray the hit is. */
  float distance = 0.0f;
};

} // namespace sfs
