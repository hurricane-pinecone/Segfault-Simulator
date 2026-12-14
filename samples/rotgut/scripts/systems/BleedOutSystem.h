#pragma once

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/system.h>
#include <engine/core/util/random.h>

#include <vector>

namespace rotgut
{

/**
 * Lays each fallen body's pool of blood where it comes to rest: under its
 * middle once that has stopped moving (a body thrown lands well away from
 * where it was shot), or after a while at the latest.
 *
 * Its own data: the draws for the pools' turn and shape, and a reused list
 * of the bodies done this update. Per step: one pass over the bodies still
 * falling (a velocity read each).
 */
class BleedOutSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  // The bodies that bled out this update: their BleedOut goes after the loop.
  std::vector<sfs::Entity> m_bled;
  sfs::random::Stream m_random;
};

} // namespace rotgut
