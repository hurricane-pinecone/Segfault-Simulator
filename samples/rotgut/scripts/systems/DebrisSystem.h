#pragma once

#include <sfs/sfs.h>
#include "components/Explosive.h"

namespace rotgut
{

/**
 * What flying wreckage does: a Debris part torn off and flying that hits a
 * zombie hard enough hurts it (ZombieShotEvent) as hard as it hit, from its
 * contacts' speeds, and catches survivors the same, less hard
 * (SurvivorBlastedEvent).
 *
 * Its own data: none. Per step: a pass over the flying parts and their
 * contacts this step.
 */
class DebrisSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;
};

} // namespace rotgut
