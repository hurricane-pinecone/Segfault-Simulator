#pragma once

#include <sfs/sfs.h>
#include "components/Companion.h"
#include "components/Survivor.h"
#include "data/Events.h"

namespace rotgut
{

/**
 * The party's companions: brings a survivor picked in (UpgradeChosenEvent,
 * Upgrade::Recruit) in beside the player with their gun
 * (CompanionJoinedEvent), and keeps each at their place about the player,
 * stepping away from zombies too near, as fast as they can run (their rigid
 * body's velocity). The downed and the gone stay where they fell.
 *
 * Its own data: none. Per step: for each companion, a pass over the zombies
 * for the near ones; nothing allocated.
 */
class CompanionSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  void onUpgradeChosen(const UpgradeChosenEvent& chosen);
};

} // namespace rotgut
