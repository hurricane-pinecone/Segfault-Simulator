#include "services/GoreService.h"

#include <engine/core/assets/prefabRef.h>
#include <engine/core/components/particleEmitterComponent.h>
#include <engine/core/components/rigidBody3DComponent.h>
#include <engine/core/components/transformComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/registry.h>
#include <engine/core/hierarchy/hierarchy.h>
#include <engine/core/math/angles.h>
#include <engine/core/math/randomDraws.h>
#include <engine/core/particles/particleCurves.h>
#include <engine/core/particles/particleEffect.h>
#include <engine/core/particles/particleEngine.h>
#include <engine/core/rendering/camera.h>
#include <engine/core/util/random.h>
#include <engine/runtime/facilities/assets.h>
#include <engine/runtime/facilities/audio.h>
#include <engine/runtime/facilities/decals.h>
#include <engine/runtime/facilities/graphics.h>
#include <engine/runtime/facilities/particles.h>
#include <engine/runtime/facilities/physics3D.h>
#include <engine/runtime/facilities/prefabs.h>
#include <engine/runtime/systems/raycastHit3D.h>
#include "components/Bleeding.h"
#include "components/BleedOut.h"
#include "components/BloodTrail.h"
#include "components/BodyPart.h"
#include "components/Zombie.h"
#include "data/Body.h"
#include "data/EffectsSpec.h"
#include "data/Events.h"
#include "data/GoreSpec.h"
#include "data/Settings.h"
#include "data/Stains.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cstddef>
#include <limits>
#include <vector>

