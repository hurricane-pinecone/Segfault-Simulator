#pragma once

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/system.h>
#include "data/Events.h"

#include <utility>
#include <vector>

namespace rotgut
{

/**
 * Clears remains away (gibs, corpses) once they've lain long enough, the
 * oldest of a kind when more lie about than the scene's GoreSpec
 * (Settings::gore) allows, and those on a tile that's cleared
 * (TileClearedEvent).
 *
 * Its own data: the step's remains of each kind by age, buffers reused each
 * step. Per step: one pass over the remains and a partial sort of each kind.
 */
class RemainsSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  // Clears the remains in `aged` past `most`, the oldest first, and every
  // one past its life.
  void clear(std::vector<std::pair<float, sfs::Entity>>& aged, int most);
  void onTileCleared(const TileClearedEvent& cleared);

  std::vector<std::pair<float, sfs::Entity>> m_corpses;
  std::vector<std::pair<float, sfs::Entity>> m_gibs;
  std::vector<std::pair<float, sfs::Entity>> m_wrecks;
  std::vector<sfs::Entity> m_cleared;
};

} // namespace rotgut
