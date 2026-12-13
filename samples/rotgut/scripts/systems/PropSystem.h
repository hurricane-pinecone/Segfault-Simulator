#pragma once

#include <sfs/sfs.h>
#include "components/Explosive.h"

#include <random>

namespace rotgut
{

/**
 * Keeps the arena stocked with things to shoot that blow up: while fewer
 * than the arena's most lie about (Scattered), another is put down every so
 * often at a clear spot away from the player.
 *
 * Its own data: when the next one's due, and its random draws. Per step: a
 * timer, and now and then a spawn (a few overlap queries).
 */
class PropSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  float m_nextIn = 0.0f;
  std::minstd_rand m_random;
};

} // namespace rotgut
