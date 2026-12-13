#pragma once

#include <engine/core/assets/scriptableObject.h>
#include "data/BlockSpec.h"

#include <vector>

namespace rotgut
{

/**
 * The endless town a run is played in: square tiles, each a block with half
 * a road down each side, made as the player nears them and cleared once
 * they're far.
 */
struct TownSpec : sfs::ScriptableObject
{
  /** A tile's width, metres. */
  [[sfs::range(8, 200)]] float tileSize = 48.0f;
  /** How near the player must come to a tile for it to be made, metres. */
  [[sfs::range(5, 200)]] float loadDistance = 32.0f;
  /** How far the player must go from a tile for it to be cleared, metres
   *  (beyond loadDistance, so one isn't made and cleared over and over). */
  [[sfs::range(10, 400)]] float unloadDistance = 64.0f;
  /** The kinds of block, picked by weight for each tile. */
  sfs::AssetRefList<BlockSpec> blocks;
  /** Props every tile may have along one of its roads (the +X one), repeated
   *  along each of its four. */
  std::vector<PropSlot> roadside;
};

} // namespace rotgut
