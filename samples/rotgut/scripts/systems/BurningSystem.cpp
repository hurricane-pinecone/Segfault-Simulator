#include "systems/BurningSystem.h"

#include <engine/core/components/transformComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/hierarchy/hierarchy.h>
#include <engine/core/particles/particleCurves.h>
#include <engine/core/particles/particleEffect.h>
#include <engine/core/particles/particleEngine.h>
#include <engine/core/types/blendMode.h>
#include <engine/runtime/facilities/assets.h>
#include <engine/runtime/facilities/graphics.h>
#include <engine/runtime/rendering/modules/particleModule.h>
#include "components/Burning.h"
#include "components/Knockback.h"
#include "components/Zombie.h"
#include "data/Body.h"
#include "data/EffectsSpec.h"
#include "data/Events.h"
#include "data/Random.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cstddef>
#include <random>

namespace rotgut
{

namespace
{
constexpr const char* FIRE = "rotgut.fire";
constexpr const char* FIRE_LYING = "rotgut.fireLying";
constexpr const char* EMBERS = "rotgut.embers";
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
  m_random = runRandom();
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

  sfs::ParticleModule* module = particles();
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
    if (module)
    {
      sfs::ParticleSpawnParams flames;
      flames.height = lying ? middle.z : transform.position.z;
      flames.aimAlongVelocity = false;
      module->spawnBurst(
          lying ? FIRE_LYING : FIRE, glm::vec2(middle), 0.0f, flames);
      flames.height = middle.z + (lying ? 0.2f : 0.6f);
      module->spawnBurst(EMBERS, glm::vec2(middle), 0.0f, flames);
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

      if (apart < CATCH_REACH && std::uniform_real_distribution<float>(
                                     0.0f, 1.0f)(m_random) < CATCH_CHANCE)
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

sfs::ParticleModule* BurningSystem::particles()
{
  sfs::ParticleModule* module = graphics().module<sfs::ParticleModule>();

  if (!module || m_registered)
    return module;

  m_registered = true;
  static const EffectsSpec noEffects;
  const EffectsSpec* found = assets().find<EffectsSpec>("effects");
  const EffectsSpec& effects = found ? *found : noEffects;

  // Tongues of flame licking up the body: born white-hot, they stretch as
  // they rise, burn orange, then red, and die out.
  sfs::ParticleEffectDesc fire;
  fire.shape = sfs::EmissionShape::Circle;
  fire.shapeRadius = 0.2f;
  fire.burstCount = 4;
  fire.startHeight = sfs::FloatRange::of(0.0f, 1.3f);
  fire.lifetime = sfs::FloatRange::of(0.22f, 0.45f);
  fire.speed = sfs::FloatRange::of(0.0f, 0.3f);
  fire.launchHeightSpeed = sfs::FloatRange::of(1.6f, 3.0f);
  fire.size = sfs::FloatRange::of(0.16f, 0.32f);
  fire.sizeOverLife = sfs::Curve::linear(1.0f, 0.35f);
  fire.stretch = 0.09f;
  fire.rotation = sfs::FloatRange::of(-3.14f, 3.14f);
  fire.texture = effects.flame;
  fire.colorOverLife = sfs::Gradient{}
                           .add(0.0f, glm::vec3(2.2f, 1.7f, 0.9f))
                           .add(0.3f, glm::vec3(1.9f, 0.75f, 0.15f))
                           .add(0.75f, glm::vec3(0.8f, 0.14f, 0.02f))
                           .add(1.0f, glm::vec3(0.2f, 0.03f, 0.0f));
  fire.alphaOverLife = sfs::Curve::linear(0.85f, 0.0f);
  fire.blend = sfs::BlendMode::Additive;
  fire.maxParticles = 12;
  module->registerEffect(FIRE, fire);

  // The same flames over a body lying down: low, spread along it.
  sfs::ParticleEffectDesc lying = fire;
  lying.shapeRadius = 0.45f;
  lying.startHeight = sfs::FloatRange::of(-0.1f, 0.25f);
  module->registerEffect(FIRE_LYING, lying);

  // Embers: hot specks thrown up, drifting, streaking.
  sfs::ParticleEffectDesc embers;
  embers.shape = sfs::EmissionShape::Circle;
  embers.shapeRadius = 0.25f;
  embers.burstCount = 1;
  embers.lifetime = sfs::FloatRange::of(0.5f, 1.1f);
  embers.speed = sfs::FloatRange::of(0.3f, 1.2f);
  embers.launchHeightSpeed = sfs::FloatRange::of(1.5f, 3.5f);
  embers.size = sfs::FloatRange::of(0.025f, 0.05f);
  embers.stretch = 0.03f;
  embers.colorOverLife = sfs::Gradient::twoStop(
      glm::vec3(6.0f, 3.0f, 0.8f), glm::vec3(2.0f, 0.3f, 0.05f));
  embers.alphaOverLife = sfs::Curve::linear(1.0f, 0.0f);
  embers.blend = sfs::BlendMode::Additive;
  embers.maxParticles = 4;
  module->registerEffect(EMBERS, embers);
  return module;
}

} // namespace rotgut
