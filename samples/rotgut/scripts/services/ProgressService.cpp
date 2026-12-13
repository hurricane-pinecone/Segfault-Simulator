#include "services/ProgressService.h"

#include <algorithm>
#include <cmath>

namespace rotgut
{

namespace
{
const char* const SAVE = "progress";
}

void ProgressService::create()
{
  Progress* progress = addSceneData<Progress>();

  // None yet (a first run, or saves off): start from nothing.
  if (progress)
    saves().load(SAVE, *progress);

  events().on<MetaUpgradeBoughtEvent>(
      this, &ProgressService::onMetaUpgradeBought);
  events().on<RunEndedEvent>(this, &ProgressService::onRunEnded);
}

void ProgressService::onMetaUpgradeBought(const MetaUpgradeBoughtEvent& bought)
{
  Progress* progress = sceneData<Progress>();

  if (!progress)
    return;

  int& level = progress->levels[static_cast<std::size_t>(bought.upgrade)];
  const int cost = metaCost(level);

  if (progress->coins < cost)
    return;

  progress->coins -= cost;
  ++level;
  store(*progress);
}

void ProgressService::onRunEnded(const RunEndedEvent& ended)
{
  Progress* progress = sceneData<Progress>();

  if (!progress)
    return;

  const float greed = 1.0f + 0.2f * levelOf(*progress, MetaUpgrade::Greed);
  progress->coins += static_cast<int>(std::round(ended.coins * greed));
  progress->bestTime = std::max(progress->bestTime, ended.seconds);
  progress->totalKills += ended.kills;
  ++progress->runs;
  store(*progress);
}

void ProgressService::store(const Progress& progress)
{
  if (saves().available() && !saves().save(SAVE, progress))
    LOG_WARN("Rotgut: couldn't save the progress");
}

} // namespace rotgut
