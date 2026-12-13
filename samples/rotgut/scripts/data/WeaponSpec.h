#pragma once

#include <engine/core/assets/prefabRef.h>
#include <engine/core/assets/scriptableObject.h>

#include <cstdint>
#include <string>

namespace rotgut
{

/** What kind of gun it is: which upgrades fit it. */
enum class [[sfs::reflect]] GunKind : uint8_t
{
  Pistol,
  Shotgun,
  Rifle,
  Sniper,
  Smg,
  Lmg,
};

/** Which zombie a gun picks to shoot at. */
enum class [[sfs::reflect]] Targeting : uint8_t
{
  /** The nearest it can see. */
  Nearest,
  /** The nearest special zombie it can see (ZombieSpec::special); with none,
   *  the nearest. */
  Specials,
};

/**
 * A gun: how it shoots, and how it looks and sounds. Its traits come from
 * its numbers: pellets that each do their own damage (so the nearer the
 * target, the more of them hit), shots that go through `pierce` zombies,
 * each after the first taking `pierceDamage` of the damage the one before
 * took.
 */
struct WeaponSpec : sfs::ScriptableObject
{
  /** What it's called. */
  std::string title;
  /** What kind of gun it is. */
  GunKind kind = GunKind::Pistol;
  /** Which zombie it picks to shoot at. */
  Targeting targeting = Targeting::Nearest;
  /** What sets it apart, as the picks show it. */
  std::string trait;
  /** Its picture on the HUD ("asset:<id>" of an image). */
  std::string icon;
  /** Its model, held in the hand. */
  sfs::PrefabRef model;
  /** A shot's report ("asset:<id>" or its path). */
  std::string sound;
  /** How loud, 0 to 1. */
  [[sfs::range(0, 1)]] float volume = 0.45f;
  /** How hard a shot shakes the camera. */
  [[sfs::range(0, 2)]] float kick = 0.11f;
  /** A pellet's damage. */
  [[sfs::range(0, 500)]] float damage = 18.0f;
  /** Shots a second. */
  [[sfs::range(0.1, 30)]] float fireRate = 6.0f;
  /** Pellets a shot. */
  [[sfs::range(1, 30)]] int pellets = 1;
  /** How far a pellet strays from the aim, in degrees either side. */
  [[sfs::range(0, 45)]] float spread = 4.0f;
  /** Rounds a magazine holds: shots before it reloads. */
  [[sfs::range(1, 200)]] int magazine = 12;
  /** Seconds a reload takes. */
  [[sfs::range(0.1, 10)]] float reloadTime = 1.2f;
  /** A reload's sound ("asset:<id>" or its path). */
  std::string reloadSound;
  /** How far a shot reaches, in metres. */
  [[sfs::range(1, 200)]] float range = 45.0f;
  /** Zombies a pellet goes through before it stops in the next. */
  [[sfs::range(0, 8)]] int pierce = 0;
  /** The chance a pellet's a critical hit, 0 to 1: it does critDamage times
   *  the damage, and only a crit takes a head off. */
  [[sfs::range(0, 1)]] float critChance = 0.1f;
  /** What a critical hit multiplies the damage by. */
  [[sfs::range(1, 10)]] float critDamage = 2.0f;
  /** Whether its critical hits also take arms and legs off and blow bodies
   *  apart. */
  bool dismembers = false;
  /** The share of its damage a pellet keeps for each zombie it's gone
   *  through. */
  [[sfs::range(0, 1)]] float pierceDamage = 0.5f;
};

} // namespace rotgut
