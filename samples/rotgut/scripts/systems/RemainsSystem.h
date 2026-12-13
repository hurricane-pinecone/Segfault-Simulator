#pragma once

#include <sfs/sfs.h>
#include "components/Remains.h"

#include <utility>
#include <vector>

namespace rotgut
{

/**
 * Clears remains away (gibs, corpses) once they've lain long enough, and the
 * oldest of a kind when more lie about than the scene's GoreSpec ("gore")
 * allows.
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

  std::vector<std::pair<float, sfs::Entity>> m_corpses;
  std::vector<std::pair<float, sfs::Entity>> m_gibs;
  std::vector<std::pair<float, sfs::Entity>> m_wrecks;
};

} // namespace rotgut
