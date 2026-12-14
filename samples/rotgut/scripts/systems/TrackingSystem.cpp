#include "systems/TrackingSystem.h"

#include <engine/core/components/characterController3DComponent.h>
#include <engine/core/components/rigidBody3DComponent.h>
#include <engine/core/components/transformComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/query.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/math/vectors.h>
#include <engine/core/rendering/camera.h>
#include <engine/runtime/facilities/physics3D.h>
#include <engine/runtime/systems/raycastHit3D.h>
#include "components/Knockback.h"
#include "components/Mover.h"
#include "components/Tracker.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

namespace rotgut
{

namespace
{
constexpr uint32_t NONE = std::numeric_limits<uint32_t>::max();
// Looking ahead for things in the way: how often, how far, at what height,
// and from how far out of its middle (clear of its own capsule).
constexpr float FEEL_INTERVAL = 0.25f;
constexpr float FEEL_REACH = 1.1f;
constexpr float FEEL_HEIGHT = 0.5f;
constexpr float BODY_RADIUS = 0.4f;
// Seconds it keeps going round once it finds something in its way.
constexpr float DETOUR_TIME = 0.7f;
// How hard the pack pushes apart, against going after the prey.
constexpr float SEPARATION = 1.6f;
} // namespace

void TrackingSystem::create()
{
  registerComponent<Tracker>();
  registerComponent<sfs::TransformComponent>();
  registerComponent<sfs::CharacterController3DComponent>();
  m_heads.assign(GRID * GRID, NONE);
}

void TrackingSystem::update(double deltaTime)
{
  const float dt = static_cast<float>(deltaTime);
  std::fill(m_heads.begin(), m_heads.end(), NONE);
  m_cells.clear();

  for (const sfs::TransformComponent& transform :
       getEntities<sfs::With<Tracker, sfs::CharacterController3DComponent>,
                   const sfs::TransformComponent>())
  {
    const glm::vec2 at(transform.position);
    const int cell = cellOf(at);
    m_cells.push_back({at, cell < 0 ? NONE : m_heads[cell]});

    if (cell >= 0)
      m_heads[cell] = static_cast<uint32_t>(m_cells.size() - 1);
  }

  const auto prey =
      registry->query<const Prey, const sfs::TransformComponent>();
  uint32_t index = 0;

  for (auto [entity, tracker, transform, body] :
       getEntities<Tracker,
                   const sfs::TransformComponent,
                   sfs::CharacterController3DComponent>())
  {
    const uint32_t self = index++;
    const glm::vec2 at(transform.position);

    // Down or reeling, its legs don't carry it: it hunts nothing for now.
    if (entity.hasComponent<KnockedDown>() || entity.hasComponent<Staggered>())
    {
      tracker.inReach = false;
      continue;
    }

    // The nearest prey.
    tracker.prey = {};
    glm::vec2 toPrey{0.0f};
    float nearest = std::numeric_limits<float>::max();

    for (auto [hunted, tag, where] : prey)
    {
      const glm::vec2 to = glm::vec2(where.position) - at;
      const float distance = glm::length(to);

      if (distance < nearest)
      {
        nearest = distance;
        toPrey = to;
        tracker.prey = hunted;
      }
    }

    const bool hunting = tracker.prey.isValid();
    tracker.distance = hunting ? nearest : 0.0f;
    tracker.inReach = hunting && nearest < tracker.reach;

    glm::vec2 heading =
        hunting && nearest > 1e-3f ? toPrey / nearest : glm::vec2(0.0f);
    steerAround(entity, tracker, transform.position, heading, dt);
    heading += separation(at, self) * SEPARATION;
    const float length = glm::length(heading);
    const glm::vec2 move =
        tracker.inReach || length < 1e-3f
            ? glm::vec2(0.0f)
            : heading / std::max(length, 1.0f) * tracker.speed;
    body.velocity = move;

    // Standing at its prey, it faces it.
    if (Mover* mover = entity.getComponent<Mover>())
      mover->look = tracker.inReach ? toPrey : glm::vec2(0.0f);
  }
}

int TrackingSystem::cellOf(const glm::vec2& position)
{
  const int x =
      static_cast<int>(std::floor(position.x / PERSONAL_SPACE)) + GRID / 2;
  const int y =
      static_cast<int>(std::floor(position.y / PERSONAL_SPACE)) + GRID / 2;
  return x < 0 || y < 0 || x >= GRID || y >= GRID ? -1 : y * GRID + x;
}

glm::vec2 TrackingSystem::separation(const glm::vec2& position,
                                     uint32_t self) const
{
  glm::vec2 push{0.0f};
  const int cell = cellOf(position);

  if (cell < 0)
    return push;

  const int cx = cell % GRID, cy = cell / GRID;

  for (int y = std::max(cy - 1, 0); y <= std::min(cy + 1, GRID - 1); ++y)
    for (int x = std::max(cx - 1, 0); x <= std::min(cx + 1, GRID - 1); ++x)
      for (uint32_t i = m_heads[y * GRID + x]; i != NONE; i = m_cells[i].next)
      {
        if (i == self)
          continue;

        const glm::vec2 away = position - m_cells[i].position;
        const float distance = glm::length(away);

        if (distance < PERSONAL_SPACE && distance > 1e-4f)
          push += away / distance * (1.0f - distance / PERSONAL_SPACE);
      }

  return push;
}

void TrackingSystem::steerAround(const sfs::Entity& entity,
                                 Tracker& tracker,
                                 const glm::vec3& position,
                                 glm::vec2& heading,
                                 float dt)
{
  tracker.detourFor = std::max(tracker.detourFor - dt, 0.0f);
  tracker.feelIn -= dt;

  if (tracker.feelIn <= 0.0f && glm::length(heading) > 0.1f)
  {
    tracker.feelIn = FEEL_INTERVAL;
    const glm::vec3 ahead(glm::normalize(heading), 0.0f);
    const glm::vec3 from =
        position + glm::vec3(0.0f, 0.0f, FEEL_HEIGHT) + ahead * BODY_RADIUS;
    const std::optional<sfs::RaycastHit3D> hit =
        physics().raycast(sfs::Ray{from, ahead}, FEEL_REACH);

    // Only what stands still is gone round: the pack keeps apart by
    // separation, its prey is what it's after, and loose bits get trodden
    // over.
    const sfs::Entity felt =
        hit ? registry->getEntity(hit->entity) : sfs::Entity();

    if (hit && !felt.hasComponent<sfs::RigidBody3DComponent>() &&
        !felt.hasComponent<sfs::CharacterController3DComponent>())
    {
      const glm::vec2 normal =
          sfs::math::normalizeOr(glm::vec2(hit->normal), -glm::vec2(ahead));
      glm::vec2 along = sfs::math::leftOf(normal);

      // Round the side nearer the way it wants to go.
      if (glm::dot(along, heading) < 0.0f)
        along = -along;

      tracker.detour = along;
      tracker.detourFor = DETOUR_TIME;
    }
  }

  if (tracker.detourFor > 0.0f)
    heading = glm::normalize(tracker.detour + heading * 0.25f);
}

} // namespace rotgut
