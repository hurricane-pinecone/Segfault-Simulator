#pragma once

#include <cstdint>
#include <unordered_map>

namespace rotgut
{

/**
 * The run's town: what it's made from, and what's been blown up on tiles
 * the player has left (so they come back as they were left). TownSystem's.
 */
struct [[sfs::scene_data]] Town
{
  /** What the run's town is made from: the same seed, the same town. */
  [[sfs::hide]] uint32_t seed = 0;
  /** For each tile left (its key, TownSystem's), the props on it spent:
   *  bit i, its slot i. */
  [[sfs::hide]] std::unordered_map<uint64_t, uint64_t> spent;
};

} // namespace rotgut
