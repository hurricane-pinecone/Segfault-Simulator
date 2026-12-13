#pragma once

#include <sfs/sfs.h>
#include "data/Upgrades.h"

#include <array>

namespace rotgut
{

/** The picks level ups have earned: PickSystem's; the HUD shows them. */
struct [[sfs::scene_data]] Picks
{
  /** What the pick showing offers. */
  std::array<Offer, 3> choices{};
  /** Picks still to make, the one showing included. */
  int due = 0;
  /** Picks made this run. */
  int made = 0;
};

} // namespace rotgut
