#include "systems/MuzzleSystem.h"

#include "components/Companion.h"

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

  for (auto [entity, muzzle, light] :
       getEntities<Muzzle, sfs::PointLightComponent>())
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

  for (const sfs::Entity node : sfs::hierarchy::descendants(fired.shooter))
  {
    Muzzle* muzzle = node.getComponent<Muzzle>();

    if (!muzzle)
      continue;

    muzzle->flash = 1.0f;
  }
}

} // namespace rotgut
