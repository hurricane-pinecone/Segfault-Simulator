#pragma once

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/service.h>
#include "data/Events.h"

#include <glm/glm/ext/vector_float3.hpp>

namespace rotgut
{

/**
 * What hits shove: every shot or blast that strikes a living zombie, harder
 * the more damage and push it has and the lighter the zombie (its spec's
 * heft), a brute's blow on the living (its knock), and a blast or wreckage
 * catching them. Each is added to the body's Shove for this step;
 * KnockdownSystem makes a stagger or a fall of it.
 */
class KnockbackService : public sfs::Service
{
protected:
  void create() override;

private:
  void onSurvivorBlasted(const SurvivorBlastedEvent& blasted);
  void onZombieShot(const ZombieShotEvent& shot);
  void onZombieStrike(const ZombieStrikeEvent& strike);
  // Adds `velocity` to the shoves `body` took this step, struck at `point`.
  static void shove(const sfs::Entity& body,
                    const glm::vec3& point,
                    const glm::vec3& velocity);
};

} // namespace rotgut
