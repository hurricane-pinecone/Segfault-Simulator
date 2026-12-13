#pragma once

#include <engine/core/assets/prefabRef.h>
#include <engine/core/assets/scriptableObject.h>

#include <glm/glm/ext/vector_float3.hpp>

#include <string>
#include <vector>

namespace rotgut
{

/**
 * A place on a tile where a prop may stand: one of its choices, or nothing,
 * as the town's draws for that tile fall.
 */
struct [[sfs::reflect]] PropSlot
{
  /** What may stand there, one picked. */
  std::vector<sfs::PrefabRef> choices;
  /** Where, from the tile's middle, metres. */
  glm::vec3 at{0.0f};
  /** Which way it faces, degrees about Z. */
  float yaw = 0.0f;
  /** How far its facing may stray either way, degrees. */
  [[sfs::range(0, 180)]] float yawJitter = 0.0f;
  /** How likely something stands there, 0 to 1. */
  [[sfs::range(0, 1)]] float chance = 1.0f;
};

/** A kind of town block: its ground (its roads round it included), and the
 *  props it may have. */
struct BlockSpec : sfs::ScriptableObject
{
  /** What it's called. */
  std::string title;
  /** Its ground: what's drawn and stood on, the tile's middle its origin. */
  sfs::PrefabRef ground;
  /** How often it's picked against the others. */
  [[sfs::range(0, 100)]] float weight = 1.0f;
  /** Where its props may stand. */
  std::vector<PropSlot> slots;
};

} // namespace rotgut
