#pragma once

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/system.h>

namespace rotgut
{

/**
 * What every body's model plays: tells its animator's controller what the
 * body is doing (dead, getting up after a fall, swinging, crawling, moving
 * and how fast), the one place a body's animation is driven. The controller
 * (makeProject.py's body_controller()) picks the clips.
 *
 * Its own data: none. Per step: one pass over the bodies.
 */
class BodyAnimationSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;
};

} // namespace rotgut
