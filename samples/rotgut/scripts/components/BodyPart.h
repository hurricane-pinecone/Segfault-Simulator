#pragma once

#include <engine/core/ecs/entity.h>
#include "data/Body.h"

namespace rotgut
{

/**
 * Which part of a body a bone of its model is (authored on each ragdoll bone;
 * the hips count as the torso). The body a struck bone belongs to is
 * the nearest above it with the body's component: findAncestor<Zombie>(bone).
 */
struct [[sfs::component]] BodyPart
{
  /** The part it is. */
  Part part = Part::Torso;
};

/**
 * Which part of a body was struck.
 * @param struck what was hit
 * @return its Part, or -1 if it isn't a bone (the body's own capsule)
 */
inline int partOf(const sfs::Entity& struck)
{
  const BodyPart* bodyPart = struck.getComponent<const BodyPart>();
  return bodyPart ? static_cast<int>(bodyPart->part) : -1;
}

} // namespace rotgut
