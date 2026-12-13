#include "systems/ComboSystem.h"

#include <engine/core/events/eventTraits.h>
#include "data/Events.h"
#include "data/RunState.h"

#include <algorithm>

namespace rotgut
{

namespace
{
// Seconds a streak waits for the next kill.
constexpr float WINDOW = 2.5f;
// Kills a step of the multiplier takes, what each step adds, and the most.
constexpr int KILLS_A_STEP = 10;
constexpr float STEP = 0.5f;
constexpr float MOST = 4.0f;
} // namespace

void ComboSystem::create()
{
  registry->addSceneData<Combo>();
  events().on<ZombieKilledEvent>(this, &ComboSystem::onZombieKilled);
}

void ComboSystem::update(double deltaTime)
{
  Combo* combo = registry->sceneData<Combo>();

  if (!combo || combo->count == 0)
    return;

  combo->left -= static_cast<float>(deltaTime);

  if (combo->left > 0.0f)
    return;

  combo->count = 0;
  combo->left = 0.0f;
  combo->multiplier = 1.0f;
}

void ComboSystem::onZombieKilled(const ZombieKilledEvent&)
{
  Combo* combo = registry->sceneData<Combo>();

  if (!combo)
    return;

  ++combo->count;
  combo->left = WINDOW;
  combo->best = std::max(combo->best, combo->count);
  // Whole steps only: the multiplier rises once every KILLS_A_STEP kills.
  const int steps = combo->count / KILLS_A_STEP;
  combo->multiplier = std::min(1.0f + STEP * static_cast<float>(steps), MOST);
}

} // namespace rotgut
