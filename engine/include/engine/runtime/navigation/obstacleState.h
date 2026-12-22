#pragma once

#include "engine/runtime/navigation/shape.h"

#include <cstdint>
#include <vector>

namespace sfs
{

/**
 * What navigation last read of an entity with a collider, the obstacle its
 * costmap holds for it: the shapes it put in, and what they were read from,
 * so a change is found by comparing. Hidden runtime state, added to every
 * entity with a box, sphere or capsule collider and written only by
 * NavigationSystem.
 */
struct NavObstacleState
{
  /**
   * The hash of its colliders' fields and its body's kind (static,
   * kinematic or dynamic) when its shapes were read.
   */
  uint64_t colliderHash = 0;
  /**
   * Whether it was part of an agent, or of what one tows, when its shapes
   * were read.
   */
  bool ofAgent = false;
  /**
   * Its shapes in the costmap: none for one that isn't solid to navigation,
   * such as a trigger, a dynamic body or part of an agent.
   */
  std::vector<nav::Shape> shapes;
  /** Whether its shapes are to be read again at the next update. */
  bool stale = true;
  /**
   * WorldTransformComponent::version when its shapes were read; 0 when they
   * were read from no cached world matrix, so they're read again each
   * update.
   */
  uint32_t transformVersion = 0;
};

} // namespace sfs
