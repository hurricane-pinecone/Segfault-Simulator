#include "services/BlastService.h"

#include <engine/core/particles/particleEngine.h>
#include <engine/runtime/facilities/audio.h>
#include <engine/runtime/facilities/particles.h>
#include "data/EffectsSpec.h"
#include "data/Events.h"
#include "data/Settings.h"

#include <glm/glm/ext/vector_float3.hpp>

namespace rotgut
{

namespace
{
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
  const Settings* settings = sceneData<const Settings>();

  if (!settings)
    return;

  const EffectsSpec& effects = settings->effects.getOrDefault();
  sfs::ParticleSpawnParams everyWay;
  everyWay.aimAlongVelocity = false;
  particles().burst(effects.blast, explosion.position, everyWay);
  particles().burst(effects.sparks, explosion.position, everyWay);
}

} // namespace rotgut
