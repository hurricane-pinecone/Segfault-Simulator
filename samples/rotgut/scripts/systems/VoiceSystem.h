#pragma once

#include <sfs/sfs.h>
#include "components/Voice.h"

#include <random>

namespace rotgut
{

/**
 * Plays each Voice's noises where it stands, every so often, within a
 * budget of noises a second for them all, so a horde murmurs rather than
 * roars.
 *
 * Its own data: the budget and its random draws. Per step: one pass over the
 * voices; nothing allocated.
 */
class VoiceSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  // Noises a second, at most, for every voice together.
  static constexpr float NOISES_PER_SECOND = 1.5f;
  float m_budget = 0.0f;
  std::minstd_rand m_random;
};

} // namespace rotgut
