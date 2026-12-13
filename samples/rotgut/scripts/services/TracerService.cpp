#include "services/TracerService.h"

#include <engine/core/ecs/entity.h>
#include <engine/core/hierarchy/hierarchy.h>
#include <engine/core/particles/particleCurves.h>
#include <engine/core/particles/particleEffect.h>
#include <engine/core/particles/particleEngine.h>
#include <engine/core/types/blendMode.h>
#include <engine/runtime/facilities/graphics.h>
#include <engine/runtime/rendering/modules/particleModule.h>
#include "components/Muzzle.h"
#include "data/Events.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

namespace rotgut
{

namespace
{
constexpr const char* TRACER = "rotgut.tracer";
// Seconds a tracer takes to cross its path, however long: a long shot's
// streak is faster, and longer.
constexpr float FLIGHT = 0.07f;
// The share of its path a streak covers.
constexpr float STREAK = 0.45f;
} // namespace

void TracerService::create()
{
  events().on<PelletFiredEvent>(this, &TracerService::onPelletFired);
}

void TracerService::onPelletFired(const PelletFiredEvent& fired)
{
  sfs::ParticleModule* module = particles();

  if (!module)
    return;

  // From the gun's barrel as it's drawn, where there is one.
  const sfs::Entity muzzle =
      sfs::hierarchy::findDescendant<Muzzle>(fired.shooter);
  const glm::vec3 from =
      muzzle.isValid() ? sfs::hierarchy::worldPosition(muzzle) : fired.from;

  const glm::vec3 velocity = (fired.to - from) / FLIGHT;
  sfs::ParticleSpawnParams flight;
  flight.velocity = glm::vec2(velocity);
  flight.velocityZ = velocity.z;
  flight.height = from.z;
  module->spawnBurst(TRACER, glm::vec2(from), 0.0f, flight);
}

sfs::ParticleModule* TracerService::particles()
{
  sfs::ParticleModule* module = graphics().module<sfs::ParticleModule>();

  if (!module || m_registered)
    return module;

  m_registered = true;
  sfs::ParticleEffectDesc tracer;
  tracer.burstCount = 1;
  tracer.lifetime = sfs::FloatRange::of(FLIGHT);
  tracer.speed = sfs::FloatRange::of(0.0f);
  tracer.size = sfs::FloatRange::of(0.07f);
  tracer.stretch = FLIGHT * STREAK;
  tracer.colorOverLife = sfs::Gradient::constant(glm::vec3(4.0f, 2.8f, 1.2f));
  tracer.alphaOverLife = sfs::Curve::linear(1.0f, 0.3f);
  tracer.blend = sfs::BlendMode::Additive;
  tracer.maxParticles = 1;
  module->registerEffect(TRACER, tracer);
  return module;
}

} // namespace rotgut
