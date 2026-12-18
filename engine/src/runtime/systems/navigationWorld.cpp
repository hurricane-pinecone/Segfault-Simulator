#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/entityView.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/util/hash.h"
#include "engine/core/util/profiling.h"
#include "engine/runtime/facilities/physics3D.h"
#include "engine/runtime/facilities/time.h"
#include "engine/runtime/navigation/coarseGraph.h"
#include "engine/runtime/navigation/collisionSpace.h"
#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/fleet.h"
#include "engine/runtime/navigation/planningState.h"
#include "engine/runtime/navigation/planScheduler.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/systems/collisionWorld3D.h"
#include "engine/runtime/systems/navigationSystem.h"

#include <algorithm>
#include <any>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace sfs
{

namespace
{

/**
 * How soon a new coarse graph is needed, in real seconds: soon, not now, as
 * plans go on with the one there is meanwhile.
 */
constexpr std::chrono::seconds GRAPH_NEEDED_IN{3};

} // namespace

std::shared_ptr<const nav::CoarseGraph> NavigationSystem::collectGraph()
{
  if (!m_graphJob)
    return nullptr;

  const nav::PlanScheduler::Collected c = m_scheduler->collect(m_graphJob);
  std::shared_ptr<const nav::CoarseGraph> came;

  for (const std::any& leg : c.legs)
    if (const auto* built =
            std::any_cast<std::shared_ptr<const nav::CoarseGraph>>(&leg))
      came = *built;

  if (c.state != nav::PlanScheduler::State::Queued &&
      c.state != nav::PlanScheduler::State::Running)
    m_graphJob = 0;

  return came;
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

void NavigationSystem::countStaticChanges(const CollisionWorld3D* was,
                                          const CollisionWorld3D& now)
{
  using Body = CollisionWorld3D::Body;
  // Both sides' bodies by id, so each body is looked for once.
  std::vector<const Body*> before;
  std::vector<const Body*> after;
  const auto byId = [](const Body* a, const Body* b) { return a->id < b->id; };

  if (was)
    for (const Body& b : was->bodies())
      before.push_back(&b);

  for (const Body& b : now.bodies())
    after.push_back(&b);

  std::ranges::sort(before, byId);
  std::ranges::sort(after, byId);
  const auto sameShape =
      [](const CollisionShape3D& a, const CollisionShape3D& b)
  {
    return a.kind == b.kind && a.size == b.size && a.offset == b.offset &&
           a.rotation == b.rotation;
  };
  const auto same = [&](const Body& a, const Body& b)
  {
    return a.layer == b.layer && a.position == b.position &&
           a.rotation == b.rotation &&
           std::ranges::equal(a.shapes, b.shapes, sameShape);
  };
  uint64_t added = 0;
  uint64_t removed = 0;
  uint64_t moved = 0;
  std::size_t i = 0;
  std::size_t j = 0;

  while (i < before.size() || j < after.size())
  {
    if (j == after.size() ||
        (i < before.size() && before[i]->id < after[j]->id))
    {
      ++removed;
      ++i;
      continue;
    }

    if (i == before.size() || after[j]->id < before[i]->id)
    {
      ++added;
      ++j;
      continue;
    }

    moved += same(*before[i], *after[j]) ? 0 : 1;
    ++i;
    ++j;
  }

  SFS_PROFILE_COUNT("navigation/statics added", added);
  SFS_PROFILE_COUNT("navigation/statics removed", removed);
  SFS_PROFILE_COUNT("navigation/statics moved", moved);
}

uint64_t NavigationSystem::fingerprintOf(const CollisionWorld3D& world,
                                         uint32_t layers)
{
  const auto bits = [](float f)
  { return static_cast<uint64_t>(std::bit_cast<uint32_t>(f)); };
  // Each body is hashed alone and the hashes summed, so the order the
  // bodies come in doesn't count.
  uint64_t sum = 0;

  for (const CollisionWorld3D::Body& b : world.bodies())
  {
    uint64_t h = hashCombine(mix64(b.id), b.layer);

    for (const float f : {b.position.x,
                          b.position.y,
                          b.position.z,
                          b.rotation.w,
                          b.rotation.x,
                          b.rotation.y,
                          b.rotation.z})
      h = hashCombine(h, bits(f));

    for (const CollisionShape3D& shape : b.shapes)
    {
      h = hashCombine(h, static_cast<uint64_t>(shape.kind));

      for (const float f : {shape.size.x,
                            shape.size.y,
                            shape.size.z,
                            shape.offset.x,
                            shape.offset.y,
                            shape.offset.z,
                            shape.rotation.w,
                            shape.rotation.x,
                            shape.rotation.y,
                            shape.rotation.z})
        h = hashCombine(h, bits(f));
    }

    sum += mix64(h);
  }

  return hashCombine(hashCombine(mix64(layers), world.bodies().size()), sum);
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

bool NavigationSystem::partOfAgent(const EntityView& entity) const
{
  for (EntityView e = entity; e.isValid(); e = hierarchy::parentOf(e))
    if (m_agentParts.contains(e.getId()))
      return true;

  return false;
}

std::shared_ptr<const nav::Space>
NavigationSystem::spaceOver(std::shared_ptr<const CollisionWorld3D> statics,
                            std::vector<uint64_t> ignore) const
{
  nav::CollisionSpace::Options o;
  o.fields = m_planning->fields();
  o.ignore = std::move(ignore);
  o.ground = m_ground;
  o.groundKey = m_groundKey;
  o.layers = m_layers;
  return std::make_shared<nav::CollisionSpace>(
      std::vector<std::shared_ptr<const CollisionWorld3D>>{std::move(statics)},
      std::move(o));
}

void NavigationSystem::submitGraph(std::shared_ptr<const nav::Space> over)
{
  if (m_graphJob)
    m_scheduler->cancel(m_graphJob);

  SFS_PROFILE_COUNT("navigation/coarse graphs asked", 1);
  const char* label = over ? "coarse graph" : "coarse graph edges";
  m_graphJob = m_scheduler->submitOne(
      0,
      label,
      time().realNow() + GRAPH_NEEDED_IN,
      [over = std::move(over),
       base = m_fleet->world().graph,
       edges = m_coarseEdges](const std::atomic<bool>&)
      {
        if (!over)
          return std::any(
              std::shared_ptr<const nav::CoarseGraph>(base->withEdges(edges)));

        std::shared_ptr<nav::CoarseGraph> built =
            nav::CoarseGraph::build(*over, over->bounds());

        for (const nav::CoarseGraph::Edge& e : edges)
          built->addEdge(e.a, e.b, e.factor, e.width);

        return std::any(std::shared_ptr<const nav::CoarseGraph>(built));
      });
  m_edgesDirty = false;
}

std::shared_ptr<const nav::CoarseGraph> NavigationSystem::syncGraph()
{
  if (m_givenSpace)
  {
    if (m_graphSpace != m_givenSpace)
    {
      m_graphSpace = m_givenSpace;
      SFS_PROFILE_COUNT("navigation/coarse graphs asked: space given", 1);
      submitGraph(m_givenSpace);
    }
  }
  else if (m_statics && m_graphFingerprint != m_staticsFingerprint)
  {
    m_graphFingerprint = m_staticsFingerprint;
    SFS_PROFILE_COUNT("navigation/coarse graphs asked: statics changed", 1);
    submitGraph(m_space);
  }

  // The game's edges changed: the graph is made again with them, from the
  // one there is, once no graph's being made.
  if (m_edgesDirty && !m_graphJob && m_fleet->world().graph)
  {
    SFS_PROFILE_COUNT("navigation/coarse graphs asked: edges changed", 1);
    submitGraph(nullptr);
  }

  return collectGraph();
}

bool NavigationSystem::syncSpace(bool agentsChanged)
{
  if (m_givenSpace)
  {
    if (m_space == m_givenSpace)
      return false;

    m_space = m_givenSpace;
    return true;
  }

  const facility::Physics3D solids = physics();

  // Bodies a snapshot leaves out, dynamic ones and triggers, never change it.
  if (!solids.available() ||
      (solids.staticRevision() == m_revision && !agentsChanged))
    return false;

  m_revision = solids.staticRevision();
  listAgentParts();
  const uint32_t layers = layersOfAgents();
  SFS_PROFILE_COUNT("navigation/statics frozen", 1);
  std::shared_ptr<const CollisionWorld3D> statics =
      solids.snapshot([this](const EntityView& e) { return !partOfAgent(e); });

  if (!statics)
    return false;

  // The same bodies as before, as when only an agent's own part changed: the
  // space, and the fields kept over it, stay as they were.
  const uint64_t fingerprint = fingerprintOf(*statics, layers);

  if (m_statics && fingerprint == m_staticsFingerprint)
  {
    SFS_PROFILE_COUNT("navigation/statics unchanged", 1);
    return false;
  }

  if (profiling::active())
    countStaticChanges(m_statics.get(), *statics);

  m_statics = std::move(statics);
  m_staticsFingerprint = fingerprint;
  m_layers = layers;
  m_space = spaceOver(m_statics);
  return true;
}

void NavigationSystem::syncWorld()
{
  const bool agentsChanged = std::exchange(m_agentsChanged, false);

  if (syncSpace(agentsChanged))
    m_worldDirty = true;

  // Plans go on with the graph there is till a new one is in.
  std::shared_ptr<const nav::CoarseGraph> graph = syncGraph();

  if (graph)
    m_worldDirty = true;
  else
    graph = m_fleet->world().graph;

  if (!m_worldDirty || !m_space)
    return;

  m_fleet->setWorld(
      {.cost = combinedCost(), .graph = std::move(graph), .space = m_space});
  m_worldDirty = false;
}

} // namespace sfs
