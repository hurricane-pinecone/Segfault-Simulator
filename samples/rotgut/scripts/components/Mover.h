#pragma once

#include <engine/core/ecs/entity.h>

#include <glm/glm/ext/vector_float2.hpp>

namespace rotgut
{

/**
 * Something that walks about on its rigid body (the player, a zombie):
 * whatever moves it writes its body's velocity, and MovementSystem turns its
 * Facing node to where it's going, or to where it looks.
 */
struct [[sfs::component]] Mover
{
  /** How fast it turns, radians a second. */
  [[sfs::range(0.1, 50)]] float turnRate = 6.0f;

  /** A way to face (flat) instead of where it goes; zero: where it goes. */
  [[sfs::hide]] glm::vec2 look{0.0f};
  /** The node turned to face its way (the model's parent, "Facing"; set in
   *  its prefab). */
  [[sfs::part("Facing")]] sfs::Entity facing;
};

} // namespace rotgut
