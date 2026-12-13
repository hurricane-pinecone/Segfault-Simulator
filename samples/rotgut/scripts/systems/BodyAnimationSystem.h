#pragma once

#include <sfs/sfs.h>
#include "components/BodyAnimation.h"

#include <string>

namespace rotgut
{

/**
 * What every body's model plays: from its BodyAnimation, the clip that
 * fits what the body is doing (dying, getting up after a fall, swinging,
 * crawling, walking at the pace its rigid body goes, or standing), the one
 * place clips are picked.
 *
 * Its own data: none. Per step: one pass over the bodies.
 */
class BodyAnimationSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  // Finds a body's animator below it (once its model has loaded); false
  // while it's not there yet.
  static bool findRig(const sfs::Entity& entity, BodyAnimation& animation);
  // Plays `clip` on `animator` from its start if it isn't playing already.
  static void
  play(sfs::AnimatorComponent& animator, const std::string& clip, bool loop);
};

} // namespace rotgut
