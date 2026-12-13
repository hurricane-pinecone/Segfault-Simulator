#pragma once

#include <sfs/sfs.h>

namespace rotgut
{

/** A body that has died (DeathService): it lies where it fell. */
struct [[sfs::tag]] Dead
{
};

/**
 * A dead body still falling, its ragdoll simulating (CorpseSystem): once it
 * has lain still a moment it's frozen where it lies.
 */
struct [[sfs::component]] Settling
{
  /** Seconds since it went limp. */
  [[sfs::hide]] float time = 0.0f;
  /** Seconds it has lain still. */
  [[sfs::hide]] float still = 0.0f;
};

} // namespace rotgut
