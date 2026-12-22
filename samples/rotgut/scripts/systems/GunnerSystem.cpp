#include "systems/GunnerSystem.h"

#include <engine/core/assets/scriptableObject.h>
#include <engine/core/components/transformComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/ecs/registry.h>
#include <engine/core/hierarchy/hierarchy.h>
#include <engine/core/logger/logger.h>
#include <engine/core/math/angles.h>
#include <engine/core/math/randomDraws.h>
#include <engine/core/rendering/camera.h>
#include <engine/core/util/random.h>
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
// How high on a zombie a pellet goes, from its shins to the top of its head.
constexpr float PELLET_LOWEST = 0.35f;
constexpr float PELLET_HIGHEST = 1.8f;
// What each hollow point upgrade multiplies the overkill a kill takes to blow
// a body apart by.
constexpr float HOLLOW_POINT_OVERKILL = 0.7f;
// How hard a pellet kicks a body or a limb lying in its way: along the shot,
// and up.
constexpr float KICK_ALONG = 1.5f;
constexpr float KICK_UP = 1.0f;
// Hits a pellet looks at beyond the zombies it pierces: the one it stops in,
// and one more for a body or limb on the line.
constexpr std::size_t HITS_PAST_PIERCED = 2;

// A zombie the gun might aim at.
struct Candidate
{
  float distance;
  sfs::Entity zombie;
  glm::vec3 at;
};

// The few nearest candidates seen so far, nearest first.
struct NearestFew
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

glm::vec2 rotated(const glm::vec2& v, float radians)
{
  return glm::vec2(sfs::math::yawRotation(radians) * glm::vec3(v, 0.0f));
}

Boosts boostsOf(sfs::Registry& registry)
{
  return partyBoosts(registry.requireSceneData<const Party>(),
                     registry.requireSceneData<const Progress>());
}

// Whether the body holding the gun has turned to its aim: the gun's in their
// hands, so it fires once they face the target, not while it points
// elsewhere. Without a body to turn, it always faces.
bool facesAim(const Mover* mover, const glm::vec2& aim)
{
  const auto* turned =
      mover ? mover->facing.getComponent<const sfs::TransformComponent>()
            : nullptr;

  if (!turned)
    return true;

  const glm::vec2 heading(turned->rotation * glm::vec3(1.0f, 0.0f, 0.0f));
  return glm::length(heading) > 1e-3f &&
         glm::dot(glm::normalize(heading), aim) >= ON_TARGET;
}

} // namespace

// One shot's numbers, worked out once and the same for each of its pellets.
struct GunnerSystem::Shot
{
  glm::vec3 muzzle{0.0f};
  glm::vec3 target{0.0f};
  glm::vec2 aim{1.0f, 0.0f};
  float spread = 0.0f; // radians either side of the aim
  float range = 0.0f;
  float damage = 0.0f;
  float critChance = 0.0f;
  float critDamage = 1.0f;
  int pierce = 0;
  float pierceDamage = 1.0f;
  float burn = 0.0f;
  float push = 1.0f;
  float overkill = 1.0f;
  bool dismembers = false;
  bool blasts = false;
  std::size_t hits = 0; // of m_hits a pellet's ray fills
};

void GunnerSystem::create()
{
  m_random = sfs::random::Stream::named("shots");
  registerComponent<Gunner>();
  registerComponent<Survivor>();
  registerComponent<sfs::TransformComponent>();
  events().on<UpgradeChosenEvent>(this, &GunnerSystem::onUpgradeChosen);
}

void GunnerSystem::update(double deltaTime)
{
  const float dt = static_cast<float>(deltaTime);
  const RunState& run = registry->requireSceneData<const RunState>();
  const bool choosing = run.phase == RunPhase::Choosing;
  const Boosts boosts = boostsOf(*registry);

  for (auto [entity, gunner, survivor, transform] :
       getEntities<Gunner, const Survivor, const sfs::TransformComponent>())
  {
    Mover* mover = entity.getComponent<Mover>();

    // Down or knocked flat, they can't shoot.
    if (!survivor.alive || survivor.bleeding > 0.0f ||
        entity.hasComponent<KnockedDown>())
    {
      if (mover)
        mover->look = glm::vec2(0.0f);

      continue;
    }

    if (!gunner.armed)
      arm(entity, gunner, survivor, boosts);

    const WeaponSpec& weapon = gunner.weapon.getOrDefault();
    gunner.cooldown = std::max(gunner.cooldown - dt, 0.0f);
    advanceReload(gunner, weapon, boosts, dt);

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

    if (mover)
      mover->look = target ? glm::vec2(gunner.aim) : glm::vec2(0.0f);

    const bool ready =
        gunner.cooldown <= 0.0f && gunner.reloading <= 0.0f && gunner.ammo > 0;

    if (target && ready && !choosing && facesAim(mover, gunner.aim))
      fire(entity, gunner, boosts, gun, *target);
  }
}

