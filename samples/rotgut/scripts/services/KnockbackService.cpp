#include "services/KnockbackService.h"

#include <engine/core/components/transformComponent.h>
#include <engine/core/ecs/entity.h>
#include "components/Knockback.h"
#include "components/Survivor.h"
#include "components/Zombie.h"
#include "data/Events.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>

namespace rotgut
{

namespace
{
// How fast a hit shoves a zombie of heft 1, m/s for each point of damage
// (times its push): a pistol round staggers it, a point-blank shotgun blast
// or a blast near by throws it down.
constexpr float SHOVE_PER_DAMAGE = 0.045f;
// How hard the living are to shove, against a zombie.
constexpr float SURVIVOR_HEFT = 1.5f;
} // namespace

void KnockbackService::create()
{
  events().on<SurvivorBlastedEvent>(this, &KnockbackService::onSurvivorBlasted);
  events().on<ZombieShotEvent>(this, &KnockbackService::onZombieShot);
  events().on<ZombieStrikeEvent>(this, &KnockbackService::onZombieStrike);
}

void KnockbackService::onSurvivorBlasted(const SurvivorBlastedEvent& blasted)
{
  if (blasted.knock <= 0.0f || !blasted.target.isValid())
    return;

  const auto* transform =
      blasted.target.getComponent<const sfs::TransformComponent>();

  if (!transform)
    return;

  glm::vec2 away = glm::vec2(transform->position) - glm::vec2(blasted.from);
  away =
      glm::length(away) > 1e-3f ? glm::normalize(away) : glm::vec2(1.0f, 0.0f);
  shove(blasted.target,
        transform->position,
        glm::vec3(away, 0.0f) * (blasted.knock / SURVIVOR_HEFT));
}

void KnockbackService::onZombieShot(const ZombieShotEvent& shot)
{
  if (shot.fire || !shot.zombie.isValid())
    return;

  const Zombie* zombie = shot.zombie.getComponent<const Zombie>();

  if (!zombie || !zombie->ready || zombie->state == ZombieState::Dead)
    return;

  const float heft = std::max(zombie->spec.getOrDefault().heft, 0.1f);
  shove(shot.zombie,
        shot.point,
        shot.direction * (shot.damage * shot.push * SHOVE_PER_DAMAGE / heft));
}

void KnockbackService::onZombieStrike(const ZombieStrikeEvent& strike)
{
  if (strike.knock <= 0.0f || !strike.target.isValid() ||
      !strike.target.hasComponent<Survivor>())
    return;

  const auto* transform =
      strike.target.getComponent<const sfs::TransformComponent>();

  if (!transform)
    return;

  glm::vec2 away = glm::vec2(transform->position) - glm::vec2(strike.from);
  away =
      glm::length(away) > 1e-3f ? glm::normalize(away) : glm::vec2(1.0f, 0.0f);
  shove(strike.target,
        transform->position,
        glm::vec3(away, 0.0f) * (strike.knock / SURVIVOR_HEFT));
}

void KnockbackService::shove(const sfs::Entity& body,
                             const glm::vec3& point,
                             const glm::vec3& velocity)
{
  if (!body.hasComponent<Shove>())
    body.addComponent<Shove>();

  Shove& shoved = *body.getComponent<Shove>();
  shoved.velocity += velocity;
  const float hard = glm::length(velocity);

  if (hard > shoved.hardest)
  {
    shoved.hardest = hard;
    shoved.point = point;
  }
}

} // namespace rotgut
