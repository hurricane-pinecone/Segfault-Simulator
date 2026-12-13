#include "services/FeedbackService.h"

#include <engine/core/components/transformComponent.h>
#include <engine/runtime/facilities/audio.h>
#include <engine/runtime/facilities/cameras.h>
#include "components/Companion.h"
#include "data/Events.h"
#include "data/WeaponSpec.h"

namespace rotgut
{

namespace
{
// How the shakes fade: a sharp drop, then a tail.
constexpr float DECAY = 2.0f;
const char* const HURT = "assets/sounds/hurt.wav";
const char* const LEVEL_UP = "assets/sounds/levelUp.wav";
// How much of a gun's kick is felt when a companion fires it.
constexpr float COMPANION_SHARE = 0.3f;
} // namespace

void FeedbackService::create()
{
  events().on<GunFiredEvent>(this, &FeedbackService::onGunFired);
  events().on<HeavyImpactEvent>(this, &FeedbackService::onHeavyImpact);
  events().on<GunReloadingEvent>(this, &FeedbackService::onGunReloading);
  events().on<ExplosionEvent>(this, &FeedbackService::onExplosion);
  events().on<LevelUpEvent>(this, &FeedbackService::onLevelUp);
  events().on<SurvivorDownedEvent>(this, &FeedbackService::onSurvivorDowned);
  events().on<PlayerHurtEvent>(this, &FeedbackService::onPlayerHurt);
  events().on<ZombieKilledEvent>(this, &FeedbackService::onZombieKilled);
}

void FeedbackService::onExplosion(const ExplosionEvent& explosion)
{
  cameras().shake(explosion.fiery ? 1.4f : 0.8f, 0.5f, DECAY);
}

void FeedbackService::onGunFired(const GunFiredEvent& fired)
{
  // A companion's gun is felt less than the player's own.
  const float kick = fired.weapon.getOrDefault().kick;
  cameras().shake(
      fired.shooter.hasComponent<Companion>() ? kick * COMPANION_SHARE : kick,
      0.12f,
      DECAY);
}

void FeedbackService::onGunReloading(const GunReloadingEvent& reloading)
{
  const WeaponSpec& weapon = reloading.weapon.getOrDefault();

  if (weapon.reloadSound.empty())
    return;

  if (!reloading.shooter.hasComponent<Companion>())
  {
    audio().play(weapon.reloadSound, 0.5f);
    return;
  }

  if (const auto* transform =
          reloading.shooter.getComponent<const sfs::TransformComponent>())
    audio().playAt(weapon.reloadSound, transform->position, 0.35f);
}

void FeedbackService::onHeavyImpact(const HeavyImpactEvent& impact)
{
  cameras().shake(0.5f + impact.strength, 0.25f, DECAY);
}

void FeedbackService::onLevelUp(const LevelUpEvent&)
{
  audio().play(LEVEL_UP, 0.6f);
}

void FeedbackService::onPlayerHurt(const PlayerHurtEvent&)
{
  cameras().shake(0.8f, 0.3f, DECAY);
  audio().play(HURT, 0.8f);
}

void FeedbackService::onSurvivorDowned(const SurvivorDownedEvent& downed)
{
  audio().playAt(HURT, downed.position, 0.9f);
}

void FeedbackService::onZombieKilled(const ZombieKilledEvent& killed)
{
  if (killed.exploded)
    cameras().shake(0.6f, 0.35f, DECAY);
}

} // namespace rotgut
