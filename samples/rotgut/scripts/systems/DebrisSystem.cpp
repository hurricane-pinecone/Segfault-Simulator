#include "systems/DebrisSystem.h"

#include <engine/core/components/contactReportComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/hierarchy/hierarchy.h>
#include "components/BodyPart.h"
#include "components/Explosive.h"
#include "components/Survivor.h"
#include "components/Zombie.h"
#include "data/Events.h"

#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>

namespace rotgut
{

namespace
{
// Seconds between a part's hurting blows.
constexpr float COOLDOWN = 0.25f;
// How much of it survivors take, and how hard it throws them, for each m/s.
constexpr float SURVIVOR_SHARE = 0.3f;
constexpr float SURVIVOR_KNOCK = 0.4f;
// Hitting this fast, m/s, a part tears through like a crit.
constexpr float TEARING = 12.0f;
// How hard a part shoves, against a round of the same damage.
constexpr float PUSH = 1.5f;
} // namespace

void DebrisSystem::create()
{
  registerComponent<Debris>();
  registerComponent<sfs::ContactReportComponent>();
}

void DebrisSystem::update(double deltaTime)
{
  const float dt = static_cast<float>(deltaTime);

  for (auto [debris, report] :
       getEntities<Debris, const sfs::ContactReportComponent>().components())
  {
    debris.cooldown = std::max(debris.cooldown - dt, 0.0f);

    if (!debris.flying)
      continue;

    for (const sfs::Contact3D& contact : report.begun)
    {
      // b against the part (a): the part's way into it is the other way.
      const float speed = glm::length(contact.relativeVelocity);

      if (debris.cooldown > 0.0f || speed < debris.minSpeed || contact.trigger)
        continue;

      const glm::vec3 into = -contact.relativeVelocity / speed;
      const float damage = speed * debris.damagePerSpeed;

      if (const sfs::Entity zombie =
              sfs::hierarchy::findAncestor<Zombie>(contact.b);
          zombie.isValid())
      {
        debris.cooldown = COOLDOWN;
        send(ZombieShotEvent{zombie,
                             contact.point,
                             into,
                             damage,
                             speed >= TEARING,
                             true,
                             0.0f,
                             0.0f,
                             false,
                             PUSH,
                             partOf(contact.b)});
      }
      else if (contact.b.hasComponent<Survivor>())
      {
        debris.cooldown = COOLDOWN;
        send(SurvivorBlastedEvent{contact.b,
                                  damage * SURVIVOR_SHARE,
                                  contact.point - into,
                                  speed * SURVIVOR_KNOCK});
      }
    }
  }
}

} // namespace rotgut
