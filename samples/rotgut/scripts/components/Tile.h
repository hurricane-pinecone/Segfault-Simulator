#pragma once

#include <cstdint>

namespace rotgut
{

/** A tile of the town, made (TownSystem): its ground, its props below it. */
struct [[sfs::component]] Tile
{
  /** Where it is in the town's grid, tiles from the origin's. */
  [[sfs::hide]] int x = 0;
  [[sfs::hide]] int y = 0;
  /** The slots that held something that blows up when it was made: bit i,
   *  slot i. */
  [[sfs::hide]] uint64_t explosives = 0;
};

/** A prop a tile put in one of its slots (TownSystem). */
struct [[sfs::component]] TileSlot
{
  /** Which slot: the block's own first, then the roadside ones, side by
   *  side. */
  [[sfs::hide]] int slot = 0;
};

} // namespace rotgut
