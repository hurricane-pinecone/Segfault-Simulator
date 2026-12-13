#pragma once

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/system.h>
#include <engine/runtime/rendering/modules/particleModule.h>
#include "data/Events.h"

#include <random>
#include <vector>

namespace rotgut
{

/**
 * Fire on zombies (Burning): a burning round sets what it hits alight
 * (ZombieShotEvent's burn), which burns it a while (ZombieShotEvent, fire's
 * own, a few times a second; each burning round that hits it while it burns
 * adds a fire, up to five, each as hot), throws flames up it ("rotgut.fire")
 * and embers off it, and now and then catches the zombies pressed against it.
 * The dead burn out.
 *
 * Its own data: the step's zombies catching fire, a buffer reused, its random
 * draws and whether its flames are registered. Per step: one pass over the
 * burning, and over the zombies for each that flares; nothing allocated once
 * the buffer's grown.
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
  // The particle module, with the flames registered.
  sfs::ParticleModule* particles();

  std::vector<Catch> m_caught;
  std::minstd_rand m_random;
  bool m_registered = false;
};

} // namespace rotgut
