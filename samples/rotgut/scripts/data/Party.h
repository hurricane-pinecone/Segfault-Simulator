#pragma once

#include <sfs/sfs.h>
#include "data/Upgrades.h"

#include <cstdint>

namespace rotgut
{

/**
 * The party's run: the level it's reached on its kills, and the upgrades that
 * help everyone (body and rare party ones). PartyService's; everything else
 * reads it.
 */
struct [[sfs::scene_data]] Party
{
  /** Its level, from 1. */
  int level = 1;
  /** Experience toward the next level. */
  int xp = 0;
  /** The body and party upgrades taken, counted (countOf()). */
  uint64_t upgrades = 0;
};

} // namespace rotgut
