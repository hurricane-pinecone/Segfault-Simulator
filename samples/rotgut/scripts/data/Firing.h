#pragma once

#include "components/Gunner.h"
#include "data/ArenaSpec.h"
#include "data/Party.h"
#include "data/Progress.h"
#include "data/Upgrades.h"
#include "data/WeaponSpec.h"

#include <algorithm>
#include <cmath>

namespace rotgut
{

// How a gun shoots: its spec's numbers as its own upgrades and the party's
// change them. The one place each is worked out.

/** What a burning round sets alight: seconds, and damage a second. */
inline constexpr float BURN_SECONDS = 3.0f;
inline constexpr float BURN_DAMAGE = 14.0f;
/** How far a FRAG-12 slug's blast reaches, metres. */
inline constexpr float BLAST_RADIUS = 2.6f;

/** What helps every gun in the party: lasting upgrades and party ones (x). */
struct Boosts
{
  float damage = 1.0f;
  float rate = 1.0f;
  float magazine = 1.0f;
  float reload = 1.0f;
};

/**
 * What helps every gun in the party.
 * @param party the party's upgrades; none: none
 * @param progress the lasting upgrades; none: none
 * @return the boosts
 */
inline Boosts partyBoosts(const Party* party, const Progress* progress)
{
  Boosts boosts;
  const uint64_t taken = party ? party->upgrades : 0;

  if (progress)
  {
    boosts.damage += 0.1f * levelOf(*progress, MetaUpgrade::Firepower);
    boosts.rate += 0.08f * levelOf(*progress, MetaUpgrade::Trigger);
  }

  boosts.damage *= std::pow(1.15f, countOf(taken, Upgrade::RangeDay));
  boosts.rate *= std::pow(1.15f, countOf(taken, Upgrade::Rally));
  boosts.magazine *= std::pow(1.25f, countOf(taken, Upgrade::AmmoCache));
  boosts.reload *= std::pow(1.2f, countOf(taken, Upgrade::DrillSergeant));
  return boosts;
}

/** Whether the gun fires one heavy round rather than its shot. */
inline bool firesSlug(const Gunner& gunner)
{
  return countOf(gunner.upgrades, Upgrade::Slugs) > 0 ||
         countOf(gunner.upgrades, Upgrade::Frag12) > 0;
}

/** Whether its rounds set what they hit alight. */
inline bool firesFire(const Gunner& gunner)
{
  return countOf(gunner.upgrades, Upgrade::Incendiary) > 0 ||
         countOf(gunner.upgrades, Upgrade::DragonsBreath) > 0;
}

/** Whether its rounds blow up where they stop. */
inline bool firesBlast(const Gunner& gunner)
{
  return countOf(gunner.upgrades, Upgrade::Frag12) > 0;
}

/** A pellet's damage, before any it loses going through zombies. */
/** How hard a gunner's rounds shove what they hit, against a plain round's
 *  (Overpressure loads shove harder). */
inline float shotPush(const Gunner& gunner)
{
  return 1.0f + 0.5f * static_cast<float>(
                           countOf(gunner.upgrades, Upgrade::Overpressure));
}

inline float
shotDamage(const Gunner& gunner, const WeaponSpec& weapon, const Boosts& boosts)
{
  // A slug carries most of what the whole shot would, in one.
  const float slug = countOf(gunner.upgrades, Upgrade::Frag12) > 0 ? 0.5f
                     : firesSlug(gunner)                           ? 0.7f
                                                                   : 0.0f;
  const float base =
      slug > 0.0f ? weapon.damage * weapon.pellets * slug : weapon.damage;
  return base *
         std::pow(1.25f, countOf(gunner.upgrades, Upgrade::HollowPoints)) *
         boosts.damage;
}

/** Seconds between shots. */
inline float shotInterval(const Gunner& gunner,
                          const WeaponSpec& weapon,
                          const Boosts& boosts)
{
  const float rate =
      weapon.fireRate *
      std::pow(1.2f, countOf(gunner.upgrades, Upgrade::HairTrigger)) *
      boosts.rate;
  return 1.0f / std::max(rate, 0.01f);
}

/** Pellets a shot. */
inline int shotPellets(const Gunner& gunner, const WeaponSpec& weapon)
{
  return firesSlug(gunner)
             ? 1
             : weapon.pellets + countOf(gunner.upgrades, Upgrade::Buckshot);
}

/** How far a pellet strays, degrees either side: extra pellets fan out. */
inline float shotSpread(const Gunner& gunner, const WeaponSpec& weapon)
{
  const uint64_t taken = gunner.upgrades;
  float spread = countOf(taken, Upgrade::Buckshot) > 0
                     ? std::max(weapon.spread, 6.0f)
                     : weapon.spread;
  spread *= std::pow(0.7f, countOf(taken, Upgrade::Choke));
  spread *= countOf(taken, Upgrade::LaserSight) > 0 ? 0.6f : 1.0f;
  spread *= countOf(taken, Upgrade::MatchBarrel) > 0 ? 0.75f : 1.0f;
  return spread * (firesSlug(gunner) ? 0.3f : 1.0f);
}

/** How far a shot reaches, metres. */
inline float shotRange(const Gunner& gunner, const WeaponSpec& weapon)
{
  return weapon.range *
         (countOf(gunner.upgrades, Upgrade::MatchBarrel) > 0 ? 1.2f : 1.0f);
}

/** Zombies a pellet goes through after the first. */
inline int shotPierce(const Gunner& gunner, const WeaponSpec& weapon)
{
  return weapon.pierce + countOf(gunner.upgrades, Upgrade::ArmourPiercing) +
         (countOf(gunner.upgrades, Upgrade::Slugs) > 0 ? 2 : 0);
}

/** The chance a pellet's a critical hit, 0 to 1. */
inline float critChance(const Gunner& gunner, const WeaponSpec& weapon)
{
  return weapon.critChance +
         (countOf(gunner.upgrades, Upgrade::Scope) > 0 ? 0.1f : 0.0f);
}

/** Rounds a magazine holds. */
inline int magazineSize(const Gunner& gunner,
                        const WeaponSpec& weapon,
                        const Boosts& boosts)
{
  const float scale =
      std::pow(1.3f, countOf(gunner.upgrades, Upgrade::ExtendedMags)) *
      (countOf(gunner.upgrades, Upgrade::DrumMag) > 0 ? 2.0f : 1.0f) *
      boosts.magazine;
  return std::max(1, static_cast<int>(std::lround(weapon.magazine * scale)));
}

/** Seconds a reload takes. */
inline float reloadDuration(const Gunner& gunner,
                            const WeaponSpec& weapon,
                            const Boosts& boosts)
{
  const float speed =
      std::pow(1.25f, countOf(gunner.upgrades, Upgrade::SpeedLoader)) *
      (countOf(gunner.upgrades, Upgrade::DrumMag) > 0 ? 0.8f : 1.0f) *
      boosts.reload;
  return weapon.reloadTime / std::max(speed, 0.01f);
}

/**
 * Experience the party's next level takes.
 * @param arena the run's settings
 * @param level the level it's at (1: the second's)
 * @return the experience it takes
 */
inline int xpForLevel(const ArenaSpec& arena, int level)
{
  return arena.firstLevelXp + arena.levelXpGrowth * std::max(level - 1, 0);
}

} // namespace rotgut