void GunnerSystem::advanceReload(Gunner& gunner,
                                 const WeaponSpec& weapon,
                                 const Boosts& boosts,
                                 float dt)
{
  if (gunner.reloading <= 0.0f)
    return;

  gunner.reloading -= dt;

  if (gunner.reloading > 0.0f)
    return;

  gunner.reloading = 0.0f;
  gunner.ammo = magazineSize(gunner, weapon, boosts);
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

  const int hollowPoints = countOf(gunner.upgrades, Upgrade::HollowPoints);
  Shot shot;
  shot.aim = glm::vec2(gunner.aim);
  shot.muzzle = from + glm::vec3(shot.aim * MUZZLE_REACH, 0.0f);
  shot.target = target;
  shot.spread = glm::radians(shotSpread(gunner, weapon));
  shot.range = shotRange(gunner, weapon);
  shot.damage = shotDamage(gunner, weapon, boosts);
  shot.critChance = critChance(gunner, weapon);
  shot.critDamage = weapon.critDamage;
  shot.pierce = shotPierce(gunner, weapon);
  shot.pierceDamage = weapon.pierceDamage;
  shot.burn = firesFire(gunner) ? BURN_SECONDS : 0.0f;
  shot.push = shotPush(gunner);
  shot.overkill =
      std::pow(HOLLOW_POINT_OVERKILL, static_cast<float>(hollowPoints));
  shot.dismembers = weapon.dismembers;
  shot.blasts = firesBlast(gunner);
  shot.hits = std::min(
      static_cast<std::size_t>(shot.pierce) + HITS_PAST_PIERCED, m_hits.size());
  const int pellets = shotPellets(gunner, weapon);

  for (int pellet = 0; pellet < pellets; ++pellet)
    firePellet(holder, shot);

  send(GunFiredEvent{holder, gunner.weapon, pellets});
}

void GunnerSystem::firePellet(const sfs::Entity& holder, const Shot& shot)
{
  // Each pellet strays within the spread, at a height on the zombie of its
  // own.
  const float height =
      sfs::math::randomRange(m_random, PELLET_LOWEST, PELLET_HIGHEST);
  const float across = std::max(
      glm::distance(glm::vec2(shot.target), glm::vec2(shot.muzzle)), 0.5f);
  const glm::vec2 strayed = rotated(
      shot.aim, sfs::math::randomRange(m_random, -shot.spread, shot.spread));
  const glm::vec3 direction = glm::normalize(
      glm::vec3(strayed, (shot.target.z + height - shot.muzzle.z) / across));
  const std::size_t count =
      physics().raycastAll(sfs::Ray{shot.muzzle, direction},
                           std::span(m_hits.data(), shot.hits),
                           shot.range);

  // Through as many zombies as it pierces, weaker after each; anything else
  // stops it. A critical hit does more, through everything it goes through.
  const bool crit = sfs::math::random01(m_random) < shot.critChance;
  const float full = shot.damage * (crit ? shot.critDamage : 1.0f);
  float damage = full;
  int pierced = 0;
  sfs::Entity last;
  glm::vec3 end = shot.muzzle + direction * shot.range;
  bool stopped = false;

  for (std::size_t i = 0; i < count && !stopped; ++i)
  {
    const sfs::RaycastHit3D& hit = m_hits[i];
    const sfs::Entity struck = registry->getEntity(hit.entity);

    // Lying about, it's kicked; a body lying dead lets the shot on.
    const bool corpse = sfs::hierarchy::findAncestor<Dead>(struck).isValid();

    if (corpse || struck.hasComponent<Remains>())
      physics().addImpulse(
          struck, direction * KICK_ALONG + glm::vec3(0.0f, 0.0f, KICK_UP));

    if (corpse)
      continue;

    // A zombie, or one of a fallen one's limbs; anything else stops it, and
    // if it blows up it's told.
    const sfs::Entity zombie = sfs::hierarchy::findAncestor<Zombie>(struck);

    if (!zombie.isValid())
    {
      const sfs::Entity bomb = sfs::hierarchy::findAncestor<Explosive>(struck);

      if (bomb.isValid())
        send(ExplosiveHitEvent{bomb, damage, hit.point});

      end = hit.point;
      stopped = true;
      continue;
    }

    // A fallen one's other limbs on the same line are the same zombie.
    if (zombie == last)
      continue;

    last = zombie;
    send(ZombieShotEvent{.zombie = zombie,
                         .point = hit.point,
                         .direction = direction,
                         .damage = damage,
                         .crit = crit,
                         .dismembers = shot.dismembers,
                         .burn = shot.burn,
                         .burnDamage = BURN_DAMAGE,
                         .push = shot.push,
                         .part = partOf(struck),
                         .overkill = shot.overkill});

    if (pierced++ >= shot.pierce)
    {
      end = hit.point;
      stopped = true;
    }

    damage *= shot.pierceDamage;
  }

  send(PelletFiredEvent{holder, shot.muzzle, end});

  if (shot.blasts && stopped)
    send(ExplosionEvent{.position = end,
                        .radius = BLAST_RADIUS,
                        .damage = full * BLAST_SHARE,
                        .fiery = true,
                        .ignites = false});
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
  NearestFew nearest;
  NearestFew specials;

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

  const auto firstSeen =
      [&](const NearestFew& among) -> std::optional<glm::vec3>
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
