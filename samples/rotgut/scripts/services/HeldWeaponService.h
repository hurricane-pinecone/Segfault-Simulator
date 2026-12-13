#pragma once

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/service.h>
#include "data/Events.h"

#include <vector>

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

  // What the hand held, to put away: kept so equipping allocates nothing.
  std::vector<sfs::Entity> m_held;
};

} // namespace rotgut
