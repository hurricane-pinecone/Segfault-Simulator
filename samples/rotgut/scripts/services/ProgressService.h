#pragma once

#include <engine/core/ecs/service.h>
#include "data/Events.h"
#include "data/Progress.h"

namespace rotgut
{

/**
 * Keeps what lasts between runs: banks a run's coins as it ends, sells the
 * lasting upgrades, and keeps both in the "progress" save. Owns the scene's
 * Progress.
 */
class ProgressService : public sfs::Service
{
protected:
  void create() override;

private:
  void onMetaUpgradeBought(const MetaUpgradeBoughtEvent& bought);
  void onRunEnded(const RunEndedEvent& ended);
  // Writes the save, and logs it if it can't.
  void store(const Progress& progress);
};

} // namespace rotgut
