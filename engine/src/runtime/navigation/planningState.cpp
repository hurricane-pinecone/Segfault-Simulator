#include "engine/runtime/navigation/planningState.h"

#include "engine/runtime/navigation/collisionSpace.h"

#include <cstdint>
#include <memory>
#include <mutex>

namespace sfs::nav
{

PlanningState::PlanningState() : PlanningState(Settings{}) {}

PlanningState::PlanningState(const Settings& settings)
    : m_fields(std::make_shared<CollisionSpace::Fields>()), m_settings(settings)
{
}

void PlanningState::forget(uint64_t step)
{
  const std::lock_guard lock(m_partsMutex);

  for (const auto& [type, held] : m_parts)
    held->forget(step, m_settings.keptSteps);
}

void PlanningState::Part::forget(uint64_t, uint64_t) {}

} // namespace sfs::nav
