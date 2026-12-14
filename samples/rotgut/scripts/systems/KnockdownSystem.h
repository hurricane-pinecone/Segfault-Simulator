#pragma once

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/system.h>
#include <engine/core/events/eventConsumer.h>
#include <engine/runtime/animation/animationMarkerEvent.h>
#include "components/Knockback.h"
#include "components/Zombie.h"

#include <vector>

namespace rotgut
{

/**
 * Makes the shoves bodies took (Shove) count: a light one staggers a body
 * back, its own legs not carrying it until it's over; a heavy one knocks a
 * zombie or a survivor flat, its ragdoll thrown limp through the air
 * (KnockedDown), its character controller off until it's up. Once it has lain a
 * moment and come to rest, it's set on its feet where its body lies, facing
 * along it, and plays its get-up clip from its back or its front as it fell,
 * the animator blending from where its limbs lay; it's up as the clip says
 * (its "up" marker), then it hunts again. One missing a leg drags itself on
 * instead.
 *
 * Its own data: a reused list of the bodies done with each update, and its
 * marker consumer. Per step: a pass over the shoved, the staggering and the
 * fallen, and one over the step's markers.
 */
class KnockdownSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  // Knocks `body` flat, its ragdoll thrown by `shove`.
  void knockDown(const sfs::Entity& body, const Shove& shove);
  // Sets a fallen body back on its feet where it lies; false if it's up
  // already (a zombie missing a leg crawls on).
  static bool standUp(const sfs::Entity& entity, KnockedDown& fallen);

  std::vector<sfs::Entity> m_done;
  sfs::EventConsumer<sfs::AnimationMarkerEvent> m_markers;
};

} // namespace rotgut
