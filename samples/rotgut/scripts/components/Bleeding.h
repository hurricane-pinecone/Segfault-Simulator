#pragma once

#include <sfs/sfs.h>

namespace rotgut
{

/**
 * A wound bleeding through its ParticleEmitterComponent (a stump, a gib):
 * BleedingSystem slows it as it runs dry, then stops it.
 */
struct [[sfs::component]] Bleeding
{
  /** Seconds it bleeds on for. */
  float left = 6.0f;
};

} // namespace rotgut
