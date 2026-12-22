#include "engine/runtime/navigation/obstacleShapes.h"

#include "engine/core/ecs/entity.h"
#include "engine/runtime/collision/colliderShapes.h"
#include "engine/runtime/navigation/footprintCheck.h"
#include "engine/runtime/navigation/ground.h"
#include "engine/runtime/navigation/shape.h"

#include <glm/glm/ext/matrix_float3x3.hpp>
#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cstdint>
#include <vector>

namespace sfs::nav
{

void shapesOf(const Entity& e,
              const glm::mat4& world,
              const Ground* ground,
              uint32_t layers,
              std::vector<Shape>& out)
{
  const collision::Colliders colliders = collision::Colliders::of(e);

  if (!colliders.any())
    return;

  const glm::vec3 scale = collision::worldScale(world);
  const glm::vec3 origin(world[3]);
  const glm::mat3 axes(glm::vec3(world[0]) / std::max(scale.x, 1e-6f),
                       glm::vec3(world[1]) / std::max(scale.y, 1e-6f),
                       glm::vec3(world[2]) / std::max(scale.z, 1e-6f));
  const glm::quat rotation = glm::normalize(glm::quat_cast(axes));

  collision::forEachColliderShape(
      colliders,
      scale,
      [&](const collision::ColliderShape& collider)
      {
        if (collider.trigger || collider.layer < 0 || collider.layer > 31 ||
            (layers & (1u << static_cast<uint32_t>(collider.layer))) == 0)
          return;

        Shape shape;
        shape.centre = origin + axes * collider.offset;
        shape.entity = e.getId();
        shape.rotation = rotation;

        switch (collider.kind)
        {
        case collision::ColliderKind::Box:
          shape.kind = ShapeKind::Box;
          shape.half = 0.5f * glm::max(collider.size, glm::vec3(0.0f));
          shape.part = 0;
          break;
        case collision::ColliderKind::Sphere:
          shape.kind = ShapeKind::Sphere;
          shape.half = glm::vec3(std::max(collider.size.x, 0.0f), 0.0f, 0.0f);
          shape.part = 1;
          break;
        case collision::ColliderKind::Capsule:
        {
          const float radius = std::max(collider.size.x, 0.0f);
          shape.kind = ShapeKind::Capsule;
          shape.half = glm::vec3(
              radius, 0.0f, std::max(0.5f * collider.size.y - radius, 0.0f));
          shape.part = 2;
          break;
        }
        }

        const float below =
            ground ? ground->heightAt(glm::vec2(shape.centre)) : 0.0f;
        const float reach = heightReach(shape);
        shape.bottom = shape.centre.z - reach - below;
        shape.top = shape.centre.z + reach - below;
        out.push_back(shape);
      });
}

} // namespace sfs::nav
