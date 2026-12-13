#pragma once

#include <engine/core/ecs/entity.h>

#include <vector>

namespace rotgut
{

/**
 * Something that blows up (a car, a gas can, a propane tank): shots and
 * blasts wear it down, then it burns a moment and goes off
 * (ExplosiveSystem), throwing the parts below it that are Debris.
 */
struct [[sfs::component]] Explosive
{
  /** Damage it takes before it's set off. */
  [[sfs::range(1, 2000)]] float health = 50.0f;
  /** How far its blast reaches, metres. */
  [[sfs::range(0.5, 20)]] float radius = 3.5f;
  /** Its blast's damage at its middle. */
  [[sfs::range(0, 1000)]] float damage = 100.0f;
  /** Seconds it burns once set off, before it goes. */
  [[sfs::range(0, 10)]] float fuse = 0.4f;
  /** Whether a burnt-out wreck is left where it was (a car); else it's
   *  gone. */
  bool leavesWreck = false;
  /** Whether it's been set off. */
  [[sfs::hide]] bool lit = false;
  /** Seconds it burns for yet, once set off. */
  [[sfs::hide]] float burning = 0.0f;
};

/**
 * A part a blast tears off (a car's door, its wheels): it sits still on what
 * it's part of until then (a kinematic body), and once flying does damage to
 * what it hits as hard as it hits (DebrisSystem).
 */
struct [[sfs::component]] Debris
{
  /** Damage it does for each m/s it hits at. */
  [[sfs::range(0, 100)]] float damagePerSpeed = 7.0f;
  /** How fast it must hit to hurt, m/s. */
  [[sfs::range(0, 50)]] float minSpeed = 4.0f;
  /** Whether it's been torn off and is flying. */
  [[sfs::hide]] bool flying = false;
  /** Seconds before it can hurt again. */
  [[sfs::hide]] float cooldown = 0.0f;
};

/**
 * A car's alarm: a shot sets it wailing, its lights flashing, and while it
 * does the horde near by goes for it (it's Prey) (AlarmSystem).
 */
struct [[sfs::component]] CarAlarm
{
  /** Seconds it sounds for once set off. */
  [[sfs::range(1, 60)]] float duration = 12.0f;
  /** Seconds it sounds for yet. */
  [[sfs::hide]] float left = 0.0f;
  /** Seconds until its wail sounds again. */
  [[sfs::hide]] float wail = 0.0f;
  /** Its lights, to flash (set in its prefab). */
  [[sfs::part("Light*", sfs::PointLightComponent)]] std::vector<sfs::Entity>
      lights;
};

/** A prop scattered about the arena and kept topped up (PropSystem). */
struct [[sfs::tag]] Scattered
{
};

} // namespace rotgut
