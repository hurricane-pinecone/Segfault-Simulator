#include "services/MusicService.h"

#include <engine/runtime/facilities/assets.h>
#include <engine/runtime/facilities/audio.h>
#include "data/ArenaSpec.h"
#include "data/Events.h"
#include "data/Settings.h"

namespace rotgut
{

void MusicService::create()
{
  events().on<RunEndedEvent>(this, &MusicService::onRunEnded);
  events().on<HordeSurgeEvent>(this, &MusicService::onHordeSurge);
  events().on<RunStartedEvent>(this, &MusicService::onRunStarted);
}

void MusicService::onHordeSurge(const HordeSurgeEvent&)
{
  const Settings* settings = sceneData<const Settings>();
  const ArenaSpec* arena = settings ? settings->arena.get() : nullptr;

  if (arena && !arena->surgeSound.empty())
    audio().play(arena->surgeSound, 0.8f);
}

void MusicService::onRunEnded(const RunEndedEvent&)
{
  if (!m_playing)
    return;

  m_playing = false;
  audio().stopMusic(4.0f);
}

void MusicService::onRunStarted(const RunStartedEvent&)
{
  const Settings* settings = sceneData<const Settings>();
  const ArenaSpec* arena = settings ? settings->arena.get() : nullptr;

  if (m_playing || !arena || arena->music.empty())
    return;

  m_playing = true;
  audio().playMusic(arena->music, 3.0f);
}

} // namespace rotgut
