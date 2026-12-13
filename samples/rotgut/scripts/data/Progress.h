#pragma once

#include "data/Upgrades.h"

#include <array>
#include <cstddef>

namespace rotgut
{

/**
 * What lasts between runs, kept as the "progress" save: the coins banked and
 * the lasting upgrades bought with them. ProgressService's; everything else
 * reads it.
 */
struct [[sfs::scene_data]] Progress
{
  /** Coins to spend. */
  int coins = 0;
  /** The longest run, in seconds. */
  float bestTime = 0.0f;
  /** Zombies killed, over every run. */
  int totalKills = 0;
  /** Runs played. */
  int runs = 0;
  /** Each lasting upgrade's level, by MetaUpgrade. */
  std::array<int, META_UPGRADE_COUNT> levels{0, 0, 0, 0};
};

/**
 * A lasting upgrade's level.
 * @param progress what's been bought
 * @param upgrade which
 * @return its level, 0 for none
 */
inline int levelOf(const Progress& progress, MetaUpgrade upgrade)
{
  return progress.levels[static_cast<std::size_t>(upgrade)];
}

} // namespace rotgut
