#include "systems/MuzzleSystem.h"

#include <engine/core/components/pointLightComponent.h>
#include <engine/core/components/transformComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/hierarchy/hierarchy.h>
#include <engine/runtime/facilities/audio.h>
#include "components/Companion.h"
#include "components/Muzzle.h"
#include "data/Events.h"
#include "data/WeaponSpec.h"

#include <algorithm>

namespace rotgut
{

void MuzzleSystem::create()
{
  registerComponent<Muzzle>();
  registerComponent<sfs::PointLightComponent>();
  events().on<GunFiredEvent>(this, &MuzzleSystem::onGunFired);
}

void MuzzleSystem::update(double deltaTime)
{
  const float dt = static_cast<float>(deltaTime);

  for (auto [muzzle, light] :
       getEntities<Muzzle, sfs::PointLightComponent>().components())
  {
    muzzle.flash = std::max(muzzle.flash - dt * muzzle.fade, 0.0f);
    light.intensity = muzzle.flash * muzzle.glow;
  }
}

void MuzzleSystem::onGunFired(const GunFiredEvent& fired)
{
  // The gun's report, and its muzzle's flash.
  const WeaponSpec& weapon = fired.weapon.getOrDefault();

  // A companion's gun is heard from where they stand, and a little softer.
  if (!weapon.sound.empty())
  {
    const auto* transform =
        fired.shooter.getComponent<const sfs::TransformComponent>();

    if (fired.shooter.hasComponent<Companion>() && transform)
      audio().playAt(weapon.sound, transform->position, weapon.volume * 0.7f);
    else
      audio().play(weapon.sound, weapon.volume);
  }

  for (Muzzle& muzzle : sfs::hierarchy::descendants<Muzzle>(fired.shooter))
    muzzle.flash = 1.0f;
}

} // namespace rotgut
