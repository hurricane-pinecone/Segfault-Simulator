#pragma once

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/system.h>
#include "data/Events.h"

#include <glm/glm/ext/vector_float3.hpp>

#include <vector>

namespace rotgut
{

/**
 * Everyone's bodies (Survivor): sets each up from their spec, the lasting
 * upgrades and the party's body upgrades (more health, more speed, healed),
 * and takes the zombies' blows (ZombieStrikeEvent) and blasts and flying
 * wreckage (SurvivorBlastedEvent). The player hurt is
 * PlayerHurtEvent; killed, PlayerDiedEvent. A companion beaten goes down
 * (SurvivorDownedEvent, Downed, no longer Prey) and bleeds out unless the
 * player stands by them long enough to get them up (SurvivorRevivedEvent);
 * bled out, they're gone (CompanionLostEvent).
 *
 * Its own data: the step's revived and lost, buffers reused. Per step: one
 * pass over the survivors.
 */
class SurvivorSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  // A blow on a survivor: their health down, then down or dead at none.
  void hurt(const sfs::Entity& target, float damage, const glm::vec3& from);
  void onSurvivorBlasted(const SurvivorBlastedEvent& blasted);
  void onUpgradeChosen(const UpgradeChosenEvent& chosen);
  void onZombieStrike(const ZombieStrikeEvent& strike);

  // This step's companions got up, and gone.
  std::vector<sfs::Entity> m_lost;
  std::vector<sfs::Entity> m_revived;
};

} // namespace rotgut
