#pragma once

#include <engine/core/ecs/service.h>
#include <engine/runtime/rendering/modules/particleModule.h>
#include "data/Events.h"

namespace rotgut
{

/**
 * How a blast looks and sounds (ExplosionEvent): a fireball as wide as it
 * reaches ("rotgut.blast"), sparks, and its bang.
 */
class BlastService : public sfs::Service
{
protected:
  void create() override;

private:
  void onExplosion(const ExplosionEvent& explosion);
  // The particle module, with the blast registered.
  sfs::ParticleModule* particles();

  bool m_registered = false;
};

} // namespace rotgut
