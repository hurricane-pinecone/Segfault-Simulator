#include "services/GoreService.h"

#include <engine/core/assets/prefabRef.h>
#include <engine/core/components/particleEmitterComponent.h>
#include <engine/core/components/rigidBody3DComponent.h>
#include <engine/core/components/transformComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/registry.h>
#include <engine/core/particles/particleCurves.h>
#include <engine/core/particles/particleEffect.h>
#include <engine/core/particles/particleEngine.h>
#include <engine/runtime/facilities/assets.h>
#include <engine/runtime/facilities/audio.h>
#include <engine/runtime/facilities/graphics.h>
#include <engine/runtime/facilities/prefabs.h>
#include <engine/runtime/rendering/modules/decalModule.h>
#include <engine/runtime/rendering/modules/particleModule.h>
#include "components/Bleeding.h"
#include "components/BleedOut.h"
#include "components/BloodTrail.h"
#include "components/Zombie.h"
#include "data/Body.h"
#include "data/EffectsSpec.h"
#include "data/Events.h"
#include "data/GoreSpec.h"
#include "data/Random.h"
#include "data/Stains.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <random>
#include <string>
#include <vector>

namespace rotgut
{

namespace
{
// The effects, also named by the gib prefabs (makeProject.py).
const char* const BURST = "rotgut.burst";
const char* const STUMP = "rotgut.stump";
const char* const MIST = "rotgut.mist";

// How hard a hit sprays: its droplets and globs, by the most damage it's for
// (each pellet of a shotgun blast is its own hit, so a point-blank blast,
// all of them in one body, throws ten of these).
struct Impact
{
  const char* spray;
  const char* globs;
  float upTo;
  int drops;
  int globCount;
  float speed;
  float spread;
};

const Impact IMPACTS[] = {
    {"rotgut.spray.light", "rotgut.globs.light", 25.0f, 10, 1, 4.0f, 20.0f},
    {"rotgut.spray.solid", "rotgut.globs.solid", 60.0f, 24, 3, 5.5f, 26.0f},
    {"rotgut.spray.heavy", "rotgut.globs.heavy", 110.0f, 50, 6, 7.0f, 32.0f},
    {"rotgut.spray.brutal", "rotgut.globs.brutal", 1e9f, 95, 12, 8.5f, 40.0f},
};

const char* const CHUNKS = "rotgut.chunks";

const glm::vec3 BLOOD{0.42f, 0.0f, 0.0f};
const glm::vec3 WET_BLOOD{0.55f, 0.015f, 0.01f};
const glm::vec3 DARK_BLOOD{0.16f, 0.0f, 0.0f};

/** The spray for a hit of `damage`. */
const Impact& impactFor(float damage)
{
  for (const Impact& impact : IMPACTS)
  {
    if (damage <= impact.upTo)
      return impact;
  }

  return IMPACTS[std::size(IMPACTS) - 1];
}

const GoreSpec& goreSpec(const sfs::facility::Assets& assets)
{
  static const GoreSpec fallback;
  const GoreSpec* spec = assets.find<GoreSpec>("gore");
  return spec ? *spec : fallback;
}

// Drops of blood that fly and fall, up to `size` across, streaking along
// their flight (`stretch` seconds of it), wet red darkening as they fly, and
// gone as they land: the stains they'd leave are laid whole
// (GoreService::stain()).
sfs::ParticleEffectDesc drops(int count,
                              float speed,
                              float spread,
                              float size,
                              float stretch,
                              const std::string& texture)
{
  sfs::ParticleEffectDesc desc;
  desc.shape = sfs::EmissionShape::Cone;
  desc.coneAngleDegrees = spread;
  desc.burstCount = count;
  desc.lifetime = sfs::FloatRange::of(0.6f, 1.4f);
  desc.speed = sfs::FloatRange::of(speed * 0.35f, speed);
  desc.launchHeightSpeed = sfs::FloatRange::of(0.5f, speed * 0.5f);
  desc.size = sfs::FloatRange::of(size * 0.4f, size);
  desc.stretch = stretch;
  desc.texture = texture;
  desc.gravityZ = -14.0f;
  desc.drag = 0.6f;
  desc.colorOverLife = sfs::Gradient::twoStop(WET_BLOOD, DARK_BLOOD);
  desc.lit = true;
  desc.ground = sfs::GroundBehavior::Die;
  desc.landsOnPlane = true;
  desc.maxParticles = 1024;
  return desc;
}
} // namespace

void GoreService::create()
{
  m_random = runRandom();
  events().on<LimbSeveredEvent>(this, &GoreService::onLimbSevered);
  events().on<ZombieKilledEvent>(this, &GoreService::onZombieKilled);
  events().on<ZombieShotEvent>(this, &GoreService::onZombieShot);
}

void GoreService::onLimbSevered(const LimbSeveredEvent& severed)
{
  // Before the gib, whose own emitter bleeds with these effects.
  sfs::ParticleModule* module = particles();
  const GoreSpec& gore = goreSpec(assets());
  const bool arm = severed.part == Part::ArmL || severed.part == Part::ArmR;
  const sfs::PrefabRef& limb = arm ? gore.armGib : gore.legGib;
  const sfs::PrefabRef& prefab =
      severed.part == Part::Head ? gore.headGib : limb;
  throwGib(prefab, severed.joint, severed.direction, severed.force);
  audio().playAt(gore.crunch, severed.joint, 0.9f);

  if (module)
  {
    sfs::ParticleSpawnParams spray;
    spray.velocity = glm::vec2(severed.direction) * 3.0f * severed.force;
    spray.velocityZ = 1.5f;
    spray.height = severed.joint.z;
    const Impact& torn = IMPACTS[2];
    module->spawnBurst(torn.spray, glm::vec2(severed.joint), 0.0f, spray);
    module->spawnBurst(torn.globs, glm::vec2(severed.joint), 0.0f, spray);

    if (severed.force > 1.5f)
      module->spawnBurst(BURST, glm::vec2(severed.joint), 0.0f, spray);
  }

  // A splash where it came off, and a little pool welling up below.
  const glm::vec2 below(severed.joint);
  splash(gore, below, glm::vec2(severed.direction), 0.8f);
  stain(gore.pools, below, 0.0f, gore.poolSize * 0.35f, 2.0f);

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
  sfs::ParticleEmitterComponent emitter(STUMP);
  emitter.turnWithEntity = true;
  stump.addComponent<sfs::ParticleEmitterComponent>(emitter);
  stump.addComponent<Bleeding>(Bleeding{gore.bleedTime});
  sfs::hierarchy::setParent(stump, severed.socket);
}

void GoreService::onZombieKilled(const ZombieKilledEvent& killed)
{
  const GoreSpec& gore = goreSpec(assets());
  std::uniform_real_distribution<float> turn(0.0f, 6.2831853f);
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
  stain(gore.pools, under, turn(m_random), gore.poolSize * 1.4f, 0.6f);

  for (int i = 0; i < 6; ++i)
  {
    const float angle = turn(m_random);
    splash(gore, under, glm::vec2(std::cos(angle), std::sin(angle)), 1.3f);
  }

  sfs::ParticleModule* module = particles();
  const glm::vec3 middle = killed.position + glm::vec3(0.0f, 0.0f, 1.1f);
  audio().playAt(gore.splatBig, middle, 1.0f);
  std::uniform_real_distribution<float> scatter(-1.0f, 1.0f);

  for (int i = 0; i < gore.chunks; ++i)
  {
    const glm::vec3 out = glm::normalize(
        killed.direction * 1.2f + glm::vec3(scatter(m_random),
                                            scatter(m_random),
                                            0.6f + scatter(m_random) * 0.4f));
    throwGib(gore.chunkGib,
             middle + out * 0.25f,
             out,
             1.2f + 0.8f * scatter(m_random));
  }

  if (module)
  {
    sfs::ParticleSpawnParams spray;
    spray.velocity = glm::vec2(killed.direction) * 2.0f;
    spray.height = 1.1f;
    spray.aimAlongVelocity = false;
    module->spawnBurst(BURST, glm::vec2(killed.position), 0.0f, spray);
    module->spawnBurst(CHUNKS, glm::vec2(killed.position), 0.0f, spray);
    module->spawnBurst(MIST, glm::vec2(killed.position), 0.0f, spray);
  }
}

void GoreService::onZombieShot(const ZombieShotEvent& shot)
{
  if (shot.fire)
    return;

  // The harder the hit, the more it sprays, the faster and the wider the
  // splatter it leaves behind.
  const float hard = std::clamp(shot.damage / 45.0f, 0.3f, 2.0f);
  const GoreSpec& gore = goreSpec(assets());
  audio().playAt(gore.splat, shot.point, 0.35f + 0.2f * hard);
  // Thrown out the far side, on the ground behind it.
  splash(gore,
         glm::vec2(shot.point),
         glm::vec2(shot.direction),
         std::clamp(hard, 0.35f, 1.5f));
  sfs::ParticleModule* module = particles();

  if (!module)
    return;

  // Out the far side, along the shot, and a little back toward the gun.
  const Impact& impact = impactFor(shot.damage);
  sfs::ParticleSpawnParams through;
  through.velocity = glm::vec2(shot.direction) * (1.5f + 2.5f * hard);
  through.height = shot.point.z;
  module->spawnBurst(impact.spray, glm::vec2(shot.point), 0.0f, through);
  module->spawnBurst(impact.globs, glm::vec2(shot.point), 0.0f, through);
  sfs::ParticleSpawnParams back = through;
  back.velocity = -glm::vec2(shot.direction) * 1.5f;
  module->spawnBurst(MIST, glm::vec2(shot.point), 0.0f, back);
}

sfs::ParticleModule* GoreService::particles()
{
  sfs::ParticleModule* module = graphics().module<sfs::ParticleModule>();

  if (!module || m_registered)
    return module;

  m_registered = true;
  static const EffectsSpec noEffects;
  const EffectsSpec* found = assets().find<EffectsSpec>("effects");
  const EffectsSpec& effects = found ? *found : noEffects;

  // A hit's spray: fine droplets streaking out, and a few heavy globs thrown
  // less far, more of both the harder it hit; a body blown apart throws far
  // more.
  for (const Impact& impact : IMPACTS)
  {
    module->registerEffect(impact.spray,
                           drops(impact.drops,
                                 impact.speed,
                                 impact.spread,
                                 0.075f,
                                 0.035f,
                                 effects.drop));
    module->registerEffect(impact.globs,
                           drops(impact.globCount,
                                 impact.speed * 0.6f,
                                 impact.spread + 10.0f,
                                 0.17f,
                                 0.012f,
                                 effects.drop));
  }

  module->registerEffect(
      BURST, drops(260, 9.0f, 180.0f, 0.12f, 0.03f, effects.drop));
  module->registerEffect(
      CHUNKS, drops(40, 6.0f, 180.0f, 0.24f, 0.01f, effects.drop));

  // A thin, dark haze where a shot goes in, there and gone.
  sfs::ParticleEffectDesc mist;
  mist.shape = sfs::EmissionShape::Cone;
  mist.coneAngleDegrees = 50.0f;
  mist.burstCount = 10;
  mist.lifetime = sfs::FloatRange::of(0.15f, 0.35f);
  mist.speed = sfs::FloatRange::of(0.5f, 2.0f);
  mist.size = sfs::FloatRange::of(0.2f, 0.4f);
  mist.sizeOverLife = sfs::Curve::linear(0.7f, 1.5f);
  mist.alphaOverLife = sfs::Curve::linear(0.55f, 0.0f);
  mist.colorOverLife = sfs::Gradient::constant(BLOOD * 0.6f);
  mist.texture = effects.smoke;
  mist.drag = 4.0f;
  module->registerEffect(MIST, mist);

  // A stump pumping blood out, in spurts.
  sfs::ParticleEffectDesc stump =
      drops(0, 2.4f, 30.0f, 0.07f, 0.03f, effects.drop);
  stump.emitRate = 70.0f;
  stump.launchHeightSpeed = sfs::FloatRange::of(1.0f, 3.0f);
  stump.lifetime = sfs::FloatRange::of(0.4f, 1.0f);
  module->registerEffect(STUMP, stump);
  return module;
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
  const float size =
      gore.splatterSize * scale *
      std::uniform_real_distribution<float>(0.75f, 1.15f)(m_random);
  const float spin =
      std::uniform_real_distribution<float>(-0.2f, 0.2f)(m_random);
  stain(gore.splatters,
        from + way * size * 0.26f,
        std::atan2(way.y, way.x) + spin,
        size,
        0.0f);
}

void GoreService::stain(const std::vector<BloodStain>& looks,
                        const glm::vec2& at,
                        float rotation,
                        float size,
                        float spreadTime)
{
  auto* decals = graphics().module<sfs::DecalModule>();

  if (decals)
    layStain(*decals,
             goreSpec(assets()),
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
  std::uniform_real_distribution<float> scatter(-1.0f, 1.0f);
  const glm::vec3 out = glm::normalize(
      glm::vec3(glm::vec2(direction), 0.0f) +
      glm::vec3(scatter(m_random), scatter(m_random), 0.0f) * 0.6f);
  body->velocity = (out * 4.0f + glm::vec3(0.0f, 0.0f, 3.5f)) * force;
  body->angularVelocity =
      glm::vec3(scatter(m_random), scatter(m_random), scatter(m_random)) *
      14.0f;
}

} // namespace rotgut
