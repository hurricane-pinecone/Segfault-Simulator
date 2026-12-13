#pragma once

#include <sfs/sfs.h>
#include "data/ArenaSpec.h"
#include "data/Events.h"
#include "data/RunState.h"

#include <random>

namespace rotgut
{

/**
 * Brings the horde on, without end: zombies come in off screen all round the
 * player, faster, more of them at once and quicker on their feet the longer
 * the run lasts, runners, bloaters and brutes joining in as it goes on; and
 * every so often a surge pours in from one side, warned of first
 * (HordeSurgeEvent). Owns the scene's Horde.
 *
 * Its own data: its random draws. Per step: timers, and a few spawns at
 * most (an overlap query each); nothing allocated.
 */
class HordeSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  void onZombieKilled(const ZombieKilledEvent& killed);
  // The kind of zombie to bring now, `minutes` into the run (null: none).
  const sfs::PrefabRef* pick(const ArenaSpec& arena, float minutes);
  // Brings one zombie in off screen around `player`, from `angle` if given
  // (a surge's side); false if no clear spot was found.
  bool spawn(const ArenaSpec& arena,
             Horde& horde,
             const glm::vec2& player,
             float minutes,
             const float* angle);

  std::minstd_rand m_random;
};

} // namespace rotgut
