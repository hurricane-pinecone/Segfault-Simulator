#pragma once

#include "engine/core/ecs/entity.h"

#include <glm/glm/ext/vector_float2.hpp>

namespace sfs
{

/** A contact between two 2D colliders that began or ended during a step. */
struct Contact2D
{
  /** One of the two entities. */
  Entity a;
  /** The other. */
  Entity b;
  /** Pushing a away from b; zero for an overlap. */
  glm::vec2 normal{0.0f};
  /** Whether one of them is a trigger (nothing was blocked). */
  bool trigger = false;
};

} // namespace sfs
