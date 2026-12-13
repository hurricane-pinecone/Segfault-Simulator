#pragma once

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/system.h>
#include "components/Zombie.h"

namespace rotgut
{

/**
 * How a zombie behaves, over the hunting (TrackingSystem) it shares with
 * anything else: finds its parts and sets its health, sets its pace (slower
 * dragging itself along once a leg is gone), and strikes at what it's
 * caught (ZombieStrikeEvent).
 *
 * Its own data: none. Per step: one pass over the zombies.
 */
class ZombieSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  // Finds a zombie's parts below it and sets its health from its spec;
  // false while its model hasn't loaded.
  static bool prepare(const sfs::Entity& entity, Zombie& zombie);
};

} // namespace rotgut
