#pragma once

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/system.h>
#include <engine/core/util/random.h>
#include "components/Explosive.h"
#include "data/Events.h"

#include <array>
#include <vector>

namespace rotgut
{

/**
 * Everything that blows up, and what a blast does. Shots wear down what's
 * Explosive (ExplosiveHitEvent); worn through, it burns its fuse (its flames
 * showing), then goes off (ExplosionEvent): a car tears its Debris parts
 * off and flings them, leaving its burnt-out wreck; a gas can or a tank is
 * gone. A bloater that dies bursts the same way, in gore. Each blast, a
 * gun's included, hurts and shoves every zombie in reach (ZombieShotEvent)
 * and sets them alight if it's fire, catches survivors less hard
 * (SurvivorBlastedEvent), sets off what's Explosive in reach after a short
 * fuse of its own (chains), throws what lies loose (bodies, gibs, debris,
 * the dead frozen where they lay), and is felt (HeavyImpactEvent). One put
 * back already spent (SpentExplosiveRestoredEvent) is its wreck at once, or
 * gone.
 *
 * Its own data: reused lists of what's going off and what a blast reached,
 * and its random draws. Per step: a pass over the explosives; per blast, a
 * pass over the zombies, the survivors and the explosives and one overlap
 * query.
 */
class ExplosiveSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  // Burns what's left of it black, and lists its Debris parts (m_parts).
  void burnOut(const sfs::Entity& entity);
  // Blows it up: its blast, its parts flung, its wreck left or it gone.
  void detonate(const sfs::Entity& entity, const Explosive& explosive);
  // Sets it off, to go once its fuse (at most `fuse`) has burnt.
  static void
  light(const sfs::Entity& entity, Explosive& explosive, float fuse);
  void onExplosion(const ExplosionEvent& explosion);
  void onExplosiveHit(const ExplosiveHitEvent& hit);
  void onSpentExplosiveRestored(const SpentExplosiveRestoredEvent& restored);
  void onZombieKilled(const ZombieKilledEvent& killed);

  std::vector<sfs::Entity> m_going;
  std::vector<sfs::Entity> m_parts;
  sfs::random::Stream m_random;
  std::array<sfs::EntityView, 256> m_reached{};
};

} // namespace rotgut
