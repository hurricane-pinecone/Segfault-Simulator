#include "engine/runtime/systems/navigationSystem.h"

#include "engine/core/assets/assetDatabase.h"
#include "engine/core/components/boxCollider3DComponent.h"
#include "engine/core/components/capsuleCollider3DComponent.h"
#include "engine/core/components/navAgentComponent.h"
#include "engine/core/components/sphereCollider3DComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/facilityAccess.h"
#include "engine/core/ecs/query.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/logger/logger.h"
#include "engine/core/util/profiling.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/facilities/time.h"
#include "engine/runtime/navigation/agentColliders.h"
#include "engine/runtime/navigation/agentEvent.h"
#include "engine/runtime/navigation/agentId.h"
#include "engine/runtime/navigation/agentKind.h"
#include "engine/runtime/navigation/agentState.h"
#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/fleet.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/ground.h"
#include "engine/runtime/navigation/laneGraph.h"
#include "engine/runtime/navigation/obstacleState.h"
#include "engine/runtime/navigation/planningState.h"
#include "engine/runtime/navigation/planScheduler.h"
#include "engine/runtime/navigation/shape.h"
#include "engine/runtime/navigation/vehicle/vehicleKind.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace sfs
{

NavigationSystem::~NavigationSystem()
{
  // The fleet goes first, cancelling its jobs on the scheduler.
  m_fleet.reset();
  m_scheduler.reset();
}

void NavigationSystem::create()
{
  registerComponent<NavAgentComponent>();
  registerComponent<TransformComponent>();
  // Every entity with a collider is an obstacle it keeps a state on, read
  // again as it changes.
  observe<Any<BoxCollider3DComponent,
              SphereCollider3DComponent,
              CapsuleCollider3DComponent>>(
      [](const Entity& entity)
      {
        if (!entity.hasComponent<NavObstacleState>())
          Entity(entity).addComponent<NavObstacleState>();
      },
      [this](const Entity& entity) { onObstacleGone(entity); });
  // Its tasks run on the scene's workers, in lockstep when the scene is, on
  // the scene's real-time clock (virtual under fixed frames).
  nav::PlanScheduler::Settings scheduling;
  scheduling.jobs = detail::HostAccess::jobs(*registry);
  scheduling.now = [clock = registry]
  { return facility::Time::in(clock).realNow(); };
  scheduling.pace = [clock = registry]
  { return facility::Time::in(clock).pace(); };
  m_scheduler = std::make_shared<nav::PlanScheduler>(std::move(scheduling));
  // A plan forks its side work onto the scheduler's workers, and keeps the
  // free-space tables it makes in the game's own cache folder for the runs
  // after it.
  const AssetStore* store = detail::HostAccess::assetStore(*registry);
  const AssetDatabase* assets = store ? store->database() : nullptr;
  m_planning =
      std::make_shared<nav::PlanningState>(nav::PlanningState::Settings{
          .tableCache = assets && !assets->root().empty()
                            ? assets->root() / ".sfs" / "cache" / "navigation"
                            : std::filesystem::path(),
          .workers = &m_scheduler->workers()});
  nav::vehicle::addKind(*m_planning);
  m_fleet = std::make_unique<nav::Fleet>(
      *registry, nav::Fleet::Settings{}, m_scheduler, m_planning);
}

void NavigationSystem::update(double deltaTime)
{
  if (!registry)
    return;

  {
    SFS_PROFILE_SCOPE("navigation/sync agents");
    syncAgents();
  }
  {
    SFS_PROFILE_SCOPE("navigation/sync world");
    syncWorld();
  }
  m_fleet->update(deltaTime, time().step());
  m_fleet->takeEvents(m_events);

  for (nav::Fleet::Event& e : m_events)
  {
    const std::optional<Tracked> t = trackedById(e.agent);

    if (!t)
      continue;

    // The fleet's 0 is no other agent.
    const std::optional<Tracked> other =
        e.other != 0 ? trackedById(e.other) : std::nullopt;
    send(t->entity,
         nav::AgentEvent{.blockers = std::move(e.blockers),
                         .kind = e.kind,
                         .other = other ? other->entity : Entity{},
                         .request = e.request});
  }

  writeBack();
  draw();
  m_planning->forget(time().step());
}

void NavigationSystem::onEntityRemoved(const Entity& entity)
{
  const nav::AgentId id = entity.getId();

  if (m_fleet->has(id))
  {
    m_fleet->remove(id);
    // Its parts are back among the obstacles.
    m_agentsChanged = true;
  }
}

std::optional<nav::AgentPlan> NavigationSystem::ahead(const Entity& agent)
{
  return m_fleet->ahead(agent.getId());
}

void NavigationSystem::cancel(const Entity& agent)
{
  m_fleet->cancel(agent.getId());
}

void NavigationSystem::handBack(const Entity& agent)
{
  m_fleet->handBack(agent.getId());
}

std::shared_ptr<const nav::LaneGraph>
NavigationSystem::laneGraph(const std::string& name) const
{
  const auto it = m_laneGraphs.find(name);
  return it == m_laneGraphs.end() ? nullptr : it->second;
}

bool NavigationSystem::planAhead(const Entity& agent, nav::PlanAsk ask)
{
  return m_fleet->planAhead(agent.getId(), std::move(ask));
}

nav::AgentPlan NavigationSystem::planNow(const Entity& agent, nav::PlanAsk ask)
{
  return m_fleet->planNow(agent.getId(), std::move(ask));
}

void NavigationSystem::refresh(const Entity& agent)
{
  const std::optional<Tracked> t = trackedOf(agent);
  const NavAgentState* state =
      t && t->inFleet ? agent.getComponent<const NavAgentState>() : nullptr;

  if (state)
    m_fleet->setSpec(
        agent.getId(),
        nav::specOf(agent, {.axle = t->axle, .spec = state->spec}, t->hitch));
}

uint64_t NavigationSystem::requestGoal(const Entity& agent,
                                       const nav::AgentGoal& goal)
{
  return requestGoals(agent, {goal});
}

uint64_t NavigationSystem::requestGoals(const Entity& agent,
                                        std::vector<nav::AgentGoal> goals,
                                        std::function<bool(nav::Pose2)> test)
{
  syncAgents();
  return m_fleet->requestGoals(
      agent.getId(), std::move(goals), std::move(test));
}

void NavigationSystem::setControls(const Entity& agent,
                                   const nav::Controls& controls)
{
  m_fleet->setControls(agent.getId(), controls);
}

void NavigationSystem::setCostLayer(const std::string& name,
                                    std::shared_ptr<const nav::CostLayer> layer)
{
  if (layer)
    m_costs[name] = std::move(layer);
  else
    m_costs.erase(name);

  m_worldDirty = true;
}

void NavigationSystem::setGround(std::shared_ptr<const nav::Ground> ground)
{
  m_ground = std::move(ground);

  // Shapes' heights are measured from the ground: every one is read again.
  for (auto [entity, obstacle] : registry->query<NavObstacleState>())
    obstacle.stale = true;
}

void NavigationSystem::setLaneGraph(const std::string& name,
                                    std::shared_ptr<const nav::LaneGraph> graph)
{
  if (graph)
    m_laneGraphs[name] = std::move(graph);
  else
    m_laneGraphs.erase(name);
}

void NavigationSystem::setPath(const Entity& agent,
                               std::shared_ptr<const nav::AgentPath> path)
{
  syncAgents();
  m_fleet->setPath(agent.getId(), std::move(path));
}

void NavigationSystem::setPlanning(const Entity& agent, bool planning)
{
  m_fleet->setPlanning(agent.getId(), planning);
}

void NavigationSystem::setRigProvider(
    std::function<nav::vehicle::Rig(const Entity&)> rig)
{
  if (!m_planning)
  {
    LOG_ERROR("NavigationSystem: a rig provider set before the system was "
              "made: ignored");
    return;
  }

  nav::vehicle::setRigProvider(*m_planning, std::move(rig));
}

std::vector<nav::Shape> NavigationSystem::shapes(const nav::Rect& area) const
{
  std::vector<nav::Shape> out;

  if (const std::shared_ptr<const nav::CostmapSnapshot>& map = world().map)
    map->shapesIn(area, out);

  return out;
}

nav::StandCheck NavigationSystem::standCheck(const Entity& agent,
                                             nav::StandAsk ask) const
{
  return m_fleet->standCheck(agent.getId(), std::move(ask));
}

std::optional<nav::Hit>
NavigationSystem::standHit(const Entity& agent,
                           nav::Pose2 pose,
                           const nav::StandAsk& ask) const
{
  return m_fleet->standHit(agent.getId(), pose, ask);
}

bool NavigationSystem::takeWheel(const Entity& agent)
{
  // Driven from where it stands now, even when put somewhere since the last
  // update.
  const NavAgentState* state = agent.getComponent<const NavAgentState>();

  if (const std::optional<Tracked> t = trackedOf(agent);
      t && t->inFleet && state && !state->path() && !state->handDriven())
  {
    const TransformComponent world = hierarchy::worldTransform(agent);
    const glm::vec3 axle = t->axle;
    const glm::vec2 at =
        glm::vec2(world.position) +
        glm::vec2(glm::vec3(world.rotation * glm::vec3(axle.x, axle.y, 0)));
    m_fleet->place(agent.getId(), {at, world.yaw()});
  }

  return m_fleet->takeWheel(agent.getId());
}

std::optional<float>
NavigationSystem::touchesAlong(const Entity& agent,
                               const nav::AgentSpec* spec,
                               int mode,
                               nav::Pose2 from,
                               float hitch,
                               std::span<const nav::vehicle::Segment> segments,
                               std::span<const uint64_t> endAgainst) const
{
  const NavAgentState* state = agent.getComponent<const NavAgentState>();
  const nav::AgentSpec* own = state ? &state->spec : nullptr;
  const nav::AgentSpec* used = spec ? spec : own;

  if (!used || used->kind != "vehicle")
    return std::nullopt;

  return nav::vehicle::touchesAlong(
      *used,
      m_fleet->worldFor(agent.getId(), {.others = false}),
      mode,
      from,
      hitch,
      segments,
      endAgainst);
}

nav::World NavigationSystem::worldFor(const Entity& agent,
                                      const nav::WorldAsk& ask) const
{
  // The agents left out are left out of its overlay; the colliders, out of a
  // costmap of its own.
  nav::World world = m_fleet->worldFor(agent.getId(), ask);

  if (!ask.ignore.empty() && world.map)
    world.map = mapWithout(ask.ignore);

  return world;
}

} // namespace sfs
