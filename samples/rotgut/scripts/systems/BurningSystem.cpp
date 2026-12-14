#include "systems/BurningSystem.h"

#include <engine/core/components/transformComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/hierarchy/hierarchy.h>
#include <engine/core/math/randomDraws.h>
#include <engine/core/particles/particleEngine.h>
#include <engine/core/util/random.h>
#include <engine/runtime/facilities/assets.h>
#include <engine/runtime/facilities/particles.h>
#include "components/Burning.h"
#include "components/Knockback.h"
#include "components/Zombie.h"
#include "data/Body.h"
#include "data/EffectsSpec.h"
#include "data/Events.h"
#include "data/Settings.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cstddef>

namespace rotgut
{

namespace
{
// Seconds between a fire's bites, and between its flares.
constexpr float TICK = 0.25f;
constexpr float FLARE = 0.06f;
// How near another zombie must press to catch, metres, and how likely it is
// to at each flare.
constexpr float CATCH_REACH = 0.9f;
constexpr float CATCH_CHANCE = 0.06f;
// What a fire caught from another is: shorter, as hot.
constexpr float CAUGHT_SHARE = 0.7f;
// The most fires one zombie burns with at once.
constexpr int MOST_STACKS = 5;
// How high on a zombie the fire bites (its middle), metres.
constexpr float MIDDLE = 1.0f;
} // namespace

void BurningSystem::create()
{
  m_random = sfs::random::Stream::named("fire");
  registerComponent<Burning>();
  registerComponent<Zombie>();
  registerComponent<sfs::TransformComponent>();
  events().on<ZombieShotEvent>(this, &BurningSystem::onZombieShot);
}

void BurningSystem::update(double deltaTime)
{
  const float dt = static_cast<float>(deltaTime);

  if (dt <= 0.0f)
    return;

  // How it looks: none drawn where the scene has no settings.
  const Settings* settings = registry->sceneData<const Settings>();
  const EffectsSpec* effects =
      settings ? &settings->effects.getOrDefault() : nullptr;
  const auto zombies =
      registry->query<const Zombie, const sfs::TransformComponent>();

  for (auto [entity, burning, zombie, transform] :
       getEntities<Burning, const Zombie, const sfs::TransformComponent>())
  {
    if (burning.left <= 0.0f)
      continue;

    burning.left -= dt;
    burning.tick -= dt;
    burning.flare -= dt;
    const bool dead = zombie.state == ZombieState::Dead;
    // Down (dead, knocked flat, or crawling legless), it burns where its
    // body lies, not where it stood: the body falls away from its feet.
    const bool lying = dead || zombie.state == ZombieState::Crawling ||
                       entity.hasComponent<KnockedDown>();
    const sfs::Entity& torso =
        zombie.parts[static_cast<std::size_t>(Part::Torso)];

    if (lying && !torso.isValid())
    {
      burning.left = 0.0f;
      continue;
    }

    const glm::vec3 middle =
        lying ? glm::vec3(sfs::hierarchy::worldMatrix(torso)[3])
              : transform.position + glm::vec3(0.0f, 0.0f, MIDDLE);

    if (burning.tick <= 0.0f && !dead)
    {
      burning.tick += TICK;
      send(ZombieShotEvent{entity,
                           middle,
                           glm::vec3(0.0f, 0.0f, 1.0f),
                           burning.damage * burning.stacks * TICK,
                           false,
                           false,
                           0.0f,
                           0.0f,
                           true});
    }

    if (burning.flare > 0.0f)
      continue;

    burning.flare += FLARE;

    // Flames up the whole body (from its feet), and now and then an ember.
    if (effects)
    {
      sfs::ParticleSpawnParams upward;
      upward.aimAlongVelocity = false;
      const glm::vec3 base(
          glm::vec2(middle), lying ? middle.z : transform.position.z);
      particles().burst(
          lying ? effects->fireLying : effects->fire, base, upward);
      const glm::vec3 above(
          glm::vec2(middle), middle.z + (lying ? 0.2f : 0.6f));
      particles().burst(effects->embers, above, upward);
    }

    if (dead)
      continue;

    // Those pressed against it may catch.
    for (auto [other, state, where] : zombies)
    {
      if (other == entity || state.state == ZombieState::Dead)
        continue;

      const float apart = glm::distance(
          glm::vec2(where.position), glm::vec2(transform.position));

      if (apart < CATCH_REACH && sfs::math::random01(m_random) < CATCH_CHANCE)
        m_caught.push_back(
            {other, burning.left * CAUGHT_SHARE, burning.damage});
    }
  }

  for (const Catch& caught : m_caught)
    ignite(caught.zombie, caught.seconds, caught.damage);

  m_caught.clear();
}

void BurningSystem::ignite(const sfs::Entity& zombie,
                           float seconds,
                           float damage)
{
  if (seconds <= 0.0f)
    return;

  if (Burning* burning = zombie.getComponent<Burning>())
  {
    // Burnt out, it starts again from one fire.
    burning->stacks =
        burning->left > 0.0f ? std::min(burning->stacks + 1, MOST_STACKS) : 1;
    burning->left = std::max(burning->left, seconds);
    burning->damage = std::max(burning->damage, damage);
    return;
  }

  zombie.addComponent<Burning>(Burning{seconds, damage, 1, TICK, 0.0f});
}

void BurningSystem::onZombieShot(const ZombieShotEvent& shot)
{
  if (shot.burn > 0.0f && shot.zombie.isValid())
    ignite(shot.zombie, shot.burn, shot.burnDamage);
}

} // namespace rotgut
