#pragma once

#include <sfs/sfs.h>
#include "data/Events.h"

namespace rotgut
{

/**
 * The gun in each gunner's hand: as they take one up (WeaponEquippedEvent),
 * the one they held is put away and the new one's model made under their
 * model's "Hand" node; a companion's muzzle flash throws no shadows, only the
 * player's does.
 */
class HeldWeaponService : public sfs::Service
{
protected:
  void create() override;

private:
  void onWeaponEquipped(const WeaponEquippedEvent& equipped);
};

} // namespace rotgut
