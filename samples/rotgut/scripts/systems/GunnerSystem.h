#pragma once

#include <engine/core/assets/scriptableObject.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/system.h>
#include <engine/core/util/random.h>
#include <engine/runtime/systems/raycastHit3D.h>
#include "components/Gunner.h"
#include "components/Survivor.h"
#include "data/Events.h"
#include "data/Firing.h"
#include "data/WeaponSpec.h"

#include <glm/glm/ext/vector_float3.hpp>

#include <array>
#include <optional>

namespace rotgut
{

/**
 * Everyone's guns (Gunner): each finds the zombie in range it can see that its
 * gun picks (the nearest, or the nearest special zombie first: Targeting),
 * turns its holder to it (their Mover's look) and fires once they face it
 * (GunFiredEvent, PelletFiredEvent for each pellet's path, ZombieShotEvent for
 * each zombie a pellet hits, through as many as the gun pierces, a fallen
 * one's limbs included; ExplosiveHitEvent for something that blows up; a
 * FRAG-12 pellet's blast, ExplosionEvent), and reloads as the magazine runs dry
 * (GunReloadingEvent). Puts the gun picked or upgraded on the one it's for
 * (UpgradeChosenEvent), and a gun in hand as someone arms
 * (WeaponEquippedEvent). Nobody fires while a pick is up, or while down.
 *
 * Its own data: a pellet's hits, a buffer reused, and its random draws. Per
 * step: for each gunner, a pass over the zombies for the nearest few (and the
 * nearest few specials) and a ray at each until one's seen; a multi-hit ray per
 * pellet fired.
 */
class GunnerSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  struct Shot;

  // Counts a reload down, and fills the magazine as it ends.
  void advanceReload(Gunner& gunner,
                     const WeaponSpec& weapon,
                     const Boosts& boosts,
                     float dt);
  // Takes their gun in hand: theirs, or their spec's.
  void arm(const sfs::Entity& holder,
           Gunner& gunner,
           const Survivor& survivor,
           const Boosts& boosts);
  // Fires a shot from `from` at a zombie standing at `target`, each pellet
  // at a height on it of its own.
  void fire(const sfs::Entity& holder,
            Gunner& gunner,
            const Boosts& boosts,
            const glm::vec3& from,
            const glm::vec3& target);
  // Fires one of a shot's pellets: through the zombies it pierces, to what
  // stops it (ZombieShotEvent, ExplosiveHitEvent, PelletFiredEvent, and a
  // FRAG-12 blast where it stops).
  void firePellet(const sfs::Entity& holder, const Shot& shot);
  void onUpgradeChosen(const UpgradeChosenEvent& chosen);
  // Where the zombie the gun picks stands: the nearest living one in range
  // it can see, or with `specialsFirst` the nearest such special zombie if
  // there is one; none if there's none.
  std::optional<glm::vec3>
  pickTarget(const glm::vec3& from, float range, bool specialsFirst) const;
  // Empties the magazine and starts reloading (GunReloadingEvent).
  void reload(const sfs::Entity& holder, Gunner& gunner, const Boosts& boosts);
  // Puts `weapon` in their hand, loaded, keeping the upgrades that fit it.
  void wield(const sfs::Entity& holder,
             Gunner& gunner,
             const sfs::AssetRef<WeaponSpec>& weapon,
             const Boosts& boosts);

  // A pellet's hits, nearest first: the most it can go through, and what
  // stops it.
  std::array<sfs::RaycastHit3D, 10> m_hits{};
  sfs::random::Stream m_random;
};

} // namespace rotgut
