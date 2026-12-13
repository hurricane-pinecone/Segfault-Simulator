#pragma once

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/service.h>
#include "data/Events.h"

#include <glm/glm/ext/vector_float3.hpp>

namespace rotgut
{

/**
 * What dying does to a body: it stops, hunts and is hunted no more, and goes
 * quiet (Dead). Its capsule goes and its ragdoll goes limp, thrown along the
 * shots that killed it, harder the more damage they did. A zombie's corpse
 * lies about as remains; one blown apart is taken away, its parts already
 * flying.
 */
class DeathService : public sfs::Service
{
protected:
  void create() override;

private:
  // Leaves `body` dead: it stops, and its ragdoll goes limp.
  static void fall(const sfs::Entity& body);
  void onCompanionLost(const CompanionLostEvent& lost);
  void onCorpseShot(const CorpseShotEvent& shot);
  void onPlayerDied(const PlayerDiedEvent& died);
  void onZombieKilled(const ZombieKilledEvent& killed);
  // Throws `body`'s ragdoll along a shot of `damage` that hit at `point`.
  static void push(const sfs::Entity& body,
                   const glm::vec3& point,
                   const glm::vec3& direction,
                   float damage);
};

} // namespace rotgut
