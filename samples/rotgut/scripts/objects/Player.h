#pragma once

#include <sfs/sfs.h>
#include "components/Survivor.h"

namespace rotgut
{

/**
 * The player: runs on the left stick, WASD or the arrow keys, setting their
 * rigid body's velocity at their Survivor's speed. Their gun is their Gunner
 * (GunnerSystem fires it), their body their Survivor (SurvivorSystem's).
 */
class Player : public sfs::GameObject
{
protected:
  void onProcessInput(const sfs::Input& input) override;
};

} // namespace rotgut
