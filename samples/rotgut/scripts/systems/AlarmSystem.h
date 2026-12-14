#pragma once

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/system.h>
#include <engine/core/util/random.h>
#include "components/Explosive.h"
#include "data/Events.h"

namespace rotgut
{

/**
 * Car alarms: a shot sets one off (ExplosiveHitEvent on a car with a
 * CarAlarm), and now and then one goes off by itself. While it sounds it
 * wails again and again, its lights flash, and it's Prey, so the horde near
 * by goes for it; a car blown up falls silent.
 *
 * Its own data: when the next alarm goes off by itself, and its random
 * draws. Per step: a pass over the cars.
 */
class AlarmSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  void onExplosiveHit(const ExplosiveHitEvent& hit);
  // Sets a car's alarm off.
  static void sound(const sfs::Entity& car, CarAlarm& alarm);

  float m_nextIn = 0.0f;
  sfs::random::Stream m_random;
};

} // namespace rotgut
