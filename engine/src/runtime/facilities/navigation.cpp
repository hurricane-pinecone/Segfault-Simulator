#include "engine/runtime/facilities/navigation.h"

#include "absentBackend.h"
#include "engine/core/components/navAgentComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/registry.h"
#include "engine/runtime/navigation/agentId.h"
#include "engine/runtime/navigation/agentKind.h"
#include "engine/runtime/navigation/agentState.h"
#include "engine/runtime/navigation/coarseGraph.h"
#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/fleet.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/ground.h"
#include "engine/runtime/navigation/laneGraph.h"
#include "engine/runtime/navigation/planScheduler.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/navigation/traffic.h"
#include "engine/runtime/navigation/trafficState.h"
#include "engine/runtime/navigation/vehicle/vehicleKind.h"
#include "engine/runtime/systems/navigationSystem.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace sfs::facility
{

namespace
{
std::atomic<bool> s_warned{false};

} // namespace

std::optional<nav::AgentPlan> Navigation::ahead(const Entity& agent) const
{
  NavigationSystem* navigation = backend();
  return navigation ? navigation->ahead(agent) : std::nullopt;
}

float Navigation::along(const EntityView& agent) const
{
  const NavAgentState* state = agent.getComponent<const NavAgentState>();
  return state ? state->along() : 0.0f;
}

void Navigation::cancel(const Entity& agent) const
{
  if (NavigationSystem* navigation = backend())
    navigation->cancel(agent);
}

const std::vector<nav::CoarseGraph::Edge>& Navigation::coarseEdges() const
{
  static const std::vector<nav::CoarseGraph::Edge> none;
  const NavigationSystem* navigation = backend();
  return navigation ? navigation->coarseEdges() : none;
}

std::shared_ptr<const nav::CoarseGraph> Navigation::coarseGraph() const
{
  const NavigationSystem* navigation = backend();
  return navigation ? navigation->fleet().world().graph : nullptr;
}

void Navigation::cooperate(const Entity& a, const Entity& b, bool on) const
{
  if (on)
  {
    a.addRelation<NavPairedWith>(b);
    return;
  }

  if (a.target<NavPairedWith>() == b)
    a.removeRelation<NavPairedWith>();

  if (b.target<NavPairedWith>() == a)
    b.removeRelation<NavPairedWith>();
}

nav::AgentCounters Navigation::counters(const EntityView& agent) const
{
  const NavAgentState* state = agent.getComponent<const NavAgentState>();
  return state ? state->counters : nav::AgentCounters{};
}

float Navigation::curvature(const EntityView& agent) const
{
  const NavAgentState* state = agent.getComponent<const NavAgentState>();
  return state ? state->curvature() : 0.0f;
}

std::vector<nav::Footprint> Navigation::footprint(const EntityView& agent) const
{
  const NavAgentState* state = agent.getComponent<const NavAgentState>();
  return state ? state->footprint() : std::vector<nav::Footprint>{};
}

void Navigation::handBack(const Entity& agent) const
{
  if (NavigationSystem* navigation = backend())
    navigation->handBack(agent);
}

bool Navigation::handDriven(const EntityView& agent) const
{
  const NavAgentState* state = agent.getComponent<const NavAgentState>();
  return state && state->handDriven();
}

float Navigation::hitchAngle(const EntityView& agent) const
{
  const NavAgentState* state = agent.getComponent<const NavAgentState>();
  return state ? state->hitchNow() : 0.0f;
}

Navigation Navigation::in(Registry* registry)
{
  return Navigation(registry ? registry->tryGetSystem<NavigationSystem>()
                             : nullptr);
}

bool Navigation::isAgent(const EntityView& agent) const
{
  return agent.getComponent<const NavAgentState>() != nullptr;
}

std::shared_ptr<const nav::LaneGraph>
Navigation::laneGraph(const std::string& name) const
{
  const NavigationSystem* navigation = backend();
  return navigation ? navigation->laneGraph(name) : nullptr;
}

const nav::AgentPath* Navigation::path(const EntityView& agent) const
{
  const NavAgentState* state = agent.getComponent<const NavAgentState>();
  return state ? state->path() : nullptr;
}

bool Navigation::planAhead(const Entity& agent, nav::PlanAsk ask) const
{
  NavigationSystem* navigation = backend();
  return navigation && navigation->planAhead(agent, std::move(ask));
}

std::shared_ptr<nav::PlanningState> Navigation::planningState() const
{
  const NavigationSystem* navigation = backend();
  return navigation ? navigation->planningState() : nullptr;
}

nav::AgentPlan Navigation::planNow(const Entity& agent, nav::PlanAsk ask) const
{
  NavigationSystem* navigation = backend();
  return navigation ? navigation->planNow(agent, std::move(ask))
                    : nav::AgentPlan{};
}

nav::Pose2 Navigation::pose(const EntityView& agent) const
{
  const NavAgentState* state = agent.getComponent<const NavAgentState>();
  return state ? state->where() : nav::Pose2{};
}

bool Navigation::ranksAbove(const EntityView& a, const EntityView& b) const
{
  const NavigationSystem* navigation = backend();
  return navigation &&
         navigation->fleet().traffic().ranksAbove(idOf(a), idOf(b));
}

void Navigation::refresh(const Entity& agent) const
{
  if (NavigationSystem* navigation = backend())
    navigation->refresh(agent);
}

uint64_t Navigation::requestGoal(const Entity& agent,
                                 const nav::AgentGoal& goal) const
{
  NavigationSystem* navigation = backend();
  return navigation ? navigation->requestGoal(agent, goal) : 0;
}

uint64_t
Navigation::requestGoals(const Entity& agent,
                         std::vector<nav::AgentGoal> goals,
                         std::function<bool(nav::Pose2)> goalTest) const
{
  NavigationSystem* navigation = backend();
  return navigation ? navigation->requestGoals(
                          agent, std::move(goals), std::move(goalTest))
                    : 0;
}

nav::TrafficSchedule Navigation::schedule(const EntityView& agent) const
{
  const NavTrafficState* state = agent.getComponent<const NavTrafficState>();
  return state ? state->schedule : nav::TrafficSchedule{};
}

std::shared_ptr<nav::PlanScheduler> Navigation::scheduler() const
{
  const NavigationSystem* navigation = backend();
  return navigation ? navigation->sharedScheduler() : nullptr;
}

void Navigation::setCoarseEdges(std::vector<nav::CoarseGraph::Edge> edges) const
{
  if (NavigationSystem* navigation = backend())
    navigation->setCoarseEdges(std::move(edges));
}

void Navigation::setControls(const Entity& agent,
                             const nav::Controls& controls) const
{
  if (NavigationSystem* navigation = backend())
    navigation->setControls(agent, controls);
}

void Navigation::setCostLayer(const std::string& name,
                              std::shared_ptr<const nav::CostLayer> layer) const
{
  if (NavigationSystem* navigation = backend())
    navigation->setCostLayer(name, std::move(layer));
}

void Navigation::setGround(std::shared_ptr<const nav::Ground> ground) const
{
  if (NavigationSystem* navigation = backend())
    navigation->setGround(std::move(ground));
}

void Navigation::setLaneGraph(const std::string& name,
                              std::shared_ptr<const nav::LaneGraph> graph) const
{
  if (NavigationSystem* navigation = backend())
    navigation->setLaneGraph(name, std::move(graph));
}

void Navigation::setPath(const Entity& agent,
                         std::shared_ptr<const nav::AgentPath> path) const
{
  if (NavigationSystem* navigation = backend())
    navigation->setPath(agent, std::move(path));
}

void Navigation::setPlanning(const Entity& agent, bool planning) const
{
  if (NavigationSystem* navigation = backend())
    navigation->setPlanning(agent, planning);
}

void Navigation::setRigProvider(
    std::function<nav::vehicle::Rig(const Entity&)> rig) const
{
  if (NavigationSystem* navigation = backend())
    navigation->setRigProvider(std::move(rig));
}

void Navigation::setSpace(std::shared_ptr<const nav::Space> space) const
{
  if (NavigationSystem* navigation = backend())
    navigation->setSpace(std::move(space));
}

const nav::Fleet::Settings& Navigation::settings() const
{
  static const nav::Fleet::Settings defaults;
  const NavigationSystem* navigation = backend();
  return navigation ? navigation->fleet().settings() : defaults;
}

bool Navigation::solid(const EntityView& agent) const
{
  const NavigationSystem* navigation = backend();
  return navigation && navigation->fleet().solid(idOf(agent));
}

const nav::AgentSpec* Navigation::spec(const EntityView& agent) const
{
  const NavAgentState* state = agent.getComponent<const NavAgentState>();
  return state ? &state->spec : nullptr;
}

float Navigation::speed(const EntityView& agent) const
{
  const NavAgentState* state = agent.getComponent<const NavAgentState>();
  return state ? state->speed() : 0.0f;
}

nav::StandCheck Navigation::standCheck(const Entity& agent,
                                       nav::StandAsk ask) const
{
  NavigationSystem* navigation = backend();

  if (!navigation)
    return [](nav::Pose2) { return true; };

  return navigation->standCheck(agent, std::move(ask));
}

std::optional<nav::Space::Hit>
Navigation::standHit(const Entity& agent,
                     nav::Pose2 pose,
                     const nav::StandAsk& ask) const
{
  NavigationSystem* navigation = backend();
  return navigation ? navigation->standHit(agent, pose, ask) : std::nullopt;
}

bool Navigation::standsClear(const Entity& agent,
                             nav::Pose2 pose,
                             const nav::StandAsk& ask) const
{
  return !standHit(agent, pose, ask);
}

nav::AgentStatus Navigation::state(const EntityView& agent) const
{
  const NavAgentState* state = agent.getComponent<const NavAgentState>();
  return state ? state->status : nav::AgentStatus::Idle;
}

bool Navigation::takeWheel(const Entity& agent) const
{
  NavigationSystem* navigation = backend();
  return navigation && navigation->takeWheel(agent);
}

std::optional<float>
Navigation::touchesAlong(const Entity& agent,
                         nav::Pose2 from,
                         float hitch,
                         std::span<const nav::vehicle::Segment> segments,
                         std::span<const uint64_t> endAgainst,
                         int mode,
                         const nav::AgentSpec* spec) const
{
  NavigationSystem* navigation = backend();

  if (!navigation)
    return std::nullopt;

  return navigation->touchesAlong(
      agent, spec, mode, from, hitch, segments, endAgainst);
}

nav::World Navigation::world() const
{
  NavigationSystem* navigation = backend();
  return navigation ? navigation->world() : nav::World{};
}

nav::World Navigation::worldFor(const Entity& agent,
                                const nav::WorldAsk& ask) const
{
  NavigationSystem* navigation = backend();
  return navigation ? navigation->worldFor(agent, ask) : nav::World{};
}

NavigationSystem* Navigation::backend() const
{
  if (!m_navigation)
    warnAbsent(s_warned, "navigation", "NavigationSystem");

  return m_navigation;
}

nav::AgentId Navigation::idOf(const EntityView& agent)
{
  return static_cast<nav::AgentId>(agent.getId());
}

} // namespace sfs::facility
