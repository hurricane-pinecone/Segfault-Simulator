#pragma once

#include <engine/core/assets/prefabRef.h>
#include <engine/core/assets/scriptableObject.h>
#include "data/WeaponSpec.h"

#include <string>

namespace rotgut
{

/** A survivor a level up can offer to join the party, and the gun they bring.
 */
struct RecruitSpec : sfs::ScriptableObject
{
  /** Their name. */
  std::string title;
  /** A line about them, as the pick shows it. */
  std::string blurb;
  /** Their body (a Companion). */
  sfs::PrefabRef prefab;
  /** The gun they bring. */
  sfs::AssetRef<WeaponSpec> weapon;
};

} // namespace rotgut
