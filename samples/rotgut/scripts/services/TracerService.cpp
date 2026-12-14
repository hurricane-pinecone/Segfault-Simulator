#include "services/TracerService.h"

#include <engine/core/assets/scriptableObject.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/hierarchy/hierarchy.h>
#include <engine/core/particles/particleEffectAsset.h>
#include <engine/core/particles/particleEngine.h>
#include <engine/runtime/facilities/particles.h>
#include "components/Muzzle.h"
#include "data/EffectsSpec.h"
#include "data/Events.h"
#include "data/Settings.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <algorithm>

namespace rotgut
{

namespace
{
} // namespace

void TracerService::create()
{
  events().on<PelletFiredEvent>(this, &TracerService::onPelletFired);
}

void TracerService::onPelletFired(const PelletFiredEvent& fired)
{
  const Settings* settings = sceneData<const Settings>();

  if (!settings)
    return;

  const sfs::AssetRef<sfs::ParticleEffectAsset>& tracer =
      settings->effects.getOrDefault().tracer;
  const sfs::ParticleEffectAsset* effect = tracer.get();

  if (!effect)
    return;

  // From the gun's barrel as it's drawn, where there is one.
  const sfs::Entity muzzle =
      sfs::hierarchy::findDescendant<Muzzle>(fired.shooter);
  const glm::vec3 from =
      muzzle.isValid() ? sfs::hierarchy::worldPosition(muzzle) : fired.from;

  // It crosses its path in its lifetime, however long: a long shot's streak
  // is faster, and longer.
  const float flight = std::max(effect->effect.lifetime.max, 1e-3f);
  const glm::vec3 velocity = (fired.to - from) / flight;
  sfs::ParticleSpawnParams along;
  along.velocity = glm::vec2(velocity);
  along.velocityZ = velocity.z;
  particles().burst(tracer, from, along);
}

} // namespace rotgut
