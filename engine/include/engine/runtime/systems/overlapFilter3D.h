#pragma once

#include "engine/core/ecs/entity.h"

#include <cstdint>
#include <span>

namespace sfs
{

/**
 * Which bodies a physics overlap query counts (Physics3D::overlap()). By
 * default every solid body on any layer: static, kinematic and dynamic,
 * triggers left out. Build it where it's used, as `{.dynamicBodies = false}`.
 */
struct OverlapFilter3D
{
  /** Whether bodies without a rigid body (walls, the ground) count. */
  bool staticBodies = true;
  /** Whether kinematic bodies (moved by code) count. */
  bool kinematicBodies = true;
  /** Whether dynamic bodies (moved by the simulation) count. */
  bool dynamicBodies = true;
  /**
   * Whether trigger bodies (all of whose colliders are triggers) count. A
   * body that mixes triggers with solid colliders is solid.
   */
  bool triggers = false;
  /**
   * The layers that count, a bit each (bit n: layer n, the colliders'
   * `layer`): a body counts when any of its colliders is on one.
   */
  uint32_t layers = ~0u;
  /** Entities whose bodies never count (the asker's own); the caller's. */
  std::span<const EntityView> ignore;
};

} // namespace sfs
