#pragma once

#include <engine/core/assets/scriptableObject.h>
#include "data/WeaponSpec.h"

namespace rotgut
{

/** The guns a run can find (the level-up picks offer them). */
struct ArsenalSpec : sfs::ScriptableObject
{
  /** Every gun on offer. */
  sfs::AssetRefList<WeaponSpec> weapons;
};

} // namespace rotgut
