#pragma once

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/system.h>

#include <vector>

namespace rotgut
{

/**
 * Lays the dead to rest: a body whose ragdoll is still falling (Settling)
 * is frozen where it lies once every bone has been still a moment, or after
 * a while at the latest: its ragdoll keeps its pose and stops simulating, so
 * a street of corpses costs physics nothing (a blast throws one again).
 *
 * Its own data: a reused list of the bodies laid to rest each update. Per
 * step: for each body still falling, its bones' speeds.
 */
class CorpseSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  std::vector<sfs::Entity> m_done;
};

} // namespace rotgut
