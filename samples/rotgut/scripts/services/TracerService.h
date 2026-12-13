#pragma once

#include <engine/core/ecs/service.h>
#include <engine/runtime/rendering/modules/particleModule.h>
#include "data/Events.h"

namespace rotgut
{

/**
 * Bullets you can see: each pellet fired (PelletFiredEvent) is a glowing
 * streak flying from the gun's Muzzle to where it stopped, there and gone in a
 * moment.
 */
class TracerService : public sfs::Service
{
protected:
  void create() override;

private:
  void onPelletFired(const PelletFiredEvent& fired);
  // The scene's particle module, with the tracer registered; null without one.
  sfs::ParticleModule* particles();

  // Whether the tracer's registered with the particle module.
  bool m_registered = false;
};

} // namespace rotgut
