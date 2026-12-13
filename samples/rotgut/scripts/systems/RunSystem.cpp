#include "systems/RunSystem.h"

#include <engine/core/logger/logger.h>
#include <engine/runtime/facilities/time.h>
#include "data/Events.h"
#include "data/RunState.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace rotgut
{

namespace
{
// The longest a heavy hit catches the game, real seconds.
constexpr double LONGEST_CATCH = 0.09;
} // namespace

void RunSystem::create()
{
  registry->addSceneData<RunState>();
  events().on<HeavyImpactEvent>(this, &RunSystem::onHeavyImpact);
  events().on<LevelUpEvent>(this, &RunSystem::onLevelUp);
  events().on<PicksDoneEvent>(this, &RunSystem::onPicksDone);
  events().on<PlayerDiedEvent>(this, &RunSystem::onPlayerDied);
  events().on<ZombieKilledEvent>(this, &RunSystem::onZombieKilled);
}

void RunSystem::update(double deltaTime)
{
  RunState* run = registry->sceneData<RunState>();

  if (!run)
    return;

  if (run->phase == RunPhase::Playing)
    run->time += static_cast<float>(deltaTime);

  // A catch over: the game runs on.
  if (run->caughtUntil > 0.0 && time().realTime() >= run->caughtUntil)
  {
    run->caughtUntil = 0.0;
    applyTimeScale(*run);
  }
}

void RunSystem::applyTimeScale(const RunState& run)
{
  const bool choosing = run.phase == RunPhase::Choosing;
  registry->setTimeScale(choosing || run.caughtUntil > 0.0 ? 0.0 : 1.0);
  registry->setPaused(choosing);
}

void RunSystem::onHeavyImpact(const HeavyImpactEvent& impact)
{
  RunState* run = registry->sceneData<RunState>();

  if (!run || run->phase != RunPhase::Playing)
    return;

  const double until =
      time().realTime() +
      LONGEST_CATCH *
          std::clamp(static_cast<double>(impact.strength), 0.0, 1.0);
  run->caughtUntil = std::max(run->caughtUntil, until);
  applyTimeScale(*run);
}

void RunSystem::onLevelUp(const LevelUpEvent& levelled)
{
  RunState* run = registry->sceneData<RunState>();

  if (!run || run->phase == RunPhase::Over)
    return;

  LOG_INFO("Rotgut: level " + std::to_string(levelled.level));

  if (run->phase == RunPhase::Choosing)
    return;

  // The game stands still while they pick.
  run->resume = run->phase;
  run->phase = RunPhase::Choosing;
  run->caughtUntil = 0.0;
  applyTimeScale(*run);
}

void RunSystem::onPicksDone(const PicksDoneEvent&)
{
  RunState* run = registry->sceneData<RunState>();

  if (!run || run->phase != RunPhase::Choosing)
    return;

  run->phase = run->resume;
  applyTimeScale(*run);
}

void RunSystem::onPlayerDied(const PlayerDiedEvent&)
{
  RunState* run = registry->sceneData<RunState>();

  if (!run || run->phase == RunPhase::Over)
    return;

  run->phase = RunPhase::Over;
  run->caughtUntil = 0.0;
  applyTimeScale(*run);
  LOG_INFO("Rotgut: the run ended after " +
           std::to_string(static_cast<int>(run->time)) + " s, " +
           std::to_string(run->kills) + " kills, " +
           std::to_string(run->coins) + " coins");
  send(RunEndedEvent{run->time, run->kills, run->coins});
}

void RunSystem::onZombieKilled(const ZombieKilledEvent& killed)
{
  RunState* run = registry->sceneData<RunState>();

  if (!run)
    return;

  const Combo* combo = registry->sceneData<const Combo>();
  ++run->kills;
  run->coins += static_cast<int>(
      std::round(killed.coins * (combo ? combo->multiplier : 1.0f)));
}

} // namespace rotgut
