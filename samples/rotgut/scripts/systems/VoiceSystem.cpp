#include "systems/VoiceSystem.h"

#include <engine/core/components/transformComponent.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/math/randomDraws.h>
#include <engine/core/util/random.h>
#include <engine/runtime/facilities/audio.h>
#include "components/Voice.h"

#include <algorithm>

namespace rotgut
{

void VoiceSystem::create()
{
  m_random = sfs::random::Stream::named("voices");
  registerComponent<Voice>();
  registerComponent<sfs::TransformComponent>();
}

void VoiceSystem::update(double deltaTime)
{
  const float dt = static_cast<float>(deltaTime);
  m_budget = std::min(m_budget + dt * NOISES_PER_SECOND, 2.0f);

  for (auto [voice, transform] :
       getEntities<Voice, const sfs::TransformComponent>().components())
  {
    voice.nextIn -= dt;

    if (voice.nextIn > 0.0f || voice.sounds.empty())
      continue;

    voice.nextIn = sfs::math::randomRange(
        m_random, voice.minGap, std::max(voice.minGap, voice.maxGap));

    // Over the budget it keeps quiet this time.
    if (m_budget < 1.0f)
      continue;

    m_budget -= 1.0f;
    audio().playAt(
        voice.sounds[sfs::math::randomIndex(m_random, voice.sounds.size())],
        transform.position,
        voice.volume,
        voice.nearDistance,
        voice.farDistance);
  }
}

} // namespace rotgut
