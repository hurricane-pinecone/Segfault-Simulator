#include "services/DeathService.h"

#include <engine/core/components/capsuleCollider3DComponent.h>
#include <engine/core/components/characterController3DComponent.h>
#include <engine/core/components/lifespanComponent.h>
#include <engine/core/components/ragdollComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/runtime/facilities/assets.h>
#include <engine/runtime/facilities/prefabs.h>
#include "components/Dead.h"
#include "components/Knockback.h"
#include "components/Mover.h"
#include "components/Remains.h"
#include "components/Tracker.h"
#include "components/Voice.h"
#include "data/Events.h"
#include "data/GoreSpec.h"
#include "data/Settings.h"
#include "data/Throw.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>

namespace rotgut
{

namespace
{
// How fast a shot throws the whole body, m/s for each point of its damage: a
// pistol round only slumps it, a sniper round knocks it flat a few metres
// back, and a point-blank shotgun blast (every pellet adds its own) launches
// it.
constexpr float BODY_PUSH = 0.035f;
// How much faster than that it throws the part it hit.
constexpr float PART_PUSH = 0.06f;
// How much it lifts a body for each m/s it throws it along.
constexpr float LIFT = 0.5f;
} // namespace

void DeathService::create()
{
  events().on<CompanionLostEvent>(this, &DeathService::onCompanionLost);
  events().on<CorpseShotEvent>(this, &DeathService::onCorpseShot);
  events().on<PlayerDiedEvent>(this, &DeathService::onPlayerDied);
  events().on<ZombieKilledEvent>(this, &DeathService::onZombieKilled);
}

void DeathService::fall(const sfs::Entity& body)
{
  body.removeComponent<Tracker>();
  body.removeComponent<Prey>();
  body.removeComponent<Mover>();
  body.removeComponent<Voice>();
  body.removeComponent<Shove>();
  body.removeComponent<Staggered>();
  body.removeComponent<KnockedDown>();
  body.addComponent<Dead>(Dead{});

  if (!body.hasComponent<Settling>())
    body.addComponent<Settling>();

  body.removeComponent<sfs::CapsuleCollider3DComponent>();
  body.removeComponent<sfs::CharacterController3DComponent>();

  if (const sfs::Entity ragdoll = ragdollOf(body); ragdoll.isValid())
    ragdoll.getComponent<sfs::RagdollComponent>()->simulating = true;
}

void DeathService::onCompanionLost(const CompanionLostEvent& lost)
{
  if (lost.companion.isValid())
    fall(lost.companion);
}

void DeathService::onCorpseShot(const CorpseShotEvent& shot)
{
  if (shot.zombie.isValid())
    push(shot.zombie, shot.point, shot.direction, shot.damage);
}

void DeathService::onPlayerDied(const PlayerDiedEvent& died)
{
  if (died.player.isValid())
    fall(died.player);
}

void DeathService::onZombieKilled(const ZombieKilledEvent& killed)
{
  if (!killed.zombie.isValid())
    return;

  if (killed.exploded)
  {
    prefabs().despawn(killed.zombie);
    return;
  }

  fall(killed.zombie);
  push(killed.zombie, killed.point, killed.direction, killed.damage);
  const Settings* settings = sceneData<const Settings>();

  if (!settings)
    return;

  killed.zombie.addComponent<Remains>(Remains{RemainsKind::Corpse});
  killed.zombie.addComponent<sfs::LifespanComponent>(
      sfs::LifespanComponent{settings->gore.getOrDefault().corpseTime});
}

void DeathService::push(const sfs::Entity& body,
                        const glm::vec3& point,
                        const glm::vec3& direction,
                        float damage)
{
  const glm::vec2 flat(direction);

  if (damage <= 0.0f || glm::length(flat) < 1e-4f)
    return;

  // Along the ground the shot went, and a little up.
  const glm::vec3 along(glm::normalize(flat), LIFT);
  throwRagdoll(
      body, point, along * (damage * BODY_PUSH), along * (damage * PART_PUSH));
}

} // namespace rotgut
