#pragma once

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/system.h>
#include <engine/core/events/eventConsumer.h>
#include <engine/runtime/animation/animationMarkerEvent.h>
#include "components/Zombie.h"

namespace rotgut
{

/**
 * How a zombie behaves, over the hunting (TrackingSystem) it shares with
 * anything else: finds its parts and sets its health, sets its pace (slower
 * dragging itself along once a leg is gone), and strikes at what it's
 * caught (ZombieStrikeEvent): as its swing connects (its attack clip's
 * "hit" marker), or, dragging itself along, a bite every attack interval.
 *
 * Its own data: its marker consumer. Per step: one pass over the zombies,
 * and one over the step's markers.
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
  // A blow at what it's caught.
  void strike(const sfs::Entity& entity, const Zombie& zombie);

  sfs::EventConsumer<sfs::AnimationMarkerEvent> m_markers;
};

} // namespace rotgut
