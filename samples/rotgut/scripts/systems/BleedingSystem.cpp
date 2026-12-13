#include "systems/BleedingSystem.h"

#include <algorithm>

namespace rotgut
{

void BleedingSystem::create()
{
  registerComponent<Bleeding>();
  registerComponent<sfs::ParticleEmitterComponent>();
}

void BleedingSystem::update(double deltaTime)
{
  const float dt = static_cast<float>(deltaTime);

  for (auto [entity, bleeding, emitter] :
       getEntities<Bleeding, sfs::ParticleEmitterComponent>())
  {
    bleeding.left -= dt;
    emitter.rate = std::clamp(bleeding.left / 3.0f, 0.0f, 1.0f);
    emitter.enabled = bleeding.left > 0.0f;
  }
}

} // namespace rotgut
