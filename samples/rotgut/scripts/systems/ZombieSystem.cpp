#include "systems/ZombieSystem.h"

#include <engine/core/animation/animationName.h>
#include <engine/core/components/transformComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/hierarchy/hierarchy.h>
#include <engine/runtime/animation/animationMarkerEvent.h>
#include "components/Knockback.h"
#include "components/Tracker.h"
#include "components/Zombie.h"
#include "data/Body.h"
#include "data/Events.h"
#include "data/ZombieSpec.h"

#include <algorithm>

namespace rotgut
{

namespace
{

// The attack clip's moment its swing connects.
constexpr sfs::AnimationName HIT = sfs::animationName("hit");

} // namespace

void ZombieSystem::create()
{
  registerComponent<Zombie>();
  registerComponent<Tracker>();
  registerComponent<sfs::TransformComponent>();
  m_markers = consumer<sfs::AnimationMarkerEvent>();
}

void ZombieSystem::update(double deltaTime)
{
  const float dt = static_cast<float>(deltaTime);

  for (auto [entity, zombie, tracker] : getEntities<Zombie, Tracker>())
  {
    zombie.swinging = false;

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

    // On its feet, it swings as it closes in.
    zombie.swinging = !crawling && tracker.prey.isValid() &&
                      tracker.distance < spec.swingReach;

    // One with no legs bites at its ankles, every attack interval; one on
    // its feet strikes as its swing connects (below).
    zombie.cooldown = std::max(zombie.cooldown - dt, 0.0f);

    if (!crawling || !tracker.inReach || zombie.cooldown > 0.0f)
      continue;

    zombie.cooldown = spec.attackInterval;
    strike(entity, zombie);
  }

  for (auto [rig, marker] : m_markers.read())
  {
    if (marker.marker != HIT)
      continue;

    const sfs::Entity entity = sfs::hierarchy::findAncestor<Zombie>(rig);
    const Zombie* zombie = entity.getComponent<const Zombie>();

    if (zombie && zombie->state == ZombieState::Attacking &&
        !entity.hasComponent<KnockedDown>() &&
        !entity.hasComponent<Staggered>())
      strike(entity, *zombie);
  }
}

bool ZombieSystem::prepare(const sfs::Entity& entity, Zombie& zombie)
{
  if (!has(zombie, Part::Torso))
    return false;

  const ZombieSpec& spec = zombie.spec.getOrDefault();

  for (int part = 0; part < PART_COUNT; ++part)
  {
    const Part which = static_cast<Part>(part);
    const float body =
        which == Part::Torso ? spec.torsoHealth : spec.limbHealth;
    zombie.health[part] = which == Part::Head ? spec.headHealth : body;
  }

  zombie.ready = true;
  return true;
}

void ZombieSystem::strike(const sfs::Entity& entity, const Zombie& zombie)
{
  const Tracker* tracker = entity.getComponent<const Tracker>();
  const auto* transform = entity.getComponent<const sfs::TransformComponent>();

  if (!tracker || !transform || !tracker->inReach)
    return;

  // One with no arms only bites.
  const ZombieSpec& spec = zombie.spec.getOrDefault();
  const bool armless = !has(zombie, Part::ArmL) && !has(zombie, Part::ArmR);
  send(ZombieStrikeEvent{tracker->prey,
                         spec.attackDamage * (armless ? 0.5f : 1.0f),
                         transform->position,
                         armless ? 0.0f : spec.knock});
}

} // namespace rotgut
