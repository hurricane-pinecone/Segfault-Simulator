#pragma once

#include <glm/glm/ext/vector_float3.hpp>

#include <cstdint>

namespace rotgut
{

/**
 * The shoves a body took this step, added up (KnockbackService): what
 * KnockdownSystem turns into a stagger or a fall, then takes away.
 */
struct [[sfs::component]] Shove
{
  /** How fast they throw it, all told, m/s. */
  [[sfs::hide]] glm::vec3 velocity{0.0f};
  /** Where the hardest of them struck, in the world. */
  [[sfs::hide]] glm::vec3 point{0.0f};
  /** How hard the hardest of them was, m/s. */
  [[sfs::hide]] float hardest = 0.0f;
};

/**
 * A body staggering back from a shove (KnockdownSystem): its own legs don't
 * carry it until it's over, and its body slows from the shove.
 */
struct [[sfs::component]] Staggered
{
  /** Seconds it staggers for yet. */
  [[sfs::hide]] float left = 0.0f;
};

/** How far a knocked-down body is with getting back up. */
enum class [[sfs::reflect]] FallStage : uint8_t
{
  /** Limp, thrown about (its ragdoll simulating). */
  Lying,
  /** Back on its feet, playing its get-up clip. */
  GettingUp,
};

/**
 * A body knocked flat by a blast or a heavy shove, a zombie or a survivor
 * (KnockdownSystem): it lies limp, its ragdoll thrown, then gets back up
 * where it fell and goes on.
 */
struct [[sfs::component]] KnockedDown
{
  /** How far it is with getting up. */
  [[sfs::hide]] FallStage stage = FallStage::Lying;
  /** Seconds in this stage. */
  [[sfs::hide]] float time = 0.0f;
  /** Whether it lies face down (it gets up from its front). */
  [[sfs::hide]] bool faceDown = false;
};

} // namespace rotgut
