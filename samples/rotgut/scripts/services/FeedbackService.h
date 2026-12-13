#pragma once

#include <engine/core/ecs/service.h>
#include "data/Events.h"

namespace rotgut
{

/**
 * How the fight feels to the player: the view shakes as a gun fires (as
 * hard as it kicks, a companion's less), as a zombie is blown apart, as a
 * blast goes off and as a blow lands on them, and they cry out as it does;
 * reloads, a companion going down and a level up are heard.
 */
class FeedbackService : public sfs::Service
{
protected:
  void create() override;

private:
  void onExplosion(const ExplosionEvent& explosion);
  void onGunFired(const GunFiredEvent& fired);
  void onGunReloading(const GunReloadingEvent& reloading);
  void onHeavyImpact(const HeavyImpactEvent& impact);
  void onLevelUp(const LevelUpEvent& levelled);
  void onPlayerHurt(const PlayerHurtEvent& hurt);
  void onSurvivorDowned(const SurvivorDownedEvent& downed);
  void onZombieKilled(const ZombieKilledEvent& killed);
};

} // namespace rotgut
