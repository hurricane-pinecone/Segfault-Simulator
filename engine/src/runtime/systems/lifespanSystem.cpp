#include "engine/runtime/systems/lifespanSystem.h"

#include "engine/core/components/lifespanComponent.h"
#include "engine/runtime/facilities/time.h"
#include "engine/runtime/sceneManager/scene.h"

namespace sfs
{

LifespanSystem::LifespanSystem(Scene& scene) : m_scene(scene) {}

void LifespanSystem::create()
{
  registerComponent<LifespanComponent>();
  // Once a frame, on game time.
  setTimeStep(TimeStep::Frame);
}

void LifespanSystem::update(double deltaTime)
{
  // A paused game's lifespans wait, as its animations do.
  if (time().paused())
    return;

  const auto dt = static_cast<float>(deltaTime);

  for (auto [entity, lifespan] : getEntities<LifespanComponent>())
  {
    if (lifespan.seconds <= 0.0f)
      continue; // going at the next flush

    lifespan.seconds -= dt;

    if (lifespan.seconds <= 0.0f)
      m_scene.destroyBranch(entity);
  }
}

} // namespace sfs
