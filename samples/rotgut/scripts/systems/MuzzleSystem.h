#pragma once

#include <sfs/sfs.h>
#include "components/Muzzle.h"
#include "data/Events.h"

namespace rotgut
{

/**
 * What a gun firing looks and sounds like: as one fires (GunFiredEvent), its
 * Muzzle's light flashes and its report plays, and the flash dies away.
 *
 * Its own data: none. Per step: one pass over the muzzles.
 */
class MuzzleSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  void onGunFired(const GunFiredEvent& fired);
};

} // namespace rotgut
