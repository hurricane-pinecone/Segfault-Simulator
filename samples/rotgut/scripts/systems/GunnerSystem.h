#pragma once

#include <sfs/sfs.h>
#include "components/Gunner.h"
#include "components/Survivor.h"
#include "data/Events.h"
#include "data/Firing.h"

#include <array>
#include <optional>
#include <random>

namespace rotgut
{

/**
 * Everyone's guns (Gunner): each finds the nearest zombie in range it can see,
 * turns its holder to it (their Mover's look) and fires once they face it
 * (GunFiredEvent, PelletFiredEvent for each pellet's path, ZombieShotEvent for
 * each zombie a pellet hits, through as many as the gun pierces, a fallen
 * one's limbs included; ExplosiveHitEvent for something that blows up; a
 * FRAG-12 slug's blast, ExplosionEvent), and reloads as the magazine runs dry
 * (GunReloadingEvent). Puts the gun picked or upgraded on the one it's for
 * (UpgradeChosenEvent), and a gun in hand as someone arms
 * (WeaponEquippedEvent). Nobody fires while a pick is up, or while down.
 *
 * Its own data: a pellet's hits, a buffer reused, and its random draws. Per
 * step: for each gunner, a pass over the zombies for the nearest few and a
 * ray at each until one's seen; a multi-hit ray per pellet fired.
 */
class GunnerSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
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
  // Where the nearest living zombie in range the gun can see stands; none if
  // there's none.
  std::optional<glm::vec3> nearestZombie(const glm::vec3& from,
                                         float range) const;
  void onUpgradeChosen(const UpgradeChosenEvent& chosen);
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
  std::minstd_rand m_random;
};

} // namespace rotgut
