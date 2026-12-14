#pragma once

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/system.h>
#include "data/Events.h"

#include <utility>
#include <vector>

namespace rotgut
{

/**
 * Clears remains away (gibs, corpses, wrecks): those of a kind due to go
 * soonest (their sfs::LifespanComponent's time left; none: last) when more
 * lie about than the scene's GoreSpec (Settings::gore) allows, and those on a
 * tile that's cleared (TileClearedEvent). Their lifespans clear the rest as
 * they run out.
 *
 * Its own data: the step's remains of each kind by time left, buffers reused
 * each step. Per step: one pass over the remains and a partial sort of each
 * kind.
 */
class RemainsSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  // Clears the remains in `left` (time left, remains) past `most`, those due
  // to go soonest first.
  void clear(std::vector<std::pair<float, sfs::Entity>>& left, int most);
  void onTileCleared(const TileClearedEvent& cleared);

  std::vector<std::pair<float, sfs::Entity>> m_corpses;
  std::vector<std::pair<float, sfs::Entity>> m_gibs;
  std::vector<std::pair<float, sfs::Entity>> m_wrecks;
  std::vector<sfs::Entity> m_cleared;
};

} // namespace rotgut