namespace rotgut
{

namespace
{
// A limb torn off sprays as a hit of this much damage.
constexpr float TORN_DAMAGE = 100.0f;

/** The blood a hit of `damage` sprays: the first that's for it, else the
 *  hardest. */
const ImpactEffects* impactFor(const EffectsSpec& effects, float damage)
{
  for (const ImpactEffects& impact : effects.impacts)
    if (damage <= impact.upTo)
      return &impact;

  return effects.impacts.empty() ? nullptr : &effects.impacts.back();
}
} // namespace

void GoreService::create()
{
  m_random = sfs::random::Stream::named("gore");
  events().on<LimbSeveredEvent>(this, &GoreService::onLimbSevered);
  events().on<ZombieKilledEvent>(this, &GoreService::onZombieKilled);
  events().on<ZombieShotEvent>(this, &GoreService::onZombieShot);
}

void GoreService::markHit(const GoreSpec& gore, const ZombieShotEvent& shot)
{
  // The wound, on the bone nearest the hit, so it moves as the body does.
  sfs::Entity bone = shot.zombie;
  float nearest = std::numeric_limits<float>::max();

  for (auto [node, part] : sfs::hierarchy::descendants<BodyPart>(shot.zombie))
  {
    const float away =
        glm::distance(sfs::hierarchy::worldPosition(node), shot.point);

    if (away < nearest)
    {
      nearest = away;
      bone = node;
    }
  }

  layMark(decals(),
          gore,
          gore.splatters,
          shot.point,
          -shot.direction,
          gore.woundSize,
          bone,
          m_random);

  // Thrown on through, onto the first wall or car behind (not the ground:
  // the splash lies there already, nor another body).
  const std::size_t hits = physics().raycastAll(
      sfs::Ray{shot.point, shot.direction}, m_hits, gore.spatterReach);

  for (std::size_t i = 0; i < hits; ++i)
  {
    const sfs::RaycastHit3D& hit = m_hits[i];

    if (sfs::hierarchy::findAncestor<Zombie>(hit.entity).isValid())
      continue;

    if (hit.normal.z < 0.7f)
      layMark(decals(),
              gore,
              gore.splatters,
              hit.point,
              hit.normal,
              gore.spatterSize,
              hit.entity,
              m_random);

    break;
  }
}

void GoreService::onLimbSevered(const LimbSeveredEvent& severed)
{
  const Settings* settings = sceneData<const Settings>();

  if (!settings)
    return;

  const GoreSpec& gore = settings->gore.getOrDefault();
  const EffectsSpec& effects = settings->effects.getOrDefault();
  const bool arm = severed.part == Part::ArmL || severed.part == Part::ArmR;
  const sfs::PrefabRef& limb = arm ? gore.armGib : gore.legGib;
  const sfs::PrefabRef& prefab =
      severed.part == Part::Head ? gore.headGib : limb;
  throwGib(prefab, severed.joint, severed.direction, severed.force);
  audio().playAt(gore.crunch, severed.joint, 0.9f);

  sfs::ParticleSpawnParams spray;
  spray.velocity = glm::vec2(severed.direction) * 3.0f * severed.force;
  spray.velocityZ = 1.5f;

  if (const ImpactEffects* torn = impactFor(effects, TORN_DAMAGE))
  {
    particles().burst(torn->spray, severed.joint, spray);
    particles().burst(torn->globs, severed.joint, spray);
  }

  if (severed.force > 1.5f)
    particles().burst(effects.burst, severed.joint, spray);

  // A splash where it came off, and a little pool welling up below.
  const glm::vec2 below(severed.joint);
  splash(gore, below, glm::vec2(severed.direction), 0.8f);
  stain(gore, gore.pools, below, 0.0f, gore.poolSize * 0.35f, 2.0f);

  // A leg gone, it drags its stump along, bleeding.
  if ((severed.part == Part::LegL || severed.part == Part::LegR) &&
      severed.zombie.isValid() && !severed.zombie.hasComponent<BloodTrail>())
    severed.zombie.addComponent<BloodTrail>(BloodTrail{gore.trailTime});

  // The stump bleeds on: an emitter on what it hung from, where it hung.
  if (!severed.socket.isValid())
    return;

  sfs::Entity stump = createEntity();
  sfs::TransformComponent at;
  at.position = severed.socketOffset;
  stump.addComponent<sfs::TransformComponent>(at);
  sfs::ParticleEmitterComponent emitter;
  emitter.asset = effects.stump;
  emitter.turnWithEntity = true;
  stump.addComponent<sfs::ParticleEmitterComponent>(emitter);
  stump.addComponent<Bleeding>(Bleeding{gore.bleedTime});
  sfs::hierarchy::setParent(stump, severed.socket);
}

void GoreService::onZombieKilled(const ZombieKilledEvent& killed)
{
  const Settings* settings = sceneData<const Settings>();

  if (!settings)
    return;

  const GoreSpec& gore = settings->gore.getOrDefault();
  // It falls along the shot: its middle lies a little way on from its feet.
  const glm::vec2 under =
      glm::vec2(killed.position) + glm::vec2(killed.direction) * 0.7f;

  // Fallen, it bleeds out where it comes to rest (BleedOutSystem).
  if (!killed.exploded)
  {
    const Zombie* zombie = killed.zombie.getComponent<const Zombie>();
    killed.zombie.addComponent<BleedOut>(
        BleedOut{zombie ? zombie->parts[static_cast<std::size_t>(Part::Torso)]
                        : sfs::Entity(),
                 0.0f});
    return;
  }

  // Blown apart: a wide pool at once, and splashes all round.
  stain(gore,
        gore.pools,
        under,
        sfs::math::randomAngle(m_random),
        gore.poolSize * 1.4f,
        0.6f);

  for (int i = 0; i < 6; ++i)
  {
    splash(gore, under, sfs::math::randomOnCircle(m_random), 1.3f);
  }

  const glm::vec3 middle = killed.position + glm::vec3(0.0f, 0.0f, 1.1f);
  audio().playAt(gore.splatBig, middle, 1.0f);

  for (int i = 0; i < gore.chunks; ++i)
  {
    const glm::vec3 out =
        glm::normalize(killed.direction * 1.2f +
                       glm::vec3(sfs::math::randomInCircle(m_random),
                                 sfs::math::randomRange(m_random, 0.2f, 1.0f)));
    throwGib(gore.chunkGib,
             middle + out * 0.25f,
             out,
             1.2f + 0.8f * sfs::math::randomRange(m_random, -1.0f, 1.0f));
  }

  const EffectsSpec& effects = settings->effects.getOrDefault();
  sfs::ParticleSpawnParams spray;
  spray.velocity = glm::vec2(killed.direction) * 2.0f;
  spray.aimAlongVelocity = false;
  const glm::vec3 burst = killed.position + glm::vec3(0.0f, 0.0f, 1.1f);
  particles().burst(effects.burst, burst, spray);
  particles().burst(effects.chunks, burst, spray);
  particles().burst(effects.mist, burst, spray);
}

void GoreService::onZombieShot(const ZombieShotEvent& shot)
{
  if (shot.fire)
    return;

  // The harder the hit, the more it sprays, the faster and the wider the
  // splatter it leaves behind.
  const float hard = std::clamp(shot.damage / 45.0f, 0.3f, 2.0f);
  const Settings* settings = sceneData<const Settings>();

  if (!settings)
    return;

  const GoreSpec& gore = settings->gore.getOrDefault();
  audio().playAt(gore.splat, shot.point, 0.35f + 0.2f * hard);
  markHit(gore, shot);
  // Thrown out the far side, on the ground behind it.
  splash(gore,
         glm::vec2(shot.point),
         glm::vec2(shot.direction),
         std::clamp(hard, 0.35f, 1.5f));
  // Out the far side, along the shot, and a little back toward the gun.
  const EffectsSpec& effects = settings->effects.getOrDefault();
  sfs::ParticleSpawnParams through;
  through.velocity = glm::vec2(shot.direction) * (1.5f + 2.5f * hard);

  if (const ImpactEffects* impact = impactFor(effects, shot.damage))
  {
    particles().burst(impact->spray, shot.point, through);
    particles().burst(impact->globs, shot.point, through);
  }

  sfs::ParticleSpawnParams back;
  back.velocity = -glm::vec2(shot.direction) * 1.5f;
  particles().burst(effects.mist, shot.point, back);
}

void GoreService::splash(const GoreSpec& gore,
                         const glm::vec2& from,
                         const glm::vec2& direction,
                         float scale)
{
  const float length = glm::length(direction);

  if (length < 1e-4f)
    return;

  // The splatter's core is near its left end, where the blood came from.
  const glm::vec2 way = direction / length;
  const float size = gore.splatterSize * scale *
                     sfs::math::randomRange(m_random, 0.75f, 1.15f);
  const float spin = sfs::math::randomRange(m_random, -0.2f, 0.2f);
  stain(gore,
        gore.splatters,
        from + way * size * 0.26f,
        sfs::math::headingOf(way) + spin,
        size,
        0.0f);
}

void GoreService::stain(const GoreSpec& gore,
                        const std::vector<BloodStain>& looks,
                        const glm::vec2& at,
                        float rotation,
                        float size,
                        float spreadTime)
{
  layStain(decals(),
           gore,
           looks,
           at,
           rotation,
           glm::vec2(size),
           spreadTime,
           m_random);
}

void GoreService::throwGib(const sfs::PrefabRef& prefab,
                           const glm::vec3& at,
                           const glm::vec3& direction,
                           float force)
{
  sfs::TransformComponent placed;
  placed.position = at;
  const sfs::Entity gib = prefabs().spawn(prefab, placed);
  auto* body = gib.getComponent<sfs::RigidBody3DComponent>();

  if (!body)
    return;

  // Flung out along the shot, tumbling.
  const glm::vec3 out = glm::normalize(
      glm::vec3(glm::vec2(direction), 0.0f) +
      glm::vec3(sfs::math::randomInCircle(m_random, 0.6f), 0.0f));
  body->velocity = (out * 4.0f + glm::vec3(0.0f, 0.0f, 3.5f)) * force;
  body->angularVelocity = sfs::math::randomInSphere(m_random, 14.0f);
}

} // namespace rotgut
