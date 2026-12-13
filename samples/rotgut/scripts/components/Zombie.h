#pragma once

#include <sfs/sfs.h>
#include "data/Body.h"
#include "data/ZombieSpec.h"

#include <array>
#include <cstdint>

namespace rotgut
{

/** What a zombie is doing. */
enum class [[sfs::reflect]] ZombieState : uint8_t
{
  Walking,
  Attacking,
  Crawling,
  Dead,
};

/**
 * A zombie: what kind, what's left of it, and what it's doing. Its body is
 * the model below it, one node a part, found once it's loaded
 * (ZombieSystem); DamageService takes parts off and kills it. It hunts as a
 * Tracker, walks as a Mover, groans with its Voice and is drawn by its
 * BodyAnimation.
 */
struct [[sfs::component]] Zombie
{
  /** What kind of zombie. */
  sfs::AssetRef<ZombieSpec> spec;

  /** What it's doing. */
  [[sfs::hide]] ZombieState state = ZombieState::Walking;
  /** Each part's node, by Part; invalid once shot off. */
  [[sfs::hide]] std::array<sfs::Entity, PART_COUNT> parts{};
  /** What each part can still take, by Part. */
  [[sfs::hide]] std::array<float, PART_COUNT> health{};
  /** Whether its parts have been found and its health set. */
  [[sfs::hide]] bool ready = false;
  /** Its speed against its spec's (later in a run, faster). */
  [[sfs::hide]] float pace = 1.0f;
  /** Seconds until it can strike again. */
  [[sfs::hide]] float cooldown = 0.0f;
};

/** Whether a zombie has a part still. */
inline bool has(const Zombie& zombie, Part part)
{
  return zombie.parts[static_cast<std::size_t>(part)].isValid();
}

/**
 * The zombie an entity is, or is a part of (a fallen one's limb).
 * @param entity what was struck
 * @param part set to the part it is (its hips count as its torso), or -1 for
 *        the zombie itself
 * @return the zombie, or an invalid entity if it's none
 */
inline sfs::Entity zombieOf(const sfs::Entity& entity, int& part)
{
  part = -1;

  if (entity.hasComponent<Zombie>())
    return entity;

  for (sfs::Entity at = sfs::hierarchy::parentOf(entity); at.isValid();
       at = sfs::hierarchy::parentOf(at))
    if (const Zombie* zombie = at.getComponent<const Zombie>())
    {
      part = static_cast<int>(Part::Torso);

      for (int i = 0; i < PART_COUNT; ++i)
        if (zombie->parts[i] == entity)
          part = i;

      return at;
    }

  return {};
}

} // namespace rotgut
