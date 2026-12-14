#pragma once

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/entityView.h>
#include <engine/core/ecs/system.h>
#include <engine/core/util/random.h>
#include "data/Events.h"

#include <array>
#include <vector>

namespace rotgut
{

/**
 * Fire on zombies (Burning): a burning round sets what it hits alight
 * (ZombieShotEvent's burn), which burns it a while (ZombieShotEvent, fire's
 * own, a few times a second; each burning round that hits it while it burns
 * adds a fire, up to five, each as hot), throws flames up it
 * (Settings::effects) and embers off it, and now and then catches the zombies
 * pressed against it. The dead burn out.
 *
 * Its own data: the step's zombies catching fire and the bodies near one
 * burning (buffers reused), and its random draws. Per step: one pass over the
 * burning, and for each that flares an overlap of the bodies pressed against
 * it; nothing allocated once the buffers have grown.
 */
class BurningSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  // A zombie catching fire from another.
  struct Catch
  {
    sfs::Entity zombie;
    float seconds = 0.0f;
    float damage = 0.0f;
  };

  // Sets `zombie` alight for `seconds` at `damage` a second; one already
  // burning gains a fire, and burns longer and hotter if it burnt less.
  void ignite(const sfs::Entity& zombie, float seconds, float damage);
  void onZombieShot(const ZombieShotEvent& shot);

  std::vector<Catch> m_caught;
  std::array<sfs::EntityView, 32> m_near{};
  sfs::random::Stream m_random;
};

} // namespace rotgut
