#pragma once

#include <engine/core/ecs/entity.h>

#include <glm/glm/ext/vector_float2.hpp>

namespace rotgut
{

/**
 * Something that hunts (a zombie, or any enemy): TrackingSystem walks it at
 * the nearest Prey at its speed, keeps it apart from the others hunting,
 * takes it round what's in its way, and stops it within reach. Its owner
 * sets its speed and reach; TrackingSystem says what it's after.
 */
struct [[sfs::component]] Tracker
{
  /** How fast it goes after its prey, m/s. */
  [[sfs::range(0, 20)]] float speed = 1.4f;
  /** How near it comes before it stops, in metres from the prey's middle. */
  [[sfs::range(0.1, 10)]] float reach = 1.0f;

  /** What it's after; invalid while there's none. */
  [[sfs::hide]] sfs::Entity prey;
  /** How far its prey is, in metres (flat). */
  [[sfs::hide]] float distance = 0.0f;
  /** Whether its prey is within its reach. */
  [[sfs::hide]] bool inReach = false;
  /** Which way it's going round something in its way (unit, flat). */
  [[sfs::hide]] glm::vec2 detour{0.0f};
  /** Seconds it goes round for. */
  [[sfs::hide]] float detourFor = 0.0f;
  /** Seconds until it next looks ahead for something in its way. */
  [[sfs::hide]] float feelIn = 0.0f;
};

/** What trackers hunt (the player, while alive). */
struct [[sfs::tag]] Prey
{
};

} // namespace rotgut
