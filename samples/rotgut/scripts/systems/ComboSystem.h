#pragma once

#include <sfs/sfs.h>
#include "data/Events.h"
#include "data/RunState.h"

namespace rotgut
{

/**
 * Keeps the kill streak: each kill within a moment of the last adds to it,
 * and the longer it runs the more each kill's coins and experience are
 * worth; a moment without one ends it. Owns the scene's Combo.
 *
 * Its own data: none. Per step: a timer.
 */
class ComboSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  void onZombieKilled(const ZombieKilledEvent& killed);
};

} // namespace rotgut
