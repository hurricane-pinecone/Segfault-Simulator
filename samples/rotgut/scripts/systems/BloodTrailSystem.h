#pragma once

#include <sfs/sfs.h>
#include "components/BloodTrail.h"

#include <random>

namespace rotgut
{

/**
 * Smears blood behind each BloodTrail as its body moves: a mark every so far
 * (the GoreSpec's trailSpacing), laid along the way it went, fainter as its
 * wound runs dry.
 *
 * Its own data: its random draws. Per step: one pass over the trails, and a
 * mark now and then; nothing allocated.
 */
class BloodTrailSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  std::minstd_rand m_random;
};

} // namespace rotgut
