#include "systems/ExplosiveSystem.h"

#include <engine/core/components/contactReportComponent.h>
#include <engine/core/components/lifespanComponent.h>
#include <engine/core/components/meshRendererComponent.h>
#include <engine/core/components/particleEmitterComponent.h>
#include <engine/core/components/ragdollComponent.h>
#include <engine/core/components/rigidBody3DComponent.h>
#include <engine/core/components/transformComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/query.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/hierarchy/hierarchy.h>
#include <engine/core/math/randomDraws.h>
#include <engine/core/math/vectors.h>
#include <engine/core/util/random.h>
#include <engine/runtime/facilities/physics3D.h>
#include <engine/runtime/facilities/prefabs.h>
#include <engine/runtime/systems/collisionWorld3D.h>
#include "components/Dead.h"
#include "components/Explosive.h"
#include "components/Knockback.h"
#include "components/Remains.h"
#include "components/Survivor.h"
#include "components/Zombie.h"
#include "data/Body.h"
#include "data/Events.h"
#include "data/Firing.h"
#include "data/Throw.h"

#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/gtc/constants.hpp>

#include <algorithm>
#include <cstddef>

namespace rotgut
{

namespace
{
// How much of a blast's damage reaches its edge (all of it at its middle).
constexpr float EDGE_SHARE = 0.35f;
// How hard a blast shoves zombies, against a round of the same damage.
constexpr float BLAST_PUSH = 2.0f;
// How much of a blast survivors take, and how hard it throws them, m/s.
constexpr float SURVIVOR_SHARE = 0.35f;
constexpr float SURVIVOR_KNOCK = 7.0f;
// How hard it throws what lies loose at its middle, m/s, and how much up: a
// corpse's lift along the ground, and how far below the blast the rest are
// thrown from, metres.
constexpr float LOOSE_THROW = 10.0f;
constexpr float LOOSE_LIFT = 0.6f;
constexpr float LOOSE_UPWARDS = 1.0f;
// How far a corpse's body may lie from where it fell, metres.
constexpr float BODY_REACH = 1.5f;
// The shortest and longest fuse a blast lights in another explosive.
constexpr float CHAIN_SHORTEST = 0.12f;
constexpr float CHAIN_LONGEST = 0.45f;
// How fast a car's parts fly off, m/s, how much up, and how they spin.
constexpr float PART_SLOWEST = 7.0f;
constexpr float PART_FASTEST = 14.0f;
constexpr float PART_LIFT = 0.8f;
constexpr float PART_SPIN = 9.0f;
// How long flung parts lie about, seconds.
constexpr float PART_LIFE = 45.0f;
// What a wreck's paint burns to.
const glm::vec4 BURNT{0.12f, 0.11f, 0.1f, 1.0f};
// How high above its feet an explosive's blast goes off, metres.
constexpr float BLAST_HEIGHT = 0.5f;
// How big a blast feels, for each point of its damage.
constexpr float FELT_PER_DAMAGE = 1.0f / 150.0f;
} // namespace

void ExplosiveSystem::create()
{
  m_random = sfs::random::Stream::named("explosions");
  registerComponent<Explosive>();
  events().on<ExplosionEvent>(this, &ExplosiveSystem::onExplosion);
  events().on<ExplosiveHitEvent>(this, &ExplosiveSystem::onExplosiveHit);
  events().on<SpentExplosiveRestoredEvent>(
      this, &ExplosiveSystem::onSpentExplosiveRestored);
  events().on<ZombieKilledEvent>(this, &ExplosiveSystem::onZombieKilled);
}

void ExplosiveSystem::update(double deltaTime)
{
  const float dt = static_cast<float>(deltaTime);
  m_going.clear();

  for (auto [entity, explosive] : getEntities<Explosive>())
  {
    if (!explosive.lit)
      continue;

    explosive.burning -= dt;

    if (explosive.burning <= 0.0f)
      m_going.push_back(entity);
  }

  for (const sfs::Entity& entity : m_going)
    if (const Explosive* explosive = entity.getComponent<const Explosive>())
      detonate(entity, *explosive);
}

void ExplosiveSystem::burnOut(const sfs::Entity& entity)
{
  m_parts.clear();

  for (const sfs::Entity node : sfs::hierarchy::descendants(entity))
  {
    if (node.hasComponent<Debris>())
      m_parts.push_back(node);
    else if (auto* shown = node.getComponent<sfs::MeshRendererComponent>())
      shown->tint = BURNT;
  }
}

void ExplosiveSystem::detonate(const sfs::Entity& entity,
                               const Explosive& explosive)
{
  const glm::vec3 at = sfs::hierarchy::worldPosition(entity) +
                       glm::vec3(0.0f, 0.0f, BLAST_HEIGHT);
  send(ExplosionEvent{at, explosive.radius, explosive.damage, true});

  if (!explosive.leavesWreck)
  {
    prefabs().despawn(entity);
    return;
  }

  // Its parts torn off and flung out from its middle, spinning; what's left
  // burnt black, still burning.
  burnOut(entity);

  for (const sfs::Entity& part : m_parts)
  {
    auto* body = part.getComponent<sfs::RigidBody3DComponent>();

    if (!body)
      continue;

    const glm::vec3 from = sfs::hierarchy::worldPosition(part);
    glm::vec2 out = glm::vec2(from) - glm::vec2(at);
    out = sfs::math::normalizeOr(out, glm::vec2(1.0f, 0.0f));
    sfs::hierarchy::setParentKeepWorld(part, sfs::Entity());
    body->kinematic = false;
    body->velocity =
        glm::normalize(glm::vec3(out, PART_LIFT)) *
        sfs::math::randomRange(m_random, PART_SLOWEST, PART_FASTEST);
    body->angularVelocity = sfs::math::randomInSphere(m_random, PART_SPIN);
    part.getComponent<Debris>()->flying = true;
    part.addComponent<sfs::ContactReportComponent>();
    part.addComponent<Remains>(Remains{RemainsKind::Wreck});
    part.addComponent<sfs::LifespanComponent>(
        sfs::LifespanComponent{PART_LIFE});
  }

  if (auto* flames = entity.getComponent<sfs::ParticleEmitterComponent>())
    flames->enabled = true;

  entity.removeComponent<Explosive>();
}

void ExplosiveSystem::light(const sfs::Entity& entity,
                            Explosive& explosive,
                            float fuse)
{
  if (explosive.lit)
  {
    explosive.burning = std::min(explosive.burning, fuse);
    return;
  }

  explosive.lit = true;
  explosive.burning = std::min(explosive.fuse, fuse);

  if (auto* flames = entity.getComponent<sfs::ParticleEmitterComponent>())
    flames->enabled = true;
}

void ExplosiveSystem::onExplosion(const ExplosionEvent& explosion)
{
  const float radius = std::max(explosion.radius, 0.1f);
  // How much of it reaches `distance` out: all at its middle, a share at
  // its edge, none past.
  const auto reach = [&](float distance)
  {
    return distance > radius
               ? 0.0f
               : EDGE_SHARE + (1.0f - EDGE_SHARE) * (1.0f - distance / radius);
  };
  const auto awayFrom = [&](const glm::vec3& point)
  {
    const glm::vec2 out = glm::vec2(point) - glm::vec2(explosion.position);
    return sfs::math::normalizeOr(out, glm::vec2(1.0f, 0.0f));
  };

  for (auto [entity, zombie, transform] :
       registry->query<const Zombie, const sfs::TransformComponent>())
  {
    if (zombie.state == ZombieState::Dead || !zombie.ready)
      continue;

    // Its middle: where its body lies if it's down.
    const sfs::Entity& torso =
        zombie.parts[static_cast<std::size_t>(Part::Torso)];
    const glm::vec3 middle =
        entity.hasComponent<KnockedDown>() && torso.isValid()
            ? sfs::hierarchy::worldPosition(torso)
            : transform.position + glm::vec3(0.0f, 0.0f, 1.0f);
    const float share = reach(glm::distance(middle, explosion.position));

    if (share <= 0.0f)
      continue;

    const bool near = share > 0.75f;
    send(ZombieShotEvent{entity,
                         middle,
                         glm::normalize(glm::vec3(awayFrom(middle), 0.6f)),
                         explosion.damage * share,
                         near,
                         true,
                         explosion.fiery && explosion.ignites && share > 0.5f
                             ? BURN_SECONDS
                             : 0.0f,
                         BURN_DAMAGE,
                         false,
                         BLAST_PUSH});
  }

  for (auto [entity, survivor, transform] :
       registry->query<const Survivor, const sfs::TransformComponent>())
  {
    const glm::vec3 middle = transform.position + glm::vec3(0.0f, 0.0f, 1.0f);
    const float share = reach(glm::distance(middle, explosion.position));

    if (!survivor.alive || share <= 0.0f)
      continue;

    send(SurvivorBlastedEvent{entity,
                              explosion.damage * share * SURVIVOR_SHARE,
                              explosion.position,
                              SURVIVOR_KNOCK * share});
  }

  // Others near by go off in turn, a moment apart.

  for (auto [entity, explosive] : getEntities<Explosive>())
  {
    const float share =
        reach(glm::distance(sfs::hierarchy::worldPosition(entity) +
                                glm::vec3(0.0f, 0.0f, BLAST_HEIGHT),
                            explosion.position));

    if (share <= 0.0f || explosive.lit)
      continue;

    explosive.health -= explosion.damage * share;

    if (explosive.health <= 0.0f)
      light(entity,
            explosive,
            sfs::math::randomRange(m_random, CHAIN_SHORTEST, CHAIN_LONGEST));
  }

  // The dead frozen where they lay are thrown again (their bodies may lie a
  // little way from where they fell).
  for (auto [entity, transform] :
       registry->query<sfs::With<Dead>, const sfs::TransformComponent>())
  {
    const float away = glm::distance(transform.position, explosion.position);

    if (away > radius + BODY_REACH)
      continue;

    const sfs::Entity ragdoll = ragdollOf(entity);
    auto* limp = ragdoll.isValid()
                     ? ragdoll.getComponent<sfs::RagdollComponent>()
                     : nullptr;

    if (!limp || !limp->keepPose)
      continue;

    limp->keepPose = false;
    limp->simulating = true;

    if (!entity.hasComponent<Settling>())
      entity.addComponent<Settling>();

    const float share = reach(std::max(away - BODY_REACH, 0.0f));
    throwRagdoll(
        entity,
        explosion.position,
        glm::normalize(glm::vec3(awayFrom(transform.position), LOOSE_LIFT)) *
            (LOOSE_THROW * share),
        glm::vec3(0.0f));
  }

  // What lies loose is thrown: bodies, gibs, wreckage, cans.
  const sfs::CollisionShape3D ball{
      sfs::CollisionShape3D::Kind::Sphere, glm::vec3(radius), glm::vec3(0.0f)};
  const std::size_t count =
      physics().overlap(ball,
                        explosion.position,
                        glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                        m_reached,
                        {.staticBodies = false, .kinematicBodies = false});

  for (std::size_t i = 0; i < count; ++i)
  {
    const sfs::Entity loose = registry->getEntity(m_reached[i]);
    const sfs::Entity owner = sfs::hierarchy::findAncestor<Zombie>(loose);
    const auto* body = loose.getComponent<const sfs::RigidBody3DComponent>();

    // The living are shoved through their shots and blasts, not here.
    if (!body || loose.hasComponent<Survivor>() ||
        (owner.isValid() && !owner.hasComponent<Dead>()))
      continue;

    physics().addExplosionImpulse(loose,
                                  LOOSE_THROW * body->mass,
                                  explosion.position,
                                  radius,
                                  LOOSE_UPWARDS);
  }

  send(HeavyImpactEvent{
      std::clamp(explosion.damage * FELT_PER_DAMAGE, 0.3f, 1.0f)});
}

void ExplosiveSystem::onExplosiveHit(const ExplosiveHitEvent& hit)
{
  Explosive* explosive =
      hit.target.isValid() ? hit.target.getComponent<Explosive>() : nullptr;

  if (!explosive || explosive->lit)
    return;

  explosive->health -= hit.damage;

  if (explosive->health <= 0.0f)
    light(hit.target, *explosive, explosive->fuse);
}

void ExplosiveSystem::onSpentExplosiveRestored(
    const SpentExplosiveRestoredEvent& restored)
{
  const sfs::Entity& entity = restored.entity;
  const Explosive* explosive =
      entity.isValid() ? entity.getComponent<const Explosive>() : nullptr;

  if (!explosive)
    return;

  if (!explosive->leavesWreck)
  {
    prefabs().despawn(entity);
    return;
  }

  // Its wreck, as its blast left it: its parts long gone, the rest burnt out.
  burnOut(entity);

  for (const sfs::Entity& part : m_parts)
    prefabs().despawn(part);

  entity.removeComponent<Explosive>();
}

void ExplosiveSystem::onZombieKilled(const ZombieKilledEvent& killed)
{
  // A bloater bursts: a blast of gore.
  if (killed.burstRadius > 0.0f)
    send(ExplosionEvent{killed.position + glm::vec3(0.0f, 0.0f, 1.0f),
                        killed.burstRadius,
                        killed.burstDamage,
                        false});
}

} // namespace rotgut
