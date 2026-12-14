#pragma once

#include <engine/core/ecs/service.h>
#include "data/Events.h"

namespace rotgut
{

/**
 * The run's music, from the scene's ArenaSpec (Settings::arena): it starts with
 * the run, a surge's warning sounds its sting, and it fades out as the run
 * ends.
 */
class MusicService : public sfs::Service
{
protected:
  void create() override;

private:
  void onHordeSurge(const HordeSurgeEvent& surge);
  void onRunEnded(const RunEndedEvent& ended);
  void onRunStarted(const RunStartedEvent& started);

  bool m_playing = false;
};

} // namespace rotgut
