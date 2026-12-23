#include "engine/core/components/boxCollider3DComponent.h"
#include "engine/core/components/capsuleCollider3DComponent.h"
#include "engine/core/components/rigidBody3DComponent.h"
#include "engine/core/components/sphereCollider3DComponent.h"
#include "engine/core/components/worldTransformComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/entityView.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/logger/logger.h"
#include "engine/core/util/hash.h"
#include "engine/core/util/profiling.h"
#include "engine/runtime/collision/colliderShapes.h"
#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/fleet.h"
#include "engine/runtime/navigation/ground.h"
#include "engine/runtime/navigation/obstacleShapes.h"
#include "engine/runtime/navigation/obstacleState.h"
#include "engine/runtime/navigation/planScheduler.h"
#include "engine/runtime/navigation/shape.h"
#include "engine/runtime/systems/navigationSystem.h"

#include <algorithm>
#include <any>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace sfs
{

uint64_t NavigationSystem::colliderHashOf(const ObstacleWatch& watch)
{
  const auto bits = [](float f)
  { return static_cast<uint64_t>(std::bit_cast<uint32_t>(f)); };
  const auto flags = [](bool trigger, int layer)
  {
    return (trigger ? uint64_t{1} << 32 : 0) |
           static_cast<uint64_t>(static_cast<uint32_t>(layer));
  };

  // Each collider's kind and fields, then the body's kind, as raw words.
  std::array<uint64_t, 22> words{};
  std::size_t n = 0;

  if (const BoxCollider3DComponent* box = watch.box)
    for (const uint64_t w : {uint64_t{1},
                             bits(box->size.x),
                             bits(box->size.y),
                             bits(box->size.z),
                             bits(box->offset.x),
                             bits(box->offset.y),
                             bits(box->offset.z),
                             flags(box->trigger, box->layer)})
      words[n++] = w;

  if (const SphereCollider3DComponent* sphere = watch.sphere)
    for (const uint64_t w : {uint64_t{2},
                             bits(sphere->radius),
                             bits(sphere->offset.x),
                             bits(sphere->offset.y),
                             bits(sphere->offset.z),
                             flags(sphere->trigger, sphere->layer)})
      words[n++] = w;

  if (const CapsuleCollider3DComponent* capsule = watch.capsule)
    for (const uint64_t w : {uint64_t{3},
                             bits(capsule->radius),
                             bits(capsule->height),
                             bits(capsule->offset.x),
                             bits(capsule->offset.y),
                             bits(capsule->offset.z),
                             flags(capsule->trigger, capsule->layer)})
      words[n++] = w;

  // Static 0, kinematic 1, dynamic 2: a dynamic body is never an obstacle.
  uint64_t kind = 0;

  if (watch.body)
    kind = watch.body->kinematic ? 1 : 2;

  words[n++] = kind;
  return hashWords(words.data(), n);
}

std::shared_ptr<const nav::CostLayer> NavigationSystem::combinedCost() const
{
  if (m_costs.empty())
    return nullptr;

  std::vector<std::shared_ptr<const nav::CostLayer>> layers;
  layers.reserve(m_costs.size());

  for (const auto& [name, layer] : m_costs)
    layers.push_back(layer);

  return std::make_shared<nav::CombinedCost>(std::move(layers));
}

uint32_t NavigationSystem::layersOfAgents() const
{
  uint32_t layers = 0;
  bool any = false;

  forEachTracked(
      [&](Entity::EntityId, const std::optional<Tracked>& t)
      {
        if (!t->inFleet)
          return;

        layers |= t->layers;
        any = true;
      });

  return any ? layers : ~0u;
}

void NavigationSystem::listAgentParts()
{
  m_agentParts.clear();
  forEachTracked(
      [&](Entity::EntityId id, const std::optional<Tracked>& t)
      {
        if (!t->inFleet)
          return;

        m_agentParts.insert(id);

        if (t->hitch && registry->isValid(t->hitch->towed))
          m_agentParts.insert(t->hitch->towed.getId());
      });
}

std::shared_ptr<const nav::CostmapSnapshot>
NavigationSystem::mapWithout(std::span<const uint64_t> ignore) const
{
  const std::shared_ptr<const nav::CostmapSnapshot>& map = world().map;

  if (!map)
    return nullptr;

  std::vector<nav::ObstacleChange> gone;

  for (const uint64_t id : ignore)
  {
    const auto entityId = static_cast<Entity::EntityId>(id);

    if (static_cast<uint64_t>(entityId) != id)
      continue;

    const Entity entity = registry->getEntity(entityId);
    const NavObstacleState* obstacle =
        entity.isValid() ? entity.getComponent<const NavObstacleState>()
                         : nullptr;

    if (obstacle && !obstacle->shapes.empty())
      gone.push_back({.entity = id});
  }

  if (gone.empty())
    return map;

  SFS_PROFILE_SCOPE("navigation/costmap without");
  return nav::Costmap::update(map, gone, m_mapGround);
}

void NavigationSystem::onObstacleGone(const Entity& entity)
{
  const NavObstacleState* obstacle =
      entity.getComponent<const NavObstacleState>();

  if (!obstacle)
    return;

  if (!obstacle->shapes.empty())
    m_changes.push_back({.entity = entity.getId()});

  // Destroyed, it keeps its components till the flush takes them all.
  if (!collision::Colliders::of(entity).any())
    entity.removeComponent<NavObstacleState>();
}

std::optional<nav::AgentId>
NavigationSystem::agentWith(const EntityView& entity) const
{
  for (EntityView e = entity; e.isValid(); e = hierarchy::parentOf(e))
  {
    if (m_fleet->has(e.getId()))
      return e.getId();

    if (!m_agentParts.contains(e.getId()))
      continue;

    for (const auto [agent, component] :
         registry->query<const NavAgentComponent>())
      if (component.hitch && component.hitch->towed == e)
        return agent.getId();
  }

  return std::nullopt;
}

bool NavigationSystem::partOfAgent(const EntityView& entity) const
{
  for (EntityView e = entity; e.isValid(); e = hierarchy::parentOf(e))
    if (m_agentParts.contains(e.getId()))
      return true;

  return false;
}

void NavigationSystem::readObstacle(const Entity& entity,
                                    NavObstacleState& obstacle,
                                    uint32_t version,
                                    uint64_t hash)
{
  obstacle.colliderHash = hash;
  obstacle.ofAgent = partOfAgent(entity);

  // It was a solid of its own, and is in the costmap still.
  if (obstacle.ofAgent && !obstacle.shapes.empty())
    if (const std::optional<nav::AgentId> agent = agentWith(entity))
      m_tookOn.push_back(*agent);

  obstacle.stale = false;
  obstacle.transformVersion = version;
  m_shapes.clear();
  const RigidBody3DComponent* body =
      entity.getComponent<const RigidBody3DComponent>();

  // A dynamic body moves under physics, as an agent's parts move under it:
  // neither is anything a plan keeps off.
  if ((!body || body->kinematic) && !obstacle.ofAgent)
    nav::shapesOf(entity,
                  hierarchy::worldMatrix(entity),
                  m_ground.get(),
                  m_layers,
                  m_shapes);

  const auto same = [](const nav::Shape& a, const nav::Shape& b)
  {
    return a.bottom == b.bottom && a.centre == b.centre &&
           a.entity == b.entity && a.half == b.half && a.kind == b.kind &&
           a.part == b.part && a.rotation == b.rotation && a.top == b.top;
  };

  if (std::ranges::equal(m_shapes, obstacle.shapes, same))
    return;

  obstacle.shapes = m_shapes;
  m_changes.push_back({.entity = entity.getId(), .shapes = m_shapes});
}

bool NavigationSystem::syncMap()
{
  bool came = false;

  if (m_job)
  {
    const nav::PlanScheduler::Collected c = m_scheduler->collect(m_job);

    for (const std::any& leg : c.legs)
      if (const auto* built =
              std::any_cast<std::shared_ptr<const nav::CostmapSnapshot>>(&leg))
      {
        m_map = *built;
        m_mapGround = m_jobGround;
        m_buildsCome = m_builds;
        came = true;
      }

    if (c.state == nav::PlanScheduler::State::Queued ||
        c.state == nav::PlanScheduler::State::Running)
      return came;

    m_job = 0;

    // Its changes went with it: every obstacle is read again and the next
    // costmap built whole, the agents planning over this one meanwhile.
    if (!came)
    {
      LOG_WARN("NavigationSystem: a costmap update failed: the costmap is "
               "built again whole");

      for (NavObstacleState& obstacle : registry->query<NavObstacleState>())
      {
        obstacle.shapes.clear();
        obstacle.stale = true;
      }

      m_changes.clear();
      m_map = nullptr;
      return false;
    }
  }

  const bool groundChanged = m_map && m_mapGround != m_ground;

  if (m_map && m_changes.empty() && !groundChanged)
    return came;

  // An entity changed more than once since the last costmap counts by its
  // last change: sorted by entity, keeping their order, the last of each
  // stays.
  std::ranges::stable_sort(m_changes, {}, &nav::ObstacleChange::entity);
  const auto kept =
      std::unique(m_changes.rbegin(),
                  m_changes.rend(),
                  [](const nav::ObstacleChange& a, const nav::ObstacleChange& b)
                  { return a.entity == b.entity; });
  m_changes.erase(m_changes.begin(), kept.base());
  SFS_PROFILE_COUNT("navigation/obstacles changed", m_changes.size());

  // The first is built here, so no plan is ever made with no costmap.
  if (!m_map)
  {
    SFS_PROFILE_SCOPE("navigation/costmap first");
    m_map = nav::Costmap::update(nullptr, m_changes, m_ground);
    m_mapGround = m_ground;
    m_changes.clear();
    m_buildsCome = ++m_builds;
    return true;
  }

  m_jobGround = m_ground;
  ++m_builds;
  m_job = m_scheduler->submitOne(
      0,
      "costmap",
      nav::PlanScheduler::Deadline(),
      [previous = m_map, changes = std::move(m_changes), ground = m_ground](
          const std::atomic<bool>&)
      { return std::any(nav::Costmap::update(previous, changes, ground)); });
  m_changes.clear();
  return came;
}

void NavigationSystem::syncObstacles()
{
  // What's an agent's part changed: every obstacle is read again, as it may
  // have joined an agent or left one.
  if (std::exchange(m_agentsChanged, false))
  {
    listAgentParts();
    m_layers = layersOfAgents();

    for (NavObstacleState& obstacle : registry->query<NavObstacleState>())
      obstacle.stale = true;
  }

  // Something put on an agent or taken off it, which needn't move for it,
  // leaves the obstacles or joins them.
  if (const uint64_t links = registry->links().linkVersion;
      std::exchange(m_linkVersion, links) != links)
    for (auto [entity, obstacle] : registry->query<NavObstacleState>())
      if (partOfAgent(entity) != obstacle.ofAgent)
        obstacle.stale = true;

  // The watches stand while no entity gains or loses what they read: then
  // the scan is a compare an obstacle, with no lookup.
  const ObstacleParts parts{
      .body = registry->componentChanges<RigidBody3DComponent>(),
      .box = registry->componentChanges<BoxCollider3DComponent>(),
      .cache = registry->componentChanges<WorldTransformComponent>(),
      .capsule = registry->componentChanges<CapsuleCollider3DComponent>(),
      .obstacle = registry->componentChanges<NavObstacleState>(),
      .sphere = registry->componentChanges<SphereCollider3DComponent>()};

  if (parts != m_obstacleParts)
  {
    m_obstacleParts = parts;
    m_obstacleWatches.clear();
    const auto bodies = registry->finder<const RigidBody3DComponent>();
    const auto boxes = registry->finder<const BoxCollider3DComponent>();
    const auto caches = registry->finder<const WorldTransformComponent>();
    const auto capsules = registry->finder<const CapsuleCollider3DComponent>();
    const auto spheres = registry->finder<const SphereCollider3DComponent>();

    for (auto [entity, obstacle] : registry->query<NavObstacleState>())
    {
      const Entity::EntityId id = entity.getId();
      m_obstacleWatches.push_back({.body = bodies(id),
                                   .box = boxes(id),
                                   .cache = caches(id),
                                   .capsule = capsules(id),
                                   .entity = Entity(entity),
                                   .obstacle = &obstacle,
                                   .sphere = spheres(id)});
    }
  }

  for (const ObstacleWatch& watch : m_obstacleWatches)
  {
    NavObstacleState& obstacle = *watch.obstacle;
    const uint32_t version = watch.cache ? watch.cache->version : 0;
    const uint64_t hash = colliderHashOf(watch);

    if (!obstacle.stale && version != 0 &&
        version == obstacle.transformVersion && hash == obstacle.colliderHash)
      continue;

    readObstacle(watch.entity, obstacle, version, hash);
  }
}

void NavigationSystem::syncWorld()
{
  syncObstacles();

  if (syncMap())
    m_worldDirty = true;

  // What they took on goes from the costmap with the changes just handed over,
  // or with the next ones where a build was under way.
  for (const nav::AgentId agent : m_tookOn)
    m_fleet->awaitWorld(agent, m_changes.empty() ? m_builds : m_builds + 1);

  m_tookOn.clear();

  if (m_worldDirty && m_map)
  {
    m_fleet->setWorld(
        {.cost = combinedCost(), .lanes = m_laneGraph, .map = m_map});
    m_worldDirty = false;
  }

  m_fleet->worldBuilt(m_buildsCome);
}

} // namespace sfs
