#pragma once

#include <sfs/sfs.h>
#include "components/Mover.h"

namespace rotgut
{

/**
 * How everything that walks turns: each Mover's Facing node toward the way
 * its rigid body is asked to go, or the way it looks.
 *
 * Its own data: none. Per step: one pass over the movers.
 */
class MovementSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  // Finds a mover's Facing node below it (once its model has loaded); false
  // while it's not there yet.
  static bool findFacing(const sfs::Entity& entity, Mover& mover);
};

} // namespace rotgut
