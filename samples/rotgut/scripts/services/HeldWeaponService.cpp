#include "services/HeldWeaponService.h"

#include <engine/core/components/pointLightComponent.h>
#include <engine/core/components/transformComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/hierarchy/hierarchy.h>
#include <engine/core/logger/logger.h>
#include <engine/runtime/facilities/prefabs.h>
#include "components/Companion.h"
#include "components/Gunner.h"
#include "data/Events.h"
#include "data/WeaponSpec.h"

#include <vector>

namespace rotgut
{

void HeldWeaponService::create()
{
  events().on<WeaponEquippedEvent>(this, &HeldWeaponService::onWeaponEquipped);
}

void HeldWeaponService::onWeaponEquipped(const WeaponEquippedEvent& equipped)
{
  const Gunner* gunner = equipped.holder.getComponent<const Gunner>();
  const sfs::Entity hand = gunner ? gunner->hand : sfs::Entity();

  if (!hand.isValid())
  {
    LOG_WARN("Rotgut: a gunner has no hand set to hold a gun");
    return;
  }

  // What it held before goes.
  m_held.clear();

  for (const sfs::Entity child : sfs::hierarchy::childrenOf(hand))
    m_held.push_back(child);

  for (const sfs::Entity& gun : m_held)
    prefabs().despawn(gun);

  const WeaponSpec& weapon = equipped.weapon.getOrDefault();

  if (weapon.model.empty())
    return;

  const sfs::Entity gun =
      prefabs().spawn(weapon.model, sfs::TransformComponent{}, hand);

  // Only the player's muzzle flash throws shadows: a companion's lights the
  // street without (each flash's shadows draw everything near it again).
  if (!gun.isValid() || !equipped.holder.hasComponent<Companion>())
    return;

  for (sfs::PointLightComponent& light :
       sfs::hierarchy::descendants<sfs::PointLightComponent>(gun))
    light.castsShadow = false;
}

} // namespace rotgut
