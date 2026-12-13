#include "services/BlastService.h"

#include <engine/core/particles/particleCurves.h>
#include <engine/core/particles/particleEffect.h>
#include <engine/core/particles/particleEngine.h>
#include <engine/core/types/blendMode.h>
#include <engine/runtime/facilities/audio.h>
#include <engine/runtime/facilities/graphics.h>
#include <engine/runtime/rendering/modules/particleModule.h>
#include "data/Events.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

namespace rotgut
{

namespace
{
constexpr const char* BLAST = "rotgut.blast";
constexpr const char* SPARKS = "rotgut.sparks";
const char* const BANG = "assets/sounds/blast.wav";
} // namespace

void BlastService::create()
{
  events().on<ExplosionEvent>(this, &BlastService::onExplosion);
}

void BlastService::onExplosion(const ExplosionEvent& explosion)
{
  // (A body bursting is gore's: GoreService draws it.)
  if (!explosion.fiery)
    return;

  audio().playAt(BANG, explosion.position, 0.8f);
  sfs::ParticleModule* module = particles();

  if (!module)
    return;

  sfs::ParticleSpawnParams at;
  at.height = explosion.position.z;
  at.aimAlongVelocity = false;
  module->spawnBurst(BLAST, glm::vec2(explosion.position), 0.0f, at);
  module->spawnBurst(SPARKS, glm::vec2(explosion.position), 0.0f, at);
}

sfs::ParticleModule* BlastService::particles()
{
  sfs::ParticleModule* module = graphics().module<sfs::ParticleModule>();

  if (!module || m_registered)
    return module;

  m_registered = true;

  // A ball of fire swelling out and gone, to about the blast's reach.
  sfs::ParticleEffectDesc blast;
  blast.burstCount = 26;
  blast.lifetime = sfs::FloatRange::of(0.25f, 0.5f);
  blast.speed = sfs::FloatRange::of(2.0f, 5.0f);
  blast.launchHeightSpeed = sfs::FloatRange::of(0.5f, 3.0f);
  blast.size = sfs::FloatRange::of(0.6f, 1.2f);
  blast.sizeOverLife = sfs::Curve::linear(0.6f, 1.8f);
  blast.colorOverLife = sfs::Gradient::twoStop(
      glm::vec3(6.0f, 3.5f, 1.0f), glm::vec3(0.6f, 0.15f, 0.05f));
  blast.alphaOverLife = sfs::Curve::linear(1.0f, 0.0f);
  blast.drag = 5.0f;
  blast.blend = sfs::BlendMode::Additive;
  blast.maxParticles = 32;
  module->registerEffect(BLAST, blast);

  // Hot bits thrown wide, falling.
  sfs::ParticleEffectDesc sparks;
  sparks.burstCount = 40;
  sparks.lifetime = sfs::FloatRange::of(0.3f, 0.8f);
  sparks.speed = sfs::FloatRange::of(4.0f, 10.0f);
  sparks.launchHeightSpeed = sfs::FloatRange::of(1.0f, 5.0f);
  sparks.gravityZ = -12.0f;
  sparks.size = sfs::FloatRange::of(0.05f, 0.1f);
  sparks.stretch = 0.04f;
  sparks.colorOverLife = sfs::Gradient::twoStop(
      glm::vec3(5.0f, 3.0f, 1.0f), glm::vec3(1.5f, 0.3f, 0.05f));
  sparks.alphaOverLife = sfs::Curve::linear(1.0f, 0.0f);
  sparks.blend = sfs::BlendMode::Additive;
  sparks.maxParticles = 48;
  module->registerEffect(SPARKS, sparks);
  return module;
}

} // namespace rotgut
