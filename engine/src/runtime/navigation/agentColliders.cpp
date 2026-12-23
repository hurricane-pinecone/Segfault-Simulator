#include "engine/runtime/navigation/agentColliders.h"

#include "engine/core/components/navAgentComponent.h"
#include "engine/core/components/vehicleComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/runtime/collision/colliderShapes.h"
#include "engine/runtime/navigation/agentKind.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicleParams.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/matrix_transform.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/matrix.hpp>

#include <algorithm>
#include <optional>
#include <utility>

namespace sfs::nav
{

namespace
{

/**
 * Calls fn(lo, hi) with the corners bounding each solid collider on an
 * entity, in its own frame and unscaled, as collision::forEachColliderShape()
 * reads them: a box's, a sphere's and an upright capsule's.
 * @param e the entity
 * @param fn what to call
 */
template <typename TFn>
void forEachSolid(const Entity& e, TFn&& fn)
{
  collision::forEachColliderShape(
      collision::Colliders::of(e),
      glm::vec3(1.0f),
      [&](const collision::ColliderShape& shape)
      {
        if (shape.trigger)
          return;

        glm::vec3 half(0.0f);

        switch (shape.kind)
        {
        case collision::ColliderKind::Box:
          half = 0.5f * shape.size;
          break;
        case collision::ColliderKind::Sphere:
          half = glm::vec3(shape.size.x);
          break;
        case collision::ColliderKind::Capsule:
          half = glm::vec3(shape.size.x,
                           shape.size.x,
                           std::max(0.5f * shape.size.y, shape.size.x));
          break;
        }

        fn(shape.offset - half, shape.offset + half);
      });
}

/**
 * Calls fn(e) for an entity and everything below it, leaving out `skip` and
 * what is below it.
 * @param root the entity
 * @param skip an entity to leave out with its descendants; an invalid one
 *   for none
 * @param fn what to call
 */
template <typename TFn>
void forEachPart(const Entity& root, const Entity& skip, TFn&& fn)
{
  if (root == skip)
    return;

  fn(root);
  const hierarchy::DescendantRange below = hierarchy::descendants(root);

  for (auto it = below.begin(); it != below.end(); ++it)
  {
    const Entity e = *it;

    if (e == skip)
    {
      it.skipChildren();
      continue;
    }

    fn(e);
  }
}

/**
 * Whether a box has an extent on the ground.
 * @param b the box
 * @return true when it has
 */
bool onGround(const Box3& b) { return b.front > b.back && b.half > 0.0f; }

} // namespace

AgentSpec specOf(const Entity& agent,
                 const AgentParams& params,
                 const std::optional<NavHitch>& hitch)
{
  AgentSpec s = params.spec;
  s.boxes.clear();
  s.trailer.reset();
  const glm::vec3& axle = params.axle;
  const VehicleComponent* vehicle =
      agent.getComponent<const VehicleComponent>();
  const float sink = vehicle ? vehicle->mostSink : 0.0f;
  const Entity towed =
      hitch && hitch->towed.isValid() ? hitch->towed : Entity{};

  // Its own colliders in its reference point's frame, heights from its
  // entity's origin.
  const glm::mat4 own =
      glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, axle.z)) *
      glm::inverse(hierarchy::worldMatrix(agent) *
                   glm::translate(glm::mat4(1.0f), axle));
  forEachPart(agent,
              towed,
              [&](const Entity& e)
              {
                const glm::mat4 inAgent = own * hierarchy::worldMatrix(e);
                forEachSolid(e,
                             [&](const glm::vec3& lo, const glm::vec3& hi)
                             {
                               const Box3 b = mountedBox(inAgent, lo, hi, sink);

                               if (onGround(b))
                                 s.boxes.push_back(b);
                             });
              });

  if (!towed.isValid())
    return s;

  // The trailer: its colliders where they are on it, from its axle.
  const glm::mat4 trailerFrame = glm::inverse(hierarchy::worldMatrix(towed));
  Towed trailer{.drawbar = hitch->drawbar, .hitchBehind = hitch->hitchBehind};
  forEachPart(towed,
              Entity{},
              [&](const Entity& e)
              {
                const glm::mat4 part = trailerFrame * hierarchy::worldMatrix(e);
                forEachSolid(e,
                             [&](const glm::vec3& lo, const glm::vec3& hi)
                             {
                               Box3 b = mountedBox(part, lo, hi, sink);

                               if (!onGround(b))
                                 return;

                               b.back -= hitch->axle;
                               b.front -= hitch->axle;
                               trailer.boxes.push_back(b);
                             });
              });

  if (!trailer.boxes.empty())
    s.trailer = std::move(trailer);

  return s;
}

} // namespace sfs::nav
