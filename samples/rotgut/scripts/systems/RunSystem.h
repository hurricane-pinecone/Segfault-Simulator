#pragma once

#include <engine/core/ecs/system.h>
#include "data/Events.h"
#include "data/RunState.h"

namespace rotgut
{

/**
 * Runs the run: its clock and tally, the game standing still while a level
 * up's picks are made (LevelUpEvent until PicksDoneEvent), catching for a
 * moment on a heavy hit (HeavyImpactEvent), and the end when the player
 * dies (RunEndedEvent). Owns the scene's RunState and its time scale.
 *
 * Its own data: none. Per step: a few compares; nothing allocated.
 */
class RunSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  // The time scale the run's phase and any catch call for.
  void applyTimeScale(const RunState& run);
  void onHeavyImpact(const HeavyImpactEvent& impact);
  void onLevelUp(const LevelUpEvent& levelled);
  void onPicksDone(const PicksDoneEvent& done);
  void onPlayerDied(const PlayerDiedEvent& died);
  void onZombieKilled(const ZombieKilledEvent& killed);
};

} // namespace rotgut
