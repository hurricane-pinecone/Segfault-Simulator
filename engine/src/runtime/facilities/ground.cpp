#include "engine/runtime/facilities/ground.h"

#include "absentBackend.h"
#include "engine/core/components/groundComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/ground/groundGrid.h"
#include "engine/core/ground/groundLaws.h"
#include "engine/core/ground/groundMark.h"
#include "engine/runtime/systems/groundSystem.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <atomic>
#include <cstddef>
#include <optional>
#include <span>
#include <utility>

namespace sfs::facility
{

namespace
{
std::atomic<bool> s_warned{false};
// The most marks waiting to be drawn: only a scene that draws no ground ever
// has so many.
constexpr std::size_t MOST_WAITING = 4096;
} // namespace

std::optional<GroundState> Ground::at(glm::vec2 point) const
{
  GroundSystem* ground = backend();

  if (!ground)
    return std::nullopt;

  const std::optional<GroundSystem::Under> here = ground->at(point);

  if (!here)
    return std::nullopt;

  return here->grid->stateAt(here->grid->indexOf(*here->grid->cellAt(point)));
}

GroundGrid* Ground::grid(const Entity& ground) const
{
  GroundComponent* component =
      ground.isValid() ? ground.getComponent<GroundComponent>() : nullptr;
  return component ? &component->grid : nullptr;
}

void Ground::imprint(const Entity& ground, GroundImprint imprint) const
{
  mark(ground, std::move(imprint));
}

Ground Ground::in(Registry* registry)
{
  return registry ? Ground(registry->tryGetSystem<GroundSystem>(),
                           registry->presenting())
                  : Ground(nullptr, false);
}

void Ground::level(const Entity& ground, GroundLevelling levelling) const
{
  mark(ground, std::move(levelling));
}

void Ground::loosen(const Entity& ground,
                    std::span<const std::size_t> cells,
                    float density) const
{
  GroundGrid* grid = this->grid(ground);

  if (!grid)
    return;

  for (const std::size_t cell : cells)
  {
    grid->setDensity(cell, density);
    grid->setRut(cell, 0.0f);
  }
}

void Ground::press(const GroundPatch& patch,
                   float pressure,
                   const Entity& by) const
{
  if (GroundSystem* ground = backend())
    ground->press(patch, pressure, by);
}

GroundContact Ground::under(const GroundPatch& patch, float pressure) const
{
  GroundSystem* ground = backend();

  if (!ground)
    return {};

  const std::optional<GroundSystem::Under> here = ground->at(patch.centre);
  return here ? here->grid->under(here->materials, patch, pressure)
              : GroundContact{};
}

void Ground::weather(const Entity& ground, GroundWeathering weathering) const
{
  mark(ground, std::move(weathering));
}

GroundSystem* Ground::backend() const
{
  if (!m_ground)
    warnAbsent(s_warned, "ground", "GroundSystem");

  return m_ground;
}

void Ground::mark(const Entity& ground, GroundMark mark) const
{
  GroundComponent* component =
      ground.isValid() ? ground.getComponent<GroundComponent>() : nullptr;

  // Dropped where nothing's drawing them.
  if (m_shown && component && component->marks.size() < MOST_WAITING)
    component->marks.push_back(std::move(mark));
}

} // namespace sfs::facility
