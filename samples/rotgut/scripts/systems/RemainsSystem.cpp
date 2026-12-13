#include "systems/RemainsSystem.h"

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/query.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/hierarchy/hierarchy.h>
#include <engine/runtime/facilities/assets.h>
#include <engine/runtime/facilities/prefabs.h>
#include "components/Remains.h"
#include "data/Events.h"
#include "data/GoreSpec.h"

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
// The age a remains past its life sorts at: the oldest of all.
constexpr float SPENT = std::numeric_limits<float>::max();
} // namespace

void RemainsSystem::create()
{
  registerComponent<Remains>();
  events().on<TileClearedEvent>(this, &RemainsSystem::onTileCleared);
}

void RemainsSystem::update(double deltaTime)
{
  const float dt = static_cast<float>(deltaTime);
  static const GoreSpec fallback;
  const GoreSpec* found = assets().find<GoreSpec>("gore");
  const GoreSpec& gore = found ? *found : fallback;
  m_gibs.clear();
  m_corpses.clear();
  m_wrecks.clear();

  for (auto [entity, remains] : getEntities<Remains>())
  {
    remains.age += dt;
    auto& loose = remains.kind == RemainsKind::Wreck ? m_wrecks : m_gibs;
    auto& aged = remains.kind == RemainsKind::Corpse ? m_corpses : loose;
    aged.emplace_back(remains.age > remains.life ? SPENT : remains.age, entity);
  }

  clear(m_gibs, gore.maxGibs);
  clear(m_corpses, gore.maxCorpses);
  clear(m_wrecks, gore.maxWrecks);
}

void RemainsSystem::clear(std::vector<std::pair<float, sfs::Entity>>& aged,
                          int most)
{
  const std::size_t keep = static_cast<std::size_t>(std::max(most, 0));

  if (aged.size() > keep)
    std::nth_element(aged.begin(),
                     aged.begin() + static_cast<std::ptrdiff_t>(keep),
                     aged.end(),
                     [](const auto& a, const auto& b)
                     { return a.first < b.first; });

  for (std::size_t i = 0; i < aged.size(); ++i)
    if (i >= keep || aged[i].first == SPENT)
      prefabs().despawn(aged[i].second);
}

void RemainsSystem::onTileCleared(const TileClearedEvent& cleared)
{
  m_cleared.clear();

  for (const sfs::Entity& entity : getEntities<sfs::With<Remains>>())
  {
    const glm::vec3 at = sfs::hierarchy::worldPosition(entity);

    if (at.x >= cleared.lo.x && at.x < cleared.hi.x && at.y >= cleared.lo.y &&
        at.y < cleared.hi.y)
      m_cleared.push_back(entity);
  }

  for (const sfs::Entity& remains : m_cleared)
    prefabs().despawn(remains);
}

} // namespace rotgut
