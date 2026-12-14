#include "systems/AlarmSystem.h"

#include <engine/core/components/pointLightComponent.h>
#include <engine/core/components/transformComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/math/randomDraws.h>
#include <engine/core/util/random.h>
#include <engine/runtime/facilities/audio.h>
#include "components/Explosive.h"
#include "components/Tracker.h"
#include "data/Events.h"

#include <cmath>
#include <cstdint>

namespace rotgut
{

namespace
{
const char* const WAIL = "assets/sounds/alarm.wav";
// Seconds between wails (the sound's length), and a flash's half.
constexpr float WAIL_EVERY = 1.0f;
constexpr float FLASH = 0.25f;
// How bright the lights flash.
constexpr float LIT = 6.0f;
// Seconds between alarms going off by themselves.
constexpr float SOONEST = 70.0f;
constexpr float LATEST = 110.0f;
} // namespace

void AlarmSystem::create()
{
  m_random = sfs::random::Stream::named("alarms");
  m_nextIn = sfs::math::randomRange(m_random, SOONEST, LATEST);
  registerComponent<CarAlarm>();
  registerComponent<sfs::TransformComponent>();
  events().on<ExplosiveHitEvent>(this, &AlarmSystem::onExplosiveHit);
}

void AlarmSystem::update(double deltaTime)
{
  const float dt = static_cast<float>(deltaTime);
  auto cars = getEntities<CarAlarm, const sfs::TransformComponent>();

  // Now and then one goes off by itself: a car still whole, picked at
  // random.
  m_nextIn -= dt;

  if (m_nextIn <= 0.0f && !cars.empty())
  {
    m_nextIn = sfs::math::randomRange(m_random, SOONEST, LATEST);
    const auto pick =
        static_cast<uint32_t>(sfs::math::randomIndex(m_random, cars.size()));
    uint32_t i = 0;

    for (auto [car, alarm, transform] : cars)
      if (i++ == pick && car.hasComponent<Explosive>())
        sound(car, alarm);
  }

  for (auto [car, alarm, transform] : cars)
  {
    if (alarm.left <= 0.0f)
      continue;

    // Blown up, it's silent.
    alarm.left = car.hasComponent<Explosive>() ? alarm.left - dt : 0.0f;
    alarm.wail -= dt;

    if (alarm.left > 0.0f && alarm.wail <= 0.0f)
    {
      alarm.wail += WAIL_EVERY;
      audio().playAt(WAIL, transform.position, 0.8f);
    }

    const bool on =
        alarm.left > 0.0f && std::fmod(alarm.left, 2.0f * FLASH) < FLASH;

    for (const sfs::Entity& light : alarm.lights)
      if (auto* lamp = light.isValid()
                           ? light.getComponent<sfs::PointLightComponent>()
                           : nullptr)
        lamp->intensity = on ? LIT : 0.0f;

    if (alarm.left <= 0.0f)
      car.removeComponent<Prey>();
  }
}

void AlarmSystem::onExplosiveHit(const ExplosiveHitEvent& hit)
{
  if (!hit.target.isValid() || !hit.target.hasComponent<Explosive>())
    return;

  if (CarAlarm* alarm = hit.target.getComponent<CarAlarm>())
    sound(hit.target, *alarm);
}

void AlarmSystem::sound(const sfs::Entity& car, CarAlarm& alarm)
{
  alarm.left = alarm.duration;

  if (!car.hasComponent<Prey>())
    car.addComponent<Prey>();
}

} // namespace rotgut
