#pragma once

#include <sfs/sfs.h>
#include "components/Bleeding.h"

namespace rotgut
{

/**
 * Runs each Bleeding wound dry: its emitter spurts less as its time runs
 * out, then stops.
 *
 * Its own data: none. Per step: one pass over the wounds.
 */
class BleedingSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;
};

} // namespace rotgut
