#pragma once

#include <engine/core/ecs/entity.h>

#include <string>

namespace rotgut
{

/**
 * The clips a body's model plays (the player, a zombie), and how fast:
 * BodyAnimationSystem picks one from what the body is doing.
 */
struct [[sfs::component]] BodyAnimation
{
  /** Played on its feet, on the move. */
  std::string walkClip = "walk";
  /** Played on its feet, standing still; empty: whatever's playing goes on. */
  std::string idleClip;
  /** Played dragging itself along, with no legs; empty: it never crawls. */
  std::string crawlClip;
  /** Played swinging at what it's caught; empty: it never swings. */
  std::string attackClip;
  /** Played once as it dies. */
  std::string dieClip = "die";
  /** Played once getting up from its back, and from its front, after being
   *  knocked flat. */
  std::string getUpBackClip = "getUpBack";
  std::string getUpFrontClip = "getUpFront";
  /** The speed, m/s, the walk clip plays at as made; faster plays it faster. */
  [[sfs::range(0.1, 20)]] float walkStride = 1.4f;
  /** The speed, m/s, the crawl clip plays at as made. */
  [[sfs::range(0.1, 20)]] float crawlStride = 0.55f;

  /** Its model's animator. */
  [[sfs::hide]] sfs::Entity rig;
};

} // namespace rotgut
