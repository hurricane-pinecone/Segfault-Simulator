#pragma once

#include <engine/core/assets/scriptableObject.h>
#include <engine/core/ecs/entity.h>
#include "data/Body.h"
#include "data/Upgrades.h"
#include "data/WeaponSpec.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

// What the game's parts tell each other.
namespace rotgut
{

/** A shot hit a zombie (GunnerSystem), or its fire burned it
 *  (BurningSystem). */
struct [[sfs::event_news]] ZombieShotEvent
{
  /** The zombie hit. */
  sfs::Entity zombie;
  /** Where it hit, in the world. */
  glm::vec3 point{0.0f};
  /** Which way the shot was going (unit). */
  glm::vec3 direction{1.0f, 0.0f, 0.0f};
  /** How much damage it does. */
  float damage = 0.0f;
  /** Whether it's a critical hit: only a crit takes a head off. */
  bool crit = false;
  /** Whether the gun's crits also take arms and legs off and blow bodies
   *  apart. */
  bool dismembers = false;
  /** Seconds of fire it sets the zombie alight for (0: none). */
  float burn = 0.0f;
  /** Damage a second of that fire. */
  float burnDamage = 0.0f;
  /** Whether the damage is fire's, not a round's: it draws no blood. */
  bool fire = false;
  /** How hard it shoves, against its damage (1: a round's; more: a blast's
   *  or heavier loads). */
  float push = 1.0f;
  /** The part it hit, when that's known (a body lying limp, hit on one of
   *  its bones); -1: from where it hit. */
  int part = -1;
  /** The share of a zombie's overkill it takes to blow the body apart
   *  (below 1, hollow points: any kill that far past can, crit or not). */
  float overkill = 1.0f;
};

/** A part was shot off a zombie (DamageService). */
struct [[sfs::event_news]] LimbSeveredEvent
{
  /** The zombie it came off. */
  sfs::Entity zombie;
  /** The part. */
  Part part = Part::Head;
  /** Where it was joined on, in the world. */
  glm::vec3 joint{0.0f};
  /** What it hung from (the torso or the hips), where its stump is. */
  sfs::Entity socket;
  /** Where on the socket it was joined on, in the socket's frame. */
  glm::vec3 socketOffset{0.0f};
  /** Which way the shot that took it was going (unit). */
  glm::vec3 direction{1.0f, 0.0f, 0.0f};
  /** How hard it flies off, 1 for a plain shot. */
  float force = 1.0f;
};

/** A zombie died (DamageService). */
struct [[sfs::event_news]] ZombieKilledEvent
{
  /** The zombie; DeathService takes it away when it `exploded`. */
  sfs::Entity zombie;
  /** Where it was. */
  glm::vec3 position{0.0f};
  /** Where the shot that killed it hit, in the world. */
  glm::vec3 point{0.0f};
  /** Which way the shot that killed it was going (unit). */
  glm::vec3 direction{1.0f, 0.0f, 0.0f};
  /** How much damage the shot that killed it did. */
  float damage = 0.0f;
  /** Whether it was blown apart rather than falling dead. */
  bool exploded = false;
  /** How far it bursts, metres (0: it doesn't; a bloater). */
  float burstRadius = 0.0f;
  /** Its burst's damage at its middle. */
  float burstDamage = 0.0f;
  /** The coins it's worth. */
  int coins = 1;
  /** The experience the player gains for it. */
  int xp = 1;
};

/** A shot hit a zombie already dead, before its body went limp: the rest of
 *  a shotgun blast, or a round piercing a row (DamageService). */
struct [[sfs::event_news]] CorpseShotEvent
{
  /** The dead zombie. */
  sfs::Entity zombie;
  /** Where it hit, in the world. */
  glm::vec3 point{0.0f};
  /** Which way the shot was going (unit). */
  glm::vec3 direction{1.0f, 0.0f, 0.0f};
  /** How much damage it does. */
  float damage = 0.0f;
};

/** A zombie struck at what it's caught (ZombieSystem). */
struct [[sfs::event_news]] ZombieStrikeEvent
{
  /** What it struck at. */
  sfs::Entity target;
  /** How much damage. */
  float damage = 0.0f;
  /** Where the blow came from. */
  glm::vec3 from{0.0f};
  /** How hard it throws them back, m/s (0: not at all). */
  float knock = 0.0f;
};

/** A blast or flying wreckage caught a survivor (ExplosiveSystem,
 *  DebrisSystem). */
struct [[sfs::event_news]] SurvivorBlastedEvent
{
  /** Who. */
  sfs::Entity target;
  /** How much damage. */
  float damage = 0.0f;
  /** Where it came from. */
  glm::vec3 from{0.0f};
  /** How hard it throws them back, m/s. */
  float knock = 0.0f;
};

/** A shot hit something that blows up (GunnerSystem). */
struct [[sfs::event_news]] ExplosiveHitEvent
{
  /** What it hit: the entity with the Explosive. */
  sfs::Entity target;
  /** How much damage. */
  float damage = 0.0f;
  /** Where it hit. */
  glm::vec3 point{0.0f};
};

/** A hit big enough to be felt: a blast, a body knocked flat (the game
 *  catches for a moment, the camera shakes). */
struct [[sfs::event_news]] HeavyImpactEvent
{
  /** How big, 0 to 1. */
  float strength = 0.5f;
};

/** Someone fired their gun (GunnerSystem). */
struct [[sfs::event_news]] GunFiredEvent
{
  /** Who fired: the gun's Muzzle is below them. */
  sfs::Entity shooter;
  /** The gun. */
  sfs::AssetRef<WeaponSpec> weapon;
  /** Pellets the shot fired. */
  int pellets = 1;
};

/** A pellet flew from the gun to where it stopped (GunnerSystem). */
struct [[sfs::event_news]] PelletFiredEvent
{
  /** Who fired: their gun's Muzzle is below them. */
  sfs::Entity shooter;
  /** Where the shot set off from, in the world (it flies from the body, as
   *  the gun turns to it). */
  glm::vec3 from{0.0f};
  /** Where it stopped: what it hit, or as far as the gun reaches. */
  glm::vec3 to{0.0f};
};

/** Someone's gun ran dry and they've begun to reload it (GunnerSystem). */
struct [[sfs::event_news]] GunReloadingEvent
{
  /** Who's reloading. */
  sfs::Entity shooter;
  /** The gun. */
  sfs::AssetRef<WeaponSpec> weapon;
};

/** The party went up a level: a pick of upgrades is due (PartyService). */
struct [[sfs::event_news]] LevelUpEvent
{
  /** The level they reached. */
  int level = 2;
};

/** Someone took a gun in hand: the one they start with, or one picked
 *  (GunnerSystem). */
struct [[sfs::event_news]] WeaponEquippedEvent
{
  /** Who holds it: their model's "Hand" node holds it. */
  sfs::Entity holder;
  /** The gun. */
  sfs::AssetRef<WeaponSpec> weapon;
};

/** The player took a blow (SurvivorSystem). */
struct [[sfs::event_news]] PlayerHurtEvent
{
  /** How much damage. */
  float damage = 0.0f;
  /** Where the blow came from. */
  glm::vec3 from{0.0f};
};

/** The player died (SurvivorSystem). */
struct [[sfs::event_news]] PlayerDiedEvent
{
  /** The player. */
  sfs::Entity player;
  /** Where. */
  glm::vec3 position{0.0f};
};

/** The player picked an upgrade at a level up (Hud). */
struct [[sfs::event_news]] UpgradeChosenEvent
{
  /** What was picked. */
  Offer offer;
};

/** A companion went down, and needs the player to get them up
 *  (SurvivorSystem). */
struct [[sfs::event_news]] SurvivorDownedEvent
{
  /** Who. */
  sfs::Entity survivor;
  /** Where. */
  glm::vec3 position{0.0f};
};

/** The player got a downed companion back up (SurvivorSystem). */
struct [[sfs::event_news]] SurvivorRevivedEvent
{
  /** Who. */
  sfs::Entity survivor;
};

/** A downed companion bled out: gone for the run (SurvivorSystem). */
struct [[sfs::event_news]] CompanionLostEvent
{
  /** Who. */
  sfs::Entity companion;
  /** Where. */
  glm::vec3 position{0.0f};
};

/** A survivor joined the party (CompanionSystem). */
struct [[sfs::event_news]] CompanionJoinedEvent
{
  /** Who. */
  sfs::Entity companion;
};

/** Something blew up: a round (GunnerSystem), a car, a gas can or a bloater
 *  bursting (ExplosiveSystem). ExplosiveSystem deals what it does to
 *  everything in reach. */
struct [[sfs::event_news]] ExplosionEvent
{
  /** Where. */
  glm::vec3 position{0.0f};
  /** How far it reached, metres. */
  float radius = 2.0f;
  /** Damage at its middle; less out to its reach. */
  float damage = 0.0f;
  /** Whether it's fire (a fireball, and it sets zombies alight); else gore
   *  (a body bursting). */
  bool fiery = true;
  /** Whether a fiery one sets the zombies near its middle alight. */
  bool ignites = true;
};

/** The picks due are all made: the run goes on (PickSystem). */
struct [[sfs::event_news]] PicksDoneEvent
{
  /** Picks made this run. */
  int made = 0;
};

/** The run began: the horde starts coming (HordeSystem). */
struct [[sfs::event_news]] RunStartedEvent
{
};

/** A surge of the horde is on its way (HordeSystem). */
struct [[sfs::event_news]] HordeSurgeEvent
{
  /** Seconds until it comes. */
  float in = 3.0f;
};

/** The run is over (RunSystem). */
struct [[sfs::event_news]] RunEndedEvent
{
  /** Seconds it lasted. */
  float seconds = 0.0f;
  /** Zombies killed. */
  int kills = 0;
  /** Coins earned, before any bonus. */
  int coins = 0;
};

/** A tile of the town was cleared, the player far from it (TownSystem):
 *  what lay loose on it goes with it. */
struct [[sfs::event_news]] TileClearedEvent
{
  /** Its corners, the least and the most. */
  glm::vec2 lo{0.0f};
  glm::vec2 hi{0.0f};
};

/**
 * Whether a point lies on a cleared tile (its low edges in, its high ones
 * out, so a point on a shared edge is on one tile only).
 * @param cleared the cleared tile
 * @param at the point; its height doesn't count
 * @return true if it's on the tile
 */
inline bool covers(const TileClearedEvent& cleared, const glm::vec3& at)
{
  return at.x >= cleared.lo.x && at.x < cleared.hi.x && at.y >= cleared.lo.y &&
         at.y < cleared.hi.y;
}

/** Something that blows up was put back on a tile the player came back to,
 *  already spent there (TownSystem): it's as it was left. */
struct [[sfs::event_news]] SpentExplosiveRestoredEvent
{
  /** What was put back. */
  sfs::Entity entity;
};

/** The player asked to buy a lasting upgrade (Hud). */
struct [[sfs::event_news]] MetaUpgradeBoughtEvent
{
  /** What. */
  MetaUpgrade upgrade = MetaUpgrade::Toughness;
};

} // namespace rotgut
