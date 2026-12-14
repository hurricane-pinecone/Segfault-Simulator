#pragma once

#include <engine/core/assets/scriptableObject.h>
#include <engine/core/ecs/entity.h>
#include "data/Body.h"
#include "data/ZombieSpec.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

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
  /** Each part's node in its model, in Part order (set in its prefab);
   *  invalid once shot off. */
  std::vector<sfs::Entity> parts;
  /** What each part can still take, by Part. */
  [[sfs::hide]] std::array<float, PART_COUNT> health{};
  /** Whether its parts have been found and its health set. */
  [[sfs::hide]] bool ready = false;
  /** Its speed against its spec's (later in a run, faster). */
  [[sfs::hide]] float pace = 1.0f;
  /** Seconds until it can strike again. */
  [[sfs::hide]] float cooldown = 0.0f;
  /** Whether it's swinging at its prey (near enough, on its feet). */
  [[sfs::hide]] bool swinging = false;
};

/** Whether a zombie has a part still. */
inline bool has(const Zombie& zombie, Part part)
{
  const auto index = static_cast<std::size_t>(part);
  return index < zombie.parts.size() && zombie.parts[index].isValid();
}

} // namespace rotgut
