#pragma once

#include <sfs/sfs.h>

#include <glm/glm/geometric.hpp>

#include <limits>

namespace rotgut
{

/**
 * Throws a body's ragdoll: every bone below `body` (each descendant with a
 * rigid body) is sped up by `whole`, the one nearest `point` by `part` more,
 * and none faster than `fastest`. Before the ragdoll simulates, the speeds
 * are what its bones start with.
 * @param body the body (the ragdoll's bones are below it)
 * @param point where it was struck, in the world
 * @param whole what every bone is sped up by, m/s
 * @param part what the bone struck is sped up by besides, m/s
 * @param fastest the fastest a bone may go, m/s
 */
inline void throwRagdoll(const sfs::Entity& body,
                         const glm::vec3& point,
                         const glm::vec3& whole,
                         const glm::vec3& part,
                         float fastest)
{
  sfs::RigidBody3DComponent* struck = nullptr;
  float nearest = std::numeric_limits<float>::max();

  for (const sfs::Entity node : sfs::hierarchy::descendants(body))
  {
    auto* bone = node.getComponent<sfs::RigidBody3DComponent>();

    if (!bone)
      continue;

    bone->velocity += whole;
    const float away =
        glm::distance(sfs::hierarchy::worldPosition(node), point);

    if (away < nearest)
    {
      nearest = away;
      struck = bone;
    }
  }

  if (struck)
    struck->velocity += part;

  for (const sfs::Entity node : sfs::hierarchy::descendants(body))
    if (auto* bone = node.getComponent<sfs::RigidBody3DComponent>();
        bone && glm::length(bone->velocity) > fastest)
      bone->velocity = glm::normalize(bone->velocity) * fastest;
}

/**
 * Stills a body's ragdoll: every bone's asked-for speed and spin back to
 * none, so the next time its bones get bodies (thrown again, knocked down
 * again) they don't start with an old throw's.
 * @param body the body (the ragdoll's bones are below it)
 */
inline void stillRagdoll(const sfs::Entity& body)
{
  for (const sfs::Entity node : sfs::hierarchy::descendants(body))
    if (auto* bone = node.getComponent<sfs::RigidBody3DComponent>())
    {
      bone->velocity = glm::vec3(0.0f);
      bone->angularVelocity = glm::vec3(0.0f);
    }
}

/**
 * Its ragdoll's root (the entity with its RagdollComponent), below `body`.
 * @param body the body
 * @return the ragdoll, or an invalid entity if it has none
 */
inline sfs::Entity ragdollOf(const sfs::Entity& body)
{
  for (const sfs::Entity node : sfs::hierarchy::descendants(body))
    if (node.hasComponent<sfs::RagdollComponent>())
      return node;

  return {};
}

} // namespace rotgut
