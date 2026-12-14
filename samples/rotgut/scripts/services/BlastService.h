#pragma once

#include <engine/core/ecs/service.h>
#include "data/Events.h"

namespace rotgut
{

/**
 * How a blast looks and sounds (ExplosionEvent): a fireball as wide as it
 * reaches, sparks, and its bang (Settings::effects).
 */
class BlastService : public sfs::Service
{
protected:
  void create() override;

private:
  void onExplosion(const ExplosionEvent& explosion);
};

} // namespace rotgut
