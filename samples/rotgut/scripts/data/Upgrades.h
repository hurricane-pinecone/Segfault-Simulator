#pragma once

#include <sfs/sfs.h>
#include "data/RecruitSpec.h"
#include "data/WeaponSpec.h"

#include <array>
#include <cstdint>
#include <string>

namespace rotgut
{

/**
 * What a level up can offer. Gun upgrades go on one person's gun; body
 * upgrades and the rare party ones help the whole party.
 */
enum class [[sfs::reflect]] Upgrade : uint8_t
{
  HollowPoints,
  HairTrigger,
  Buckshot,
  Choke,
  ExtendedMags,
  SpeedLoader,
  LaserSight,
  Scope,
  MatchBarrel,
  ArmourPiercing,
  Incendiary,
  DragonsBreath,
  Slugs,
  DrumMag,
  Frag12,
  Overpressure,
  ThickSkin,
  Bandages,
  Adrenaline,
  Rally,
  AmmoCache,
  RangeDay,
  DrillSergeant,
  /** A new gun (Offer::weapon) for one person, in place of theirs. */
  Weapon,
  /** A survivor joining the party (Offer::recruit). */
  Recruit,
};

/** How many upgrades better what's there (all but Weapon and Recruit). */
inline constexpr int UPGRADE_COUNT = 23;
/** How many of them go on a gun (the first ones). */
inline constexpr int GUN_UPGRADE_COUNT = 16;

/** Who an upgrade helps. */
enum class UpgradeScope : uint8_t
{
  /** One person's gun. */
  Gun,
  /** Everyone's body. */
  Body,
  /** Everyone's gun: rare. */
  Party,
};

/** A set of gun kinds, a bit for each. */
using GunKinds = uint8_t;

/** One gun kind as a set. */
constexpr GunKinds kindBit(GunKind kind)
{
  return static_cast<GunKinds>(1u << static_cast<unsigned>(kind));
}

/** Every gun kind. */
inline constexpr GunKinds ANY_GUN = 0x1f;

/** A set of upgrades, a bit for each. */
constexpr uint32_t upgradeBit(Upgrade upgrade)
{
  return 1u << static_cast<unsigned>(upgrade);
}

/** What an upgrade is, as the picks show it, and what it fits. */
struct UpgradeInfo
{
  /** Its name. */
  const char* name;
  /** What it does. */
  const char* detail;
  /** Who it helps. */
  UpgradeScope scope;
  /** The guns it fits (gun upgrades). */
  GunKinds guns;
  /** Whether it's taken once at most (a part or an ammo); else it stacks. */
  bool once;
  /** Whether it's rare: offered seldom. */
  bool rare;
  /** Upgrades it can't go with on the same gun. */
  uint32_t excludes;
};

namespace detail_upgrades
{
inline constexpr GunKinds PISTOL = kindBit(GunKind::Pistol);
inline constexpr GunKinds SHOTGUN = kindBit(GunKind::Shotgun);
inline constexpr GunKinds RIFLE = kindBit(GunKind::Rifle);
inline constexpr GunKinds SNIPER = kindBit(GunKind::Sniper);
inline constexpr GunKinds SMG = kindBit(GunKind::Smg);
// Shotgun shells that change what the gun fires: one of them at most.
inline constexpr uint32_t SHELLS = upgradeBit(Upgrade::Slugs) |
                                   upgradeBit(Upgrade::DragonsBreath) |
                                   upgradeBit(Upgrade::Frag12);
// What spreads shot: nothing to do with a single heavy round.
inline constexpr uint32_t SHOT =
    upgradeBit(Upgrade::Buckshot) | upgradeBit(Upgrade::Choke);
} // namespace detail_upgrades

/** Each Upgrade but Weapon and Recruit, in order. */
inline constexpr std::array<UpgradeInfo, UPGRADE_COUNT> UPGRADES = []
{
  using namespace detail_upgrades;
  using S = UpgradeScope;
  return std::array<UpgradeInfo, UPGRADE_COUNT>{{
      {"Hollow Points",
       "+25% damage, bodies burst more",
       S::Gun,
       ANY_GUN,
       false,
       false,
       0},
      {"Hair Trigger", "+20% fire rate", S::Gun, ANY_GUN, false, false, 0},
      {"Buckshot",
       "+1 pellet a shot",
       S::Gun,
       SHOTGUN,
       false,
       false,
       upgradeBit(Upgrade::Slugs) | upgradeBit(Upgrade::Frag12)},
      {"Choke",
       "-30% spread",
       S::Gun,
       SHOTGUN,
       false,
       false,
       upgradeBit(Upgrade::Slugs) | upgradeBit(Upgrade::Frag12)},
      {"Extended Mags", "+30% magazine size", S::Gun, ANY_GUN, false, false, 0},
      {"Speed Loader", "+25% reload speed", S::Gun, ANY_GUN, false, false, 0},
      {"Laser Sight",
       "-40% spread",
       S::Gun,
       PISTOL | RIFLE | SMG,
       true,
       false,
       0},
      {"Scope", "+10% crit chance", S::Gun, RIFLE | SNIPER, true, false, 0},
      {"Match Barrel",
       "-25% spread, +20% range",
       S::Gun,
       PISTOL | RIFLE | SNIPER,
       true,
       false,
       0},
      {"AP Rounds",
       "Pierces 1 more",
       S::Gun,
       PISTOL | RIFLE | SNIPER | SMG,
       true,
       false,
       0},
      {"Incendiary Rounds",
       "Hits set zombies alight",
       S::Gun,
       PISTOL | RIFLE | SNIPER | SMG,
       true,
       false,
       0},
      {"Dragon's Breath",
       "Shells spray fire",
       S::Gun,
       SHOTGUN,
       true,
       false,
       SHELLS & ~upgradeBit(Upgrade::DragonsBreath)},
      {"Slugs",
       "One heavy slug: pierces 2",
       S::Gun,
       SHOTGUN,
       true,
       false,
       (SHELLS & ~upgradeBit(Upgrade::Slugs)) | SHOT},
      {"Drum Magazine",
       "Double magazine, slower reload",
       S::Gun,
       SHOTGUN | RIFLE | SMG,
       true,
       false,
       0},
      {"FRAG-12",
       "Explosive slugs",
       S::Gun,
       SHOTGUN,
       true,
       true,
       (SHELLS & ~upgradeBit(Upgrade::Frag12)) | SHOT},
      {"Overpressure Loads",
       "+50% knockback",
       S::Gun,
       SHOTGUN | RIFLE | SNIPER,
       false,
       false,
       0},
      {"Thick Skin", "+25 max health, everyone", S::Body, 0, false, false, 0},
      {"Bandages", "Everyone healed to full", S::Body, 0, false, false, 0},
      {"Adrenaline", "+12% move speed, everyone", S::Body, 0, false, false, 0},
      {"Rally", "+15% fire rate, whole party", S::Party, 0, false, true, 0},
      {"Ammo Cache",
       "+25% magazines, whole party",
       S::Party,
       0,
       false,
       true,
       0},
      {"Range Day", "+15% damage, whole party", S::Party, 0, false, true, 0},
      {"Drill Sergeant",
       "+20% reload speed, whole party",
       S::Party,
       0,
       false,
       true,
       0},
  }};
}();

/** What an upgrade is. */
inline const UpgradeInfo& upgradeInfo(Upgrade upgrade)
{
  return UPGRADES[static_cast<std::size_t>(upgrade)];
}

/**
 * How many of an upgrade a count set holds: four bits each, the gun's or the
 * party's.
 * @param counts the set
 * @param upgrade the upgrade
 * @return how many times it's been taken
 */
constexpr int countOf(uint64_t counts, Upgrade upgrade)
{
  const unsigned shift = (static_cast<unsigned>(upgrade) % 16u) * 4u;
  return static_cast<int>((counts >> shift) & 0xfu);
}

/**
 * A count set with one more of an upgrade (at most 15).
 * @param counts the set
 * @param upgrade the upgrade
 * @return the set with it counted once more
 */
constexpr uint64_t withOneMore(uint64_t counts, Upgrade upgrade)
{
  const unsigned shift = (static_cast<unsigned>(upgrade) % 16u) * 4u;
  const uint64_t count = (counts >> shift) & 0xfu;
  return count >= 0xfu ? counts : counts + (uint64_t{1} << shift);
}

/**
 * Whether a gun upgrade can be offered for a gun: it fits the gun, isn't a
 * part already on it, and goes with what's on it.
 * @param upgrade a gun upgrade
 * @param kind the gun's kind
 * @param counts the gun's upgrades (Gunner::upgrades)
 * @return whether it can be offered
 */
inline bool fitsGun(Upgrade upgrade, GunKind kind, uint64_t counts)
{
  const UpgradeInfo& info = upgradeInfo(upgrade);

  if (info.scope != UpgradeScope::Gun || !(info.guns & kindBit(kind)))
    return false;

  if (info.once && countOf(counts, upgrade) > 0)
    return false;

  for (int i = 0; i < GUN_UPGRADE_COUNT; ++i)
  {
    const Upgrade other = static_cast<Upgrade>(i);

    if (countOf(counts, other) == 0)
      continue;

    if ((info.excludes & upgradeBit(other)) ||
        (upgradeInfo(other).excludes & upgradeBit(upgrade)))
      return false;
  }

  return true;
}

/** One of the picks a level up offers. */
struct [[sfs::reflect]] Offer
{
  /** What it is. */
  Upgrade upgrade = Upgrade::HollowPoints;
  /** Whose gun it's for (gun upgrades and Weapon). */
  sfs::Entity who;
  /** The gun, if it's Upgrade::Weapon. */
  sfs::AssetRef<WeaponSpec> weapon;
  /** Who joins, if it's Upgrade::Recruit. */
  sfs::AssetRef<RecruitSpec> recruit;
};

/** What can be bought for good with the coins runs earn. */
enum class [[sfs::reflect]] MetaUpgrade : uint8_t
{
  Toughness,
  Firepower,
  Trigger,
  Greed,
};

/** How many kinds of lasting upgrade there are. */
inline constexpr int META_UPGRADE_COUNT = 4;

/** An upgrade's name and what it does, as the picks show it. */
struct UpgradeText
{
  const char* name;
  const char* detail;
};

/** What each MetaUpgrade is called and does. */
inline constexpr std::array<UpgradeText, META_UPGRADE_COUNT> META_TEXT{{
    {"Toughness", "+20 max health"},
    {"Firepower", "+10% damage"},
    {"Trigger Finger", "+8% fire rate"},
    {"Greed", "+20% coins"},
}};

/**
 * What the next level of a lasting upgrade costs.
 * @param level the level it's at now
 * @return its price in coins
 */
inline int metaCost(int level) { return 15 + level * level * 10 + level * 15; }

} // namespace rotgut
