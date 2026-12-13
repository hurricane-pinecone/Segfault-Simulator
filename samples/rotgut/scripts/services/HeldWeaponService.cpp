#include "services/HeldWeaponService.h"

#include "components/Companion.h"

#include <vector>

namespace rotgut
{

namespace
{
// The node of the player's model a gun is held by.
constexpr const char* HAND = "Hand";
} // namespace

void HeldWeaponService::create()
{
  events().on<WeaponEquippedEvent>(this, &HeldWeaponService::onWeaponEquipped);
}

void HeldWeaponService::onWeaponEquipped(const WeaponEquippedEvent& equipped)
{
  sfs::Entity hand;

  for (const sfs::Entity node : sfs::hierarchy::descendants(equipped.holder))
    if (const auto* name = node.getComponent<const sfs::NameComponent>();
        name && name->name == HAND)
    {
      hand = node;
      break;
    }

  if (!hand.isValid())
  {
    LOG_WARN("Rotgut: a gunner's model has no \"Hand\" to hold a gun");
    return;
  }

  // What it held before goes.
  std::vector<sfs::Entity> held;

  for (const sfs::Entity child : sfs::hierarchy::childrenOf(hand))
    held.push_back(child);

  for (const sfs::Entity& gun : held)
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

  for (const sfs::Entity node : sfs::hierarchy::descendants(gun))
    if (auto* light = node.getComponent<sfs::PointLightComponent>())
      light->castsShadow = false;
}

} // namespace rotgut
