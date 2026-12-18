#include "engine/runtime/navigation/agentColliders.h"

#include "engine/core/components/boxCollider3DComponent.h"
#include "engine/core/components/capsuleCollider3DComponent.h"
#include "engine/core/components/navAgentComponent.h"
#include "engine/core/components/sphereCollider3DComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/runtime/navigation/agentKind.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicleParams.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/matrix_transform.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/matrix.hpp>
#include <glm/glm/trigonometric.hpp>

#include <algorithm>
#include <optional>

namespace sfs::nav
{

namespace
{

/**
 * Calls fn(lo, hi) with the corners bounding each solid collider on an
 * entity, in its own frame: a box's, a sphere's and an upright capsule's.
 * @param e the entity
 * @param fn what to call
 */
template <typename TFn>
void forEachSolid(const Entity& e, TFn&& fn)
{
  if (const auto* box = e.getComponent<const BoxCollider3DComponent>();
      box && !box->trigger)
    fn(box->offset - 0.5f * box->size, box->offset + 0.5f * box->size);

  if (const auto* sphere = e.getComponent<const SphereCollider3DComponent>();
      sphere && !sphere->trigger)
    fn(sphere->offset - glm::vec3(sphere->radius),
       sphere->offset + glm::vec3(sphere->radius));

  if (const auto* capsule = e.getComponent<const CapsuleCollider3DComponent>();
      capsule && !capsule->trigger)
  {
    const glm::vec3 half(capsule->radius,
                         capsule->radius,
                         std::max(0.5f * capsule->height, capsule->radius));
    fn(capsule->offset - half, capsule->offset + half);
  }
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
 * Rotation and position only: a part's scale stays in its own corners.
 * @param m a world matrix
 * @return it without its scale
 */
glm::mat4 unscaled(glm::mat4 m)
{
  for (int k = 0; k < 3; ++k)
    m[k] = glm::vec4(glm::normalize(glm::vec3(m[k])), 0.0f);

  return m;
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
                               const Box3 b = mountedBox(inAgent, lo, hi);

                               if (onGround(b))
                                 s.boxes.push_back(b);
                             });
              });

  if (!towed.isValid())
    return s;

  if (hitch->rigid)
  {
    // Mounted: its boxes join the agent's, in the agent's own level frame
    // from the reference point, as NavHitch::mount holds it.
    const glm::mat4 fromAxle =
        glm::translate(glm::mat4(1.0f), glm::vec3(-axle.x, -axle.y, 0.0f));
    const glm::mat4 held =
        hitch->mount ? *hitch->mount *
                           glm::inverse(unscaled(hierarchy::worldMatrix(towed)))
                     : glm::inverse(unscaled(hierarchy::worldMatrix(agent)));
    forEachPart(
        towed,
        Entity{},
        [&](const Entity& e)
        {
          const glm::mat4 part = fromAxle * (held * hierarchy::worldMatrix(e));
          forEachSolid(e,
                       [&](const glm::vec3& lo, const glm::vec3& hi)
                       { s.boxes.push_back(mountedBox(part, lo, hi)); });
        });
    return s;
  }

  // Swinging: one box bounding its colliders, from its axle, as it swings on
  // it.
  const glm::mat4 trailerFrame = glm::inverse(hierarchy::worldMatrix(towed));
  std::optional<Box3> box;
  forEachPart(towed,
              Entity{},
              [&](const Entity& e)
              {
                const glm::mat4 part = trailerFrame * hierarchy::worldMatrix(e);
                forEachSolid(e,
                             [&](const glm::vec3& lo, const glm::vec3& hi)
                             {
                               Box3 b = mountedBox(part, lo, hi);

                               if (!onGround(b))
                                 return;

                               b.back -= hitch->axle;
                               b.front -= hitch->axle;

                               if (!box)
                               {
                                 box = b;
                                 return;
                               }

                               const float right = std::min(
                                   box->shift - box->half, b.shift - b.half);
                               const float left = std::max(
                                   box->shift + box->half, b.shift + b.half);
                               box->back = std::min(box->back, b.back);
                               box->front = std::max(box->front, b.front);
                               box->half = 0.5f * (left - right);
                               box->shift = 0.5f * (left + right);
                               box->bottom = std::min(box->bottom, b.bottom);
                               box->top = std::max(box->top, b.top);
                             });
              });

  if (!box)
    return s;

  s.trailer = Towed{.box = *box,
                    .drawbar = hitch->drawbar,
                    .forwardLimit = glm::radians(hitch->forwardLimit),
                    .hitchBehind = hitch->hitchBehind,
                    .reverseLimit = glm::radians(hitch->reverseLimit)};
  return s;
}

} // namespace sfs::nav
