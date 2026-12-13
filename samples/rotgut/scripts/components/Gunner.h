#pragma once

#include <engine/core/assets/scriptableObject.h>
#include <engine/core/ecs/entity.h>
#include "data/WeaponSpec.h"

#include <glm/glm/ext/vector_float3.hpp>

#include <cstdint>

namespace rotgut
{

/**
 * Someone with a gun (the player, a companion): GunnerSystem aims it at the
 * nearest zombie it can see, fires and reloads it. The upgrades on it are
 * its own (how they change it: Firing.h).
 */
struct [[sfs::component]] Gunner
{
  /** The gun in their hand; empty: their SurvivorSpec's. */
  sfs::AssetRef<WeaponSpec> weapon;
  /** The node of their model a gun is held by (set in its prefab). */
  [[sfs::part("Hand")]] sfs::Entity hand;
  /** The gun upgrades on it, counted (countOf()). */
  [[sfs::hide]] uint64_t upgrades = 0;
  /** Whether the gun's in hand and loaded. */
  [[sfs::hide]] bool armed = false;
  /** Rounds left in the magazine. */
  [[sfs::hide]] int ammo = 0;
  /** Seconds of the reload under way left (0: none). */
  [[sfs::hide]] float reloading = 0.0f;
  /** Seconds until the gun can fire again. */
  [[sfs::hide]] float cooldown = 0.0f;
  /** Which way they aim (unit, flat). */
  [[sfs::hide]] glm::vec3 aim{1.0f, 0.0f, 0.0f};
};

} // namespace rotgut
