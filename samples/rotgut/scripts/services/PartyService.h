#pragma once

#include <engine/core/ecs/service.h>
#include "data/Events.h"

namespace rotgut
{

/**
 * The party's run (Party): experience for each kill (ZombieKilledEvent), a
 * level up as it fills (LevelUpEvent, the curve the arena's ArenaSpec sets),
 * and the body and party upgrades picked (UpgradeChosenEvent), which help
 * everyone.
 */
class PartyService : public sfs::Service
{
protected:
  void create() override;

private:
  void onUpgradeChosen(const UpgradeChosenEvent& chosen);
  void onZombieKilled(const ZombieKilledEvent& killed);
};

} // namespace rotgut
