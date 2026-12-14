#pragma once

#include <engine/core/ecs/entity.h>

namespace rotgut
{

/**
 * How a body (the player, a zombie) animates: its model's animator, whose
 * controller picks the clips from what BodyAnimationSystem says the body is
 * doing, and the paces its gaits are made at.
 */
struct [[sfs::component]] BodyAnimation
{
  /** The speed, m/s, the walk clip plays at as made; faster plays it faster. */
  [[sfs::range(0.1, 20)]] float walkStride = 1.4f;
  /** The speed, m/s, the crawl clip plays at as made. */
  [[sfs::range(0.1, 20)]] float crawlStride = 0.55f;
  /** Whether it was getting up at the last update (its get-up started). */
  [[sfs::hide]] bool gettingUp = false;
  /** Its model's animator. */
  [[sfs::hide]] sfs::Entity rig;
};

} // namespace rotgut
