#include "objects/AutoPick.h"

#include <engine/core/events/events.h>
#include <engine/runtime/sceneManager/scene.h>
#include "data/Events.h"
#include "data/Picks.h"
#include "data/RunState.h"
#include "data/Upgrades.h"

#include <algorithm>

namespace rotgut
{

void AutoPick::onUpdate(double deltaTime)
{
  const RunState* run = scene().sceneData<const RunState>();
  const Picks* picks = scene().sceneData<const Picks>();
  const bool choosing =
      run && picks && run->phase == RunPhase::Choosing && picks->due > 0;

  if (delay <= 0.0f || !choosing)
  {
    m_waited = 0.0f;
    return;
  }

  m_waited += static_cast<float>(deltaTime);

  if (m_waited < delay)
    return;

  m_waited = 0.0f;
  const auto isRecruit = [](const Offer& offer)
  { return offer.upgrade == Upgrade::Recruit; };
  const auto joining =
      std::find_if(picks->choices.begin(), picks->choices.end(), isRecruit);
  const bool takeRecruit = recruit && joining != picks->choices.end();
  scene().events().send(
      UpgradeChosenEvent{takeRecruit ? *joining : picks->choices[0]});
}

} // namespace rotgut
