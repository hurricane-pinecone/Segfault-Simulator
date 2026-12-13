#include "systems/GunnerSystem.h"

#include <engine/core/assets/scriptableObject.h>
#include <engine/core/components/transformComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/ecs/registry.h>
#include <engine/core/hierarchy/hierarchy.h>
#include <engine/core/logger/logger.h>
#include <engine/core/rendering/camera.h>
#include <engine/runtime/facilities/physics3D.h>
#include <engine/runtime/systems/raycastHit3D.h>
#include "components/BodyPart.h"
#include "components/Dead.h"
#include "components/Explosive.h"
#include "components/Gunner.h"
#include "components/Knockback.h"
#include "components/Mover.h"
#include "components/Remains.h"
#include "components/Survivor.h"
#include "components/Zombie.h"
#include "data/Events.h"
#include "data/Firing.h"
#include "data/Party.h"
#include "data/Progress.h"
#include "data/Random.h"
#include "data/RunState.h"
#include "data/Upgrades.h"
#include "data/WeaponSpec.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/trigonometric.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <span>

namespace rotgut
{

namespace
{
// The gun's height, and how far ahead of their middle a shot starts (clear
// of their own capsule).
constexpr float GUN_HEIGHT = 1.25f;
constexpr float MUZZLE_REACH = 0.7f;
// How near the body must face the aim to fire: cos 20 degrees.
constexpr float ON_TARGET = 0.94f;
// How many of the nearest zombies the gun looks at to find one it can see.
constexpr std::size_t TARGETS_CHECKED = 4;

glm::vec2 rotated(const glm::vec2& v, float radians)
{
  const float c = std::cos(radians), s = std::sin(radians);
  return {v.x * c - v.y * s, v.x * s + v.y * c};
}

Boosts boostsOf(sfs::Registry& registry)
{
  return partyBoosts(
      registry.sceneData<const Party>(), registry.sceneData<const Progress>());
}

} // namespace

void GunnerSystem::create()
{
  m_random = runRandom();
  registerComponent<Gunner>();
  registerComponent<Survivor>();
  registerComponent<sfs::TransformComponent>();
  events().on<UpgradeChosenEvent>(this, &GunnerSystem::onUpgradeChosen);
}

void GunnerSystem::update(double deltaTime)
{
  const float dt = static_cast<float>(deltaTime);
  const RunState* run = registry->sceneData<const RunState>();
  const bool choosing = run && run->phase == RunPhase::Choosing;
  const Boosts boosts = boostsOf(*registry);

  for (auto [entity, gunner, survivor, transform] :
       getEntities<Gunner, const Survivor, const sfs::TransformComponent>())
  {
    Mover* mover = entity.getComponent<Mover>();

    if (!survivor.alive || survivor.bleeding > 0.0f)
    {
      if (mover)
        mover->look = glm::vec2(0.0f);

      continue;
    }

    if (!gunner.armed)
      arm(entity, gunner, survivor, boosts);

    const WeaponSpec& weapon = gunner.weapon.getOrDefault();
    gunner.cooldown = std::max(gunner.cooldown - dt, 0.0f);

    if (gunner.reloading > 0.0f)
    {
      gunner.reloading -= dt;

      if (gunner.reloading <= 0.0f)
      {
        gunner.reloading = 0.0f;
        gunner.ammo = magazineSize(gunner, weapon, boosts);
      }
    }

    // The gun finds its own target, the zombie in range it can see that it
    // picks, and they turn to face it; with none, they face where they go.
    const glm::vec3 gun =
        transform.position + glm::vec3(0.0f, 0.0f, GUN_HEIGHT);
    const std::optional<glm::vec3> target =
        pickTarget(gun,
                   shotRange(gunner, weapon),
                   weapon.targeting == Targeting::Specials);

    if (target)
      gunner.aim =
          glm::vec3(glm::normalize(glm::vec2(*target) - glm::vec2(gun)), 0.0f);

    // The gun's in the body's hands: it fires once they've turned to the
    // target, not while it still points elsewhere.
    bool facing = true;

    if (mover)
    {
      mover->look = target ? glm::vec2(gunner.aim) : glm::vec2(0.0f);

      if (const auto* turned =
              mover->facing.getComponent<const sfs::TransformComponent>())
      {
        const glm::vec2 heading(turned->rotation * glm::vec3(1.0f, 0.0f, 0.0f));
        facing = glm::length(heading) > 1e-3f &&
                 glm::dot(glm::normalize(heading), glm::vec2(gunner.aim)) >=
                     ON_TARGET;
      }
    }

    if (target && facing && !choosing && gunner.cooldown <= 0.0f &&
        gunner.reloading <= 0.0f && gunner.ammo > 0)
      fire(entity, gunner, boosts, gun, *target);
  }
}

void GunnerSystem::arm(const sfs::Entity& holder,
                       Gunner& gunner,
                       const Survivor& survivor,
                       const Boosts& boosts)
{
  gunner.armed = true;
  const sfs::AssetRef<WeaponSpec> weapon =
      gunner.weapon.empty() ? survivor.spec.getOrDefault().weapon
                            : gunner.weapon;

  if (weapon.empty())
  {
    LOG_WARN("Rotgut: a gunner has no gun, nor one in their spec");
    return;
  }

  wield(holder, gunner, weapon, boosts);
}

void GunnerSystem::fire(const sfs::Entity& holder,
                        Gunner& gunner,
                        const Boosts& boosts,
                        const glm::vec3& from,
                        const glm::vec3& target)
{
  const WeaponSpec& weapon = gunner.weapon.getOrDefault();
  gunner.cooldown = shotInterval(gunner, weapon, boosts);

  if (--gunner.ammo <= 0)
    reload(holder, gunner, boosts);

  const glm::vec2 aim(gunner.aim);
  const glm::vec3 muzzle = from + glm::vec3(aim * MUZZLE_REACH, 0.0f);
  const float spread = glm::radians(shotSpread(gunner, weapon));
  std::uniform_real_distribution<float> stray(-spread, spread);
  std::uniform_real_distribution<float> chance(0.0f, 1.0f);
  const int pellets = shotPellets(gunner, weapon);
  const int pierce = shotPierce(gunner, weapon);
  const float range = shotRange(gunner, weapon);
  const float crits = critChance(gunner, weapon);
  const float burn = firesFire(gunner) ? BURN_SECONDS : 0.0f;
  const float push = shotPush(gunner);
  const float overkill = std::pow(
      0.7f,
      static_cast<float>(countOf(gunner.upgrades, Upgrade::HollowPoints)));
  const std::size_t most = std::min<std::size_t>(
      static_cast<std::size_t>(pierce) + 2, m_hits.size());

  for (int pellet = 0; pellet < pellets; ++pellet)
  {
    // Anywhere from its shins to the top of its head.
    const float height =
        std::uniform_real_distribution<float>(0.35f, 1.8f)(m_random);
    const float across =
        std::max(glm::distance(glm::vec2(target), glm::vec2(muzzle)), 0.5f);
    const glm::vec3 direction =
        glm::normalize(glm::vec3(rotated(aim, stray(m_random)),
                                 (target.z + height - muzzle.z) / across));
    const std::size_t count = physics().raycastAll(
        sfs::Ray{muzzle, direction}, std::span(m_hits.data(), most), range);

    // Through as many zombies as it pierces, weaker after each; anything
    // else stops it. A critical hit does more, through everything it goes
    // through.
    const bool crit = chance(m_random) < crits;
    const float full =
        shotDamage(gunner, weapon, boosts) * (crit ? weapon.critDamage : 1.0f);
    float damage = full;
    int pierced = 0;
    sfs::Entity last;
    glm::vec3 end = muzzle + direction * range;

    for (std::size_t i = 0; i < count; ++i)
    {
      const sfs::Entity struck = registry->getEntity(m_hits[i].entity);

      // Lying about, it's kicked; a body lying dead lets the shot on.
      const bool corpse = sfs::hierarchy::findAncestor<Dead>(struck).isValid();

      if (corpse || struck.hasComponent<Remains>())
        physics().addImpulse(
            struck, direction * 1.5f + glm::vec3(0.0f, 0.0f, 1.0f));

      if (corpse)
        continue;

      // A zombie, or one of a fallen one's limbs; anything else stops it,
      // and if it blows up it's told.
      const sfs::Entity zombie = sfs::hierarchy::findAncestor<Zombie>(struck);

      if (!zombie.isValid())
      {
        if (const sfs::Entity bomb =
                sfs::hierarchy::findAncestor<Explosive>(struck);
            bomb.isValid())
          send(ExplosiveHitEvent{bomb, damage, m_hits[i].point});

        end = m_hits[i].point;
        break;
      }

      // (A fallen one's other limbs on the same line.)
      if (zombie == last)
        continue;

      last = zombie;
      send(ZombieShotEvent{zombie,
                           m_hits[i].point,
                           direction,
                           damage,
                           crit,
                           weapon.dismembers,
                           burn,
                           BURN_DAMAGE,
                           false,
                           push,
                           partOf(struck),
                           overkill});

      if (pierced++ >= pierce)
      {
        end = m_hits[i].point;
        break;
      }

      damage *= weapon.pierceDamage;
    }

    send(PelletFiredEvent{holder, muzzle, end});

    if (firesBlast(gunner) && end != muzzle + direction * range)
      send(ExplosionEvent{end, BLAST_RADIUS, full * BLAST_SHARE, true, false});
  }

  send(GunFiredEvent{holder, gunner.weapon, pellets});
}

void GunnerSystem::onUpgradeChosen(const UpgradeChosenEvent& chosen)
{
  const Offer& offer = chosen.offer;
  Gunner* gunner =
      offer.who.isValid() ? offer.who.getComponent<Gunner>() : nullptr;

  if (!gunner)
    return;

  const Boosts boosts = boostsOf(*registry);

  if (offer.upgrade == Upgrade::Weapon)
  {
    wield(offer.who, *gunner, offer.weapon, boosts);
    return;
  }

  if (static_cast<int>(offer.upgrade) >= GUN_UPGRADE_COUNT)
    return;

  gunner->upgrades = withOneMore(gunner->upgrades, offer.upgrade);

  // A bigger magazine comes filled.
  if ((offer.upgrade == Upgrade::ExtendedMags ||
       offer.upgrade == Upgrade::DrumMag) &&
      gunner->reloading <= 0.0f)
    gunner->ammo = magazineSize(*gunner, gunner->weapon.getOrDefault(), boosts);
}

std::optional<glm::vec3> GunnerSystem::pickTarget(const glm::vec3& from,
                                                  float range,
                                                  bool specialsFirst) const
{
  // The few nearest (the specials apart, when they come first), then the
  // nearest of them the gun can see.
  struct Candidate
  {
    float distance;
    sfs::Entity zombie;
    glm::vec3 at;
  };
  struct Nearest
  {
    std::array<Candidate, TARGETS_CHECKED> list{};
    std::size_t count = 0;

    void keep(const Candidate& candidate)
    {
      if (count == list.size() && candidate.distance >= list.back().distance)
        return;

      if (count < list.size())
        ++count;

      std::size_t i = count - 1;

      for (; i > 0 && list[i - 1].distance > candidate.distance; --i)
        list[i] = list[i - 1];

      list[i] = candidate;
    }
  };
  Nearest nearest;
  Nearest specials;

  for (auto [entity, zombie, transform] :
       registry->query<const Zombie, const sfs::TransformComponent>())
  {
    // (One knocked flat is no threat for now.)
    if (zombie.state == ZombieState::Dead || !zombie.ready ||
        entity.hasComponent<KnockedDown>())
      continue;

    const float distance =
        glm::distance(glm::vec2(transform.position), glm::vec2(from));

    if (distance > range || distance < 1e-2f)
      continue;

    const Candidate candidate{distance, entity, transform.position};

    if (specialsFirst && zombie.spec.getOrDefault().special)
      specials.keep(candidate);
    else
      nearest.keep(candidate);
  }

  const auto firstSeen = [&](const Nearest& among) -> std::optional<glm::vec3>
  {
    for (std::size_t i = 0; i < among.count; ++i)
    {
      const Candidate& candidate = among.list[i];
      const glm::vec3 to(glm::vec2(candidate.at) - glm::vec2(from), 0.0f);
      const glm::vec3 direction = to / candidate.distance;
      const std::optional<sfs::RaycastHit3D> hit = physics().raycast(
          sfs::Ray{from + direction * MUZZLE_REACH, direction},
          candidate.distance + 1.0f);

      if (hit && registry->getEntity(hit->entity) == candidate.zombie)
        return candidate.at;
    }

    return std::nullopt;
  };

  if (const std::optional<glm::vec3> special = firstSeen(specials))
    return special;

  return firstSeen(nearest);
}

void GunnerSystem::reload(const sfs::Entity& holder,
                          Gunner& gunner,
                          const Boosts& boosts)
{
  gunner.ammo = 0;
  gunner.reloading =
      reloadDuration(gunner, gunner.weapon.getOrDefault(), boosts);
  send(GunReloadingEvent{holder, gunner.weapon});
}

void GunnerSystem::wield(const sfs::Entity& holder,
                         Gunner& gunner,
                         const sfs::AssetRef<WeaponSpec>& weapon,
                         const Boosts& boosts)
{
  if (weapon.empty())
    return;

  // The upgrades that fit the new gun go over to it; the rest are lost.
  const GunKind kind = weapon.getOrDefault().kind;
  uint64_t kept = 0;

  for (int i = 0; i < GUN_UPGRADE_COUNT; ++i)
  {
    const Upgrade upgrade = static_cast<Upgrade>(i);

    for (int n = countOf(gunner.upgrades, upgrade); n > 0; --n)
      if (fitsGun(upgrade, kind, kept) ||
          (!upgradeInfo(upgrade).once && countOf(kept, upgrade) > 0))
        kept = withOneMore(kept, upgrade);
  }

  gunner.upgrades = kept;
  gunner.weapon = weapon;
  gunner.armed = true;
  gunner.cooldown = 0.0f;
  gunner.reloading = 0.0f;
  gunner.ammo = magazineSize(gunner, weapon.getOrDefault(), boosts);
  send(WeaponEquippedEvent{holder, weapon});
}

} // namespace rotgut
