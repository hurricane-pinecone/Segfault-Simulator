#include "systems/SurvivorSystem.h"

#include <engine/core/components/transformComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/query.h>
#include <engine/core/ecs/queryView.h>
#include "components/Companion.h"
#include "components/Leader.h"
#include "components/Survivor.h"
#include "components/Tracker.h"
#include "data/Events.h"
#include "data/Party.h"
#include "data/Progress.h"
#include "data/SurvivorSpec.h"
#include "data/Upgrades.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace rotgut
{

namespace
{
// How near the player must stand to help a downed companion up, metres.
constexpr float REVIVE_REACH = 1.8f;
// What they get up with: a share of their health, and a moment's grace.
constexpr float REVIVED_HEALTH = 0.4f;
constexpr float REVIVED_GRACE = 2.0f;
} // namespace

void SurvivorSystem::create()
{
  registerComponent<Survivor>();
  registerComponent<sfs::TransformComponent>();
  events().on<UpgradeChosenEvent>(this, &SurvivorSystem::onUpgradeChosen);
  events().on<SurvivorBlastedEvent>(this, &SurvivorSystem::onSurvivorBlasted);
  events().on<ZombieStrikeEvent>(this, &SurvivorSystem::onZombieStrike);
}

void SurvivorSystem::update(double deltaTime)
{
  const float dt = static_cast<float>(deltaTime);
  const Party* party = registry->sceneData<const Party>();
  const Progress* progress = registry->sceneData<const Progress>();
  const uint64_t taken = party ? party->upgrades : 0;
  const float toughness =
      progress ? 20.0f * levelOf(*progress, MetaUpgrade::Toughness) : 0.0f;

  // The player, who gets the downed up.
  glm::vec2 helper{0.0f};
  bool helping = false;

  for (auto [survivor, transform] : registry
                                        ->query<sfs::With<Leader>,
                                                const Survivor,
                                                const sfs::TransformComponent>()
                                        .components())
    if (survivor.alive)
    {
      helper = glm::vec2(transform.position);
      helping = true;
    }

  m_revived.clear();
  m_lost.clear();

  for (auto [entity, survivor, transform] :
       getEntities<Survivor, const sfs::TransformComponent>())
  {
    // Their body, as their spec and the upgrades make it: more health at
    // full comes with that much more health.
    const SurvivorSpec& spec = survivor.spec.getOrDefault();
    const float maxHealth =
        spec.health + toughness + 25.0f * countOf(taken, Upgrade::ThickSkin);

    if (!survivor.ready)
    {
      survivor.ready = true;
      survivor.maxHealth = maxHealth;
      survivor.health = maxHealth;
    }
    else if (maxHealth > survivor.maxHealth && survivor.alive)
      survivor.health += maxHealth - survivor.maxHealth;

    survivor.maxHealth = maxHealth;
    survivor.speed =
        spec.speed * std::pow(1.12f, countOf(taken, Upgrade::Adrenaline));

    if (!survivor.alive)
      continue;

    survivor.grace = std::max(survivor.grace - dt, 0.0f);

    if (survivor.bleeding <= 0.0f)
      continue;

    // Down: the player standing by gets them up, and they don't bleed while
    // they're helped; left alone, the help they've had wears off.
    const bool helped = helping && glm::distance(glm::vec2(transform.position),
                                                 helper) <= REVIVE_REACH;

    if (helped)
      survivor.revive += dt;
    else
    {
      survivor.revive = std::max(survivor.revive - dt, 0.0f);
      survivor.bleeding -= dt;
    }

    if (survivor.revive >= REVIVE_TIME)
    {
      survivor.bleeding = 0.0f;
      survivor.revive = 0.0f;
      survivor.health = survivor.maxHealth * REVIVED_HEALTH;
      survivor.grace = REVIVED_GRACE;
      m_revived.push_back(entity);
    }
    else if (survivor.bleeding <= 0.0f)
    {
      survivor.bleeding = 0.0f;
      survivor.alive = false;
      m_lost.push_back(entity);
    }
  }

  for (const sfs::Entity& up : m_revived)
  {
    up.removeComponent<Downed>();
    up.addComponent<Prey>(Prey{});
    send(SurvivorRevivedEvent{up});
  }

  for (const sfs::Entity& gone : m_lost)
  {
    gone.removeComponent<Downed>();
    const auto* transform = gone.getComponent<const sfs::TransformComponent>();
    send(CompanionLostEvent{
        gone, transform ? transform->position : glm::vec3(0.0f)});
  }
}

void SurvivorSystem::hurt(const sfs::Entity& target,
                          float damage,
                          const glm::vec3& from)
{
  Survivor* survivor =
      target.isValid() ? target.getComponent<Survivor>() : nullptr;

  if (!survivor || survivor->invulnerable || !survivor->alive ||
      survivor->bleeding > 0.0f || survivor->grace > 0.0f)
    return;

  survivor->health = std::max(survivor->health - damage, 0.0f);
  survivor->grace = survivor->spec.getOrDefault().hurtGrace;
  const bool companion = target.hasComponent<Companion>();

  if (!companion)
    send(PlayerHurtEvent{damage, from});

  if (survivor->health > 0.0f)
    return;

  const auto* transform = target.getComponent<const sfs::TransformComponent>();
  const glm::vec3 position = transform ? transform->position : glm::vec3(0.0f);

  if (!companion)
  {
    survivor->alive = false;
    send(PlayerDiedEvent{target, position});
    return;
  }

  // Down: the zombies leave them for the living.
  survivor->bleeding = BLEED_OUT;
  survivor->revive = 0.0f;
  target.removeComponent<Prey>();
  target.addComponent<Downed>(Downed{});
  send(SurvivorDownedEvent{target, position});
}

void SurvivorSystem::onSurvivorBlasted(const SurvivorBlastedEvent& blasted)
{
  hurt(blasted.target, blasted.damage, blasted.from);
}

void SurvivorSystem::onUpgradeChosen(const UpgradeChosenEvent& chosen)
{
  if (chosen.offer.upgrade != Upgrade::Bandages)
    return;

  for (Survivor& survivor : getEntities<Survivor>())
    if (survivor.alive && survivor.bleeding <= 0.0f)
      survivor.health = survivor.maxHealth;
}

void SurvivorSystem::onZombieStrike(const ZombieStrikeEvent& strike)
{
  hurt(strike.target, strike.damage, strike.from);
}

} // namespace rotgut
