#pragma once

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/system.h>
#include "data/BlockSpec.h"
#include "data/TownSpec.h"

#include <cstdint>
#include <vector>

namespace rotgut
{

/**
 * The endless town (the scene's TownSpec, "town"): makes the tiles the
 * player nears and clears those they've gone far from (TileClearedEvent),
 * one tile made a step at most. A tile is a block, picked by weight and
 * turned a quarter at random, and the props its slots and the roadside slots
 * draw, all from the run's seed (Town): the same tile each time it's made.
 * What blew up on a tile is noted as it's cleared, and comes back spent
 * (SpentExplosiveRestoredEvent).
 *
 * Its own data: a reused list of the tiles leaving. Per step: a pass over the
 * tiles made (a handful), and over the tiles in reach for one to make;
 * making a tile spawns its ground and props.
 */
class TownSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  // Notes what blew up on a tile, tells of it going, and clears it.
  void clear(const sfs::Entity& tile, const TownSpec& spec);
  // Makes the tile at (x, y) of the grid.
  void make(int x, int y, const TownSpec& spec);
  // Puts what a slot draws on the tile at (x, y) (none if its draw comes up
  // empty); `turn` is its frame's yaw on the tile, degrees. Marks the slot in
  // `explosives` if what's put there blows up.
  void place(const sfs::Entity& tile,
             int x,
             int y,
             int slot,
             const PropSlot& spec,
             float turn,
             uint64_t spent,
             uint64_t& explosives);

  std::vector<sfs::Entity> m_leaving;
};

} // namespace rotgut
