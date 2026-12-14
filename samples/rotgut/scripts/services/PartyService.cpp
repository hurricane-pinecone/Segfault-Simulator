#include "services/PartyService.h"

#include <engine/runtime/facilities/assets.h>
#include "data/ArenaSpec.h"
#include "data/Events.h"
#include "data/Firing.h"
#include "data/Party.h"
#include "data/RunState.h"
#include "data/Settings.h"
#include "data/Upgrades.h"

#include <cmath>

namespace rotgut
{

void PartyService::create()
{
  addSceneData<Party>();
  events().on<UpgradeChosenEvent>(this, &PartyService::onUpgradeChosen);
  events().on<ZombieKilledEvent>(this, &PartyService::onZombieKilled);
}

void PartyService::onUpgradeChosen(const UpgradeChosenEvent& chosen)
{
  Party* party = sceneData<Party>();
  const Upgrade upgrade = chosen.offer.upgrade;

  if (!party || static_cast<int>(upgrade) >= UPGRADE_COUNT ||
      upgradeInfo(upgrade).scope == UpgradeScope::Gun)
    return;

  party->upgrades = withOneMore(party->upgrades, upgrade);
}

void PartyService::onZombieKilled(const ZombieKilledEvent& killed)
{
  Party* party = sceneData<Party>();
  const RunState* run = sceneData<const RunState>();
  const Settings* settings = sceneData<const Settings>();
  const ArenaSpec* arena = settings ? settings->arena.get() : nullptr;

  if (!party || !arena || killed.xp <= 0 ||
      (run && run->phase == RunPhase::Over))
    return;

  // Each level filled is one more pick due; a kill streak makes each kill
  // worth more.
  const Combo* combo = sceneData<const Combo>();
  party->xp += static_cast<int>(
      std::round(killed.xp * (combo ? combo->multiplier : 1.0f)));

  while (party->xp >= xpForLevel(*arena, party->level))
  {
    party->xp -= xpForLevel(*arena, party->level);
    ++party->level;
    send(LevelUpEvent{party->level});
  }
}

} // namespace rotgut
