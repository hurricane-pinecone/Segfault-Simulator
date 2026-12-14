#pragma once

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/system.h>
#include "components/Knockback.h"
#include "components/Zombie.h"

#include <vector>

namespace rotgut
{

/**
 * Makes the shoves bodies took (Shove) count: a light one staggers a body
 * back, its own legs not carrying it until it's over; a heavy one knocks a
 * zombie flat, its ragdoll thrown limp (KnockedDown). Once it has lain a
 * moment and come to rest, it's set on its feet where its body lies, facing
 * along it, and plays its get-up clip from its back or its front as it fell,
 * the animator blending from where its limbs lay; then it hunts again. One
 * missing a leg drags itself on instead.
 *
 * Its own data: a reused list of the bodies done with each update. Per step:
 * a pass over the shoved, the staggering and the fallen.
 */
class KnockdownSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  // How long a fallen zombie's get-up clip takes (0 without one).
  float gettingUp(const sfs::Entity& entity, const KnockedDown& fallen) const;
  // Knocks `zombie` flat, its ragdoll thrown by `shove`.
  void knockDown(const sfs::Entity& zombie, const Shove& shove);
  // Sets a fallen zombie back on its feet where its body lies; false if it's
  // up already (one missing a leg crawls on).
  static bool
  standUp(const sfs::Entity& entity, const Zombie& zombie, KnockedDown& fallen);

  std::vector<sfs::Entity> m_done;
};

} // namespace rotgut
