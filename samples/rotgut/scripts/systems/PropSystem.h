#pragma once

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/system.h>
#include <engine/core/util/random.h>
#include "data/Events.h"

#include <vector>

namespace rotgut
{

/**
 * Keeps the streets stocked with things to shoot that blow up: while fewer
 * than the arena's most lie about (Scattered), another is put down every so
 * often at a clear spot round the player, not too near; those on a tile
 * that's cleared go with it (TileClearedEvent).
 *
 * Its own data: when the next one's due, and its random draws. Per step: a
 * timer, and now and then a spawn (a few overlap queries).
 */
class PropSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  void onTileCleared(const TileClearedEvent& cleared);

  std::vector<sfs::Entity> m_cleared;
  float m_nextIn = 0.0f;
  sfs::random::Stream m_random;
};

} // namespace rotgut
