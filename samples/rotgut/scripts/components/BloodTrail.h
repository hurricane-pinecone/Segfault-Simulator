#pragma once

#include <sfs/sfs.h>

#include <glm/glm/ext/vector_float2.hpp>

namespace rotgut
{

/**
 * A body dragging a bleeding wound along the ground (a zombie crawling on
 * its stump): BloodTrailSystem smears blood behind it as it goes, thinning
 * as the wound runs dry.
 */
struct [[sfs::component]] BloodTrail
{
  /** Seconds it bleeds on for. */
  [[sfs::range(0, 300)]] float left = 30.0f;

  /** Where its last smear ended. */
  [[sfs::hide]] glm::vec2 lastMark{0.0f};
  /** Whether it has started its trail. */
  [[sfs::hide]] bool started = false;
};

} // namespace rotgut
