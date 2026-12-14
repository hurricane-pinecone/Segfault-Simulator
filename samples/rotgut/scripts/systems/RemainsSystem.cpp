#include "systems/RemainsSystem.h"

#include <engine/core/components/lifespanComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/query.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/hierarchy/hierarchy.h>
#include <engine/runtime/facilities/assets.h>
#include <engine/runtime/facilities/prefabs.h>
#include "components/Remains.h"
#include "data/Events.h"
#include "data/GoreSpec.h"
#include "data/Settings.h"

#include <glm/glm/ext/vector_float3.hpp>

#include <algorithm>
#include <cstddef>
#include <limits>
#include <utility>
#include <vector>

namespace rotgut
{

namespace
{
// The time left of remains with no lifespan: they go last.
constexpr float LASTING = std::numeric_limits<float>::max();
} // namespace

void RemainsSystem::create()
{
  registerComponent<Remains>();
  events().on<TileClearedEvent>(this, &RemainsSystem::onTileCleared);
}

void RemainsSystem::update(double)
{
  const Settings* settings = registry->sceneData<const Settings>();

  if (!settings)
    return;

  const GoreSpec& gore = settings->gore.getOrDefault();
  m_gibs.clear();
  m_corpses.clear();
  m_wrecks.clear();

  for (auto [entity, remains] : getEntities<const Remains>())
  {
    auto& loose = remains.kind == RemainsKind::Wreck ? m_wrecks : m_gibs;
    auto& kind = remains.kind == RemainsKind::Corpse ? m_corpses : loose;
    const auto* lifespan = entity.getComponent<const sfs::LifespanComponent>();
    kind.emplace_back(lifespan ? lifespan->seconds : LASTING, entity);
  }

  clear(m_gibs, gore.maxGibs);
  clear(m_corpses, gore.maxCorpses);
  clear(m_wrecks, gore.maxWrecks);
}

void RemainsSystem::clear(std::vector<std::pair<float, sfs::Entity>>& left,
                          int most)
{
  const std::size_t keep = static_cast<std::size_t>(std::max(most, 0));

  if (left.size() <= keep)
    return;

  // The longest left first: those past `keep` are due soonest.
  std::nth_element(left.begin(),
                   left.begin() + static_cast<std::ptrdiff_t>(keep),
                   left.end(),
                   [](const auto& a, const auto& b)
                   { return a.first > b.first; });

  for (std::size_t i = keep; i < left.size(); ++i)
    prefabs().despawn(left[i].second);
}

void RemainsSystem::onTileCleared(const TileClearedEvent& cleared)
{
  m_cleared.clear();

  for (const sfs::Entity& entity : getEntities<sfs::With<Remains>>())
  {
    if (covers(cleared, sfs::hierarchy::worldPosition(entity)))
      m_cleared.push_back(entity);
  }

  for (const sfs::Entity& remains : m_cleared)
    prefabs().despawn(remains);
}

} // namespace rotgut
