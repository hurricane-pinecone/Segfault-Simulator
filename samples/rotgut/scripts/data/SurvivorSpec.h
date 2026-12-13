#pragma once

#include <engine/core/assets/scriptableObject.h>
#include "data/WeaponSpec.h"

namespace rotgut
{

/** A survivor's body and gun as they join, before any upgrade. */
struct SurvivorSpec : sfs::ScriptableObject
{
  /** Health. */
  [[sfs::range(1, 500)]] float health = 100.0f;
  /** Running speed, m/s. */
  [[sfs::range(0, 15)]] float speed = 5.5f;
  /** The gun they start with, if what they are gives them none. */
  sfs::AssetRef<WeaponSpec> weapon;
  /** Seconds it can't be hurt again after a blow. */
  [[sfs::range(0, 3)]] float hurtGrace = 0.35f;
};

} // namespace rotgut
