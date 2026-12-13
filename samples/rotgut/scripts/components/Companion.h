#pragma once

#include <engine/core/assets/scriptableObject.h>
#include "data/RecruitSpec.h"

namespace rotgut
{

/**
 * A survivor who joined the party: CompanionSystem keeps them at their place
 * near the player.
 */
struct [[sfs::component]] Companion
{
  /** Who they are. */
  sfs::AssetRef<RecruitSpec> recruit;
  /** Their place about the player (0, 1, 2, ...). */
  [[sfs::hide]] int slot = 0;
};

} // namespace rotgut
