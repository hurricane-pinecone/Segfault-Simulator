#include "systems/ZombieSystem.h"

#include "components/Knockback.h"
#include "components/Tracker.h"
#include "data/Events.h"

#include <algorithm>

namespace rotgut
{

void ZombieSystem::create()
{
  registerComponent<Zombie>();
  registerComponent<Tracker>();
  registerComponent<sfs::TransformComponent>();
}

void ZombieSystem::update(double deltaTime)
{
  const float dt = static_cast<float>(deltaTime);

  for (auto [entity, zombie, tracker, transform] :
       getEntities<Zombie, Tracker, const sfs::TransformComponent>())
  {
    if (zombie.state == ZombieState::Dead ||
        (!zombie.ready && !prepare(entity, zombie)))
      continue;

    // Down or reeling, it can't strike.
    if (entity.hasComponent<KnockedDown>() || entity.hasComponent<Staggered>())
      continue;

    const ZombieSpec& spec = zombie.spec.getOrDefault();

    // A leg gone, it can't stand: it drags itself along.
    if (!has(zombie, Part::LegL) || !has(zombie, Part::LegR))
      zombie.state = ZombieState::Crawling;

    const bool crawling = zombie.state == ZombieState::Crawling;
    tracker.speed = (crawling ? spec.crawlSpeed : spec.speed) * zombie.pace;
    tracker.reach = spec.attackReach;

    if (!crawling)
      zombie.state =
          tracker.inReach ? ZombieState::Attacking : ZombieState::Walking;

    // One with no legs bites at its ankles; one with no arms only bites.
    zombie.cooldown = std::max(zombie.cooldown - dt, 0.0f);

    if (!tracker.inReach || zombie.cooldown > 0.0f)
      continue;

    zombie.cooldown = spec.attackInterval;
    const bool armless = !has(zombie, Part::ArmL) && !has(zombie, Part::ArmR);
    send(ZombieStrikeEvent{tracker.prey,
                           spec.attackDamage * (armless ? 0.5f : 1.0f),
                           transform.position,
                           armless ? 0.0f : spec.knock});
  }
}

bool ZombieSystem::prepare(const sfs::Entity& entity, Zombie& zombie)
{
  for (const sfs::Entity node : sfs::hierarchy::descendants(entity))
    if (const auto* name = node.getComponent<const sfs::NameComponent>())
      for (int part = 0; part < PART_COUNT; ++part)
        if (name->name == PART_NODES[part])
          zombie.parts[part] = node;

  if (!has(zombie, Part::Torso))
    return false;

  const ZombieSpec& spec = zombie.spec.getOrDefault();

  for (int part = 0; part < PART_COUNT; ++part)
  {
    const Part which = static_cast<Part>(part);
    zombie.health[part] = which == Part::Head    ? spec.headHealth
                          : which == Part::Torso ? spec.torsoHealth
                                                 : spec.limbHealth;
  }

  zombie.ready = true;
  return true;
}

} // namespace rotgut
