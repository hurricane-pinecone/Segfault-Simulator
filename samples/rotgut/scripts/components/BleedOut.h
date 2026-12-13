#pragma once

#include <engine/core/ecs/entity.h>

namespace rotgut
{

/**
 * A body fallen dead that's yet to bleed out (GoreService): BleedOutSystem
 * lays its pool under `middle` once it comes to rest, then takes this away.
 */
struct [[sfs::component]] BleedOut
{
  /** The part the pool wells up under: its middle, as it lands. */
  [[sfs::hide]] sfs::Entity middle;
  /** Seconds it's been falling. */
  [[sfs::hide]] float waited = 0.0f;
};

} // namespace rotgut
