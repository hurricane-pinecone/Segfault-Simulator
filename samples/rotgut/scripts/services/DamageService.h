#pragma once

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/service.h>
#include "components/Zombie.h"
#include "data/Body.h"
#include "data/Events.h"

#include <glm/glm/ext/vector_float3.hpp>

namespace rotgut
{

/**
 * What a shot does to a zombie: works out the part it hit from where it hit,
 * takes that part's health and kills the zombie when its head or torso goes
 * (ZombieKilledEvent). A critical hit that spends a part shoots it off
 * (LimbSeveredEvent): a head to any gun's crit, an arm or leg only to a
 * dismembering gun's (other hits on a spent limb go into the body), which
 * also blows a body apart when the blow is far past what it could take. What
 * dying does to the body is DeathService's.
 */
class DamageService : public sfs::Service
{
protected:
  void create() override;

private:
  // Marks it dead and says so; blown apart, every part comes off.
  void kill(const sfs::Entity& zombie,
            Zombie& body,
            const ZombieShotEvent& shot,
            bool explode);
  void onZombieShot(const ZombieShotEvent& shot);
  // The part a shot at `point` hit, from where it is against the body's
  // Facing node.
  static Part partHit(const Zombie& body,
                      const sfs::Entity& facing,
                      const glm::vec3& point);
  // Takes a part off, with its stump left raw.
  void sever(const sfs::Entity& zombie,
             Zombie& body,
             Part part,
             const glm::vec3& direction,
             float force);
};

} // namespace rotgut
