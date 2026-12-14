#pragma once

#include <engine/core/ecs/system.h>
#include <engine/core/util/random.h>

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
  sfs::random::Stream m_random;
};

} // namespace rotgut
