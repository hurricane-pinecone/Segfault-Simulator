#pragma once

#include <engine/core/assets/scriptableObject.h>

namespace rotgut
{

/** A kind of zombie: how it moves, how much it takes, how it hurts. */
struct ZombieSpec : sfs::ScriptableObject
{
  /** Walking speed, m/s. */
  [[sfs::range(0, 6)]] float speed = 1.4f;
  /** Speed dragging itself along once a leg is gone, m/s. */
  [[sfs::range(0, 3)]] float crawlSpeed = 0.55f;
  /** What the head takes before it comes off. */
  [[sfs::range(1, 500)]] float headHealth = 35.0f;
  /** What the torso takes before it dies. */
  [[sfs::range(1, 1000)]] float torsoHealth = 90.0f;
  /** What an arm or a leg takes before it comes off. */
  [[sfs::range(1, 500)]] float limbHealth = 30.0f;
  /** Damage beyond the torso's that blows it apart. */
  [[sfs::range(0, 500)]] float overkill = 35.0f;
  /** A blow's damage. */
  [[sfs::range(0, 100)]] float attackDamage = 12.0f;
  /** Seconds between blows. */
  [[sfs::range(0.1, 5)]] float attackInterval = 1.1f;
  /** How near it must be to hit, in metres from the player's middle. */
  [[sfs::range(0.2, 3)]] float attackReach = 1.05f;
  /** How near it starts swinging, in metres, still walking in: a blow that
   *  lands before it's in reach misses. */
  [[sfs::range(0.2, 6)]] float swingReach = 2.0f;
  /** How hard it is to shove: 1 a body's weight, more resists blows and
   *  blasts (a brute), less is thrown further (a runner). */
  [[sfs::range(0.1, 10)]] float heft = 1.0f;
  /** How hard its blows throw the living back, m/s (0: they don't). */
  [[sfs::range(0, 20)]] float knock = 0.0f;
  /** How far it bursts when it dies, metres (0: it doesn't; a bloater). */
  [[sfs::range(0, 10)]] float burstRadius = 0.0f;
  /** Its burst's damage at its middle. */
  [[sfs::range(0, 500)]] float burstDamage = 0.0f;
  /** Whether it's a special zombie, one guns that pick them out shoot first
   *  (Targeting::Specials). */
  bool special = false;
  /** The coins it's worth. */
  [[sfs::range(0, 100)]] int coins = 1;
  /** The experience the player gains for killing it. */
  [[sfs::range(0, 100)]] int xp = 1;
};

} // namespace rotgut
