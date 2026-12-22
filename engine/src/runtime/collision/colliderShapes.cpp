#include "engine/runtime/collision/colliderShapes.h"

#include "engine/core/components/boxCollider3DComponent.h"
#include "engine/core/components/capsuleCollider3DComponent.h"
#include "engine/core/components/sphereCollider3DComponent.h"
#include "engine/core/ecs/entity.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>

namespace sfs::collision
{

Colliders Colliders::of(const Entity& entity)
{
  return {.box = entity.getComponent<const BoxCollider3DComponent>(),
          .capsule = entity.getComponent<const CapsuleCollider3DComponent>(),
          .sphere = entity.getComponent<const SphereCollider3DComponent>()};
}

glm::vec3 worldScale(const glm::mat4& world)
{
  return {glm::length(glm::vec3(world[0])),
          glm::length(glm::vec3(world[1])),
          glm::length(glm::vec3(world[2]))};
}

} // namespace sfs::collision
