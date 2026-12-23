#include "engine/runtime/navigation/fleet.h"

#include "engine/core/components/nameComponent.h"
#include "engine/core/components/navAgentComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/util/profiling.h"
#include "engine/runtime/navigation/agentEvent.h"
#include "engine/runtime/navigation/agentId.h"
#include "engine/runtime/navigation/agentKind.h"
#include "engine/runtime/navigation/agentState.h"
#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planningState.h"
#include "engine/runtime/navigation/planScheduler.h"
#include "engine/runtime/navigation/traffic.h"
#include "engine/runtime/navigation/trafficState.h"
#include "engine/runtime/navigation/vehicle/vehicleKind.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace sfs::nav
{

Fleet::Fleet(Registry& registry) : Fleet(registry, Settings{}) {}

Fleet::Fleet(Registry& registry,
             Settings settings,
             std::shared_ptr<PlanScheduler> scheduler,
             std::shared_ptr<PlanningState> state)
    : m_registry(registry), m_scheduler(std::move(scheduler)),
      m_settings(settings), m_state(std::move(state)), m_traffic(registry)
{
  if (!m_state)
  {
    m_state = std::make_shared<PlanningState>();
    vehicle::addKind(*m_state);
  }

  m_world.state = m_state;
}

Fleet::~Fleet()
{
  if (!m_scheduler)
    return;

  for (auto [entity, a] : agents())
  {
    if (a.job && a.job->id)
      m_scheduler->cancel(a.job->id);

    if (a.aheadJob && a.aheadJob->id)
      m_scheduler->cancel(a.aheadJob->id);
  }
}

bool Fleet::add(AgentId id, AgentSpec spec, Pose2 pose, float hitch)
{
  std::shared_ptr<const AgentKind> kind = m_state->kinds().find(spec.kind);
  const Entity entity = m_registry.getEntity(id);

  if (!kind || !entity.isValid())
    return false;

  remove(id);
  NavAgentState a;
  a.motion = kind->makeFollower(spec);
  a.spec = std::move(spec);
  a.keep = kind->makeKeep();
  a.kind = std::move(kind);
  a.pose = pose;
  a.hitch = hitch;
  entity.addComponent<NavAgentState>(std::move(a));
  return true;
}

void Fleet::awaitWorld(AgentId id, uint64_t build)
{
  if (NavAgentState* a = stateOf(id))
    a->worldAwaited = build;
}

void Fleet::cancel(AgentId id)
{
  auto* const it = stateOf(id);

  if (!it)
    return;

  NavAgentState& a = *it;

  if (a.job && a.job->id && m_scheduler)
    m_scheduler->cancel(a.job->id);

  a.job = nullptr;
  a.want = AgentWant::None;
  // Kept: a game that cancels while it plans the one handed back with
  // NeedsPlan still has work for it; its next path or goal ends that.
  a.goals.clear();
  a.goalTest = {};
  a.onTrip = a.toWaitSpot = a.stuck = false;
  a.yieldTo.clear();
  a.blocked = a.blockedAtEnd = a.arrived = false;

  if (a.hasPath() && !a.done)
    stand(a);
}

void Fleet::handBack(AgentId id)
{
  auto* const it = stateOf(id);

  if (!it || !it->motion->handDriven())
    return;

  NavAgentState& a = *it;
  a.pose = a.where();
  a.hitch = a.hitchNow();
  a.motion->handBack();
  a.motion->setPath(nullptr, 0.0f);
  ++a.pathId;
  a.done = true;
  a.standingFor = 0.0f;
}

std::string Fleet::nameOf(AgentId id) const
{
  const NameComponent* name =
      m_registry.getEntity(id).getComponent<const NameComponent>();
  return name && !name->name.empty() ? name->name
                                     : "agent " + std::to_string(id);
}

void Fleet::place(AgentId id, Pose2 pose, float hitch)
{
  auto* const it = stateOf(id);

  if (!it)
    return;

  NavAgentState& a = *it;
  cancel(id);

  if (a.motion->handDriven())
  {
    // Put somewhere while driven by hand: driven on from there.
    a.motion->takeWheel(pose, hitch, 0.0f);
    a.pose = pose;
    a.hitch = hitch;
    return;
  }

  a.motion->setPath(nullptr, 0.0f);
  ++a.pathId;
  a.pose = pose;
  a.hitch = hitch;
}

void Fleet::remove(AgentId id)
{
  auto* const it = stateOf(id);

  if (!it)
    return;

  if (m_scheduler)
    for (const std::shared_ptr<PlanJob>& job : {it->job, it->aheadJob})
      if (job && job->id)
        m_scheduler->cancel(job->id);

  m_registry.getEntity(id).removeComponent<NavAgentState>();
  m_traffic.remove(id);
}

void Fleet::setControls(AgentId id, const Controls& controls)
{
  if (auto* const it = stateOf(id))
    it->motion->setControls(controls);
}

void Fleet::setHitch(AgentId id, float hitch)
{
  auto* const it = stateOf(id);

  if (!it || it->moved())
    return;

  it->hitch = hitch;
}

void Fleet::setPath(AgentId id, std::shared_ptr<const AgentPath> path)
{
  auto* const it = stateOf(id);

  if (!it)
    return;

  // Given a path: the driver's let go.
  handBack(id);
  NavAgentState& a = *it;
  // Handed over on the move, a path going on in the gear it moves in is
  // driven on at its speed; one setting off the other way starts from a
  // stand, a cusp.
  const float speed = a.speed();
  const bool sameGear = path && !path->samples.empty() &&
                        (path->samples.front().gear < 0) == (speed < 0.0f);
  cancel(id);
  a.request = m_nextRequest++;
  follow(a, std::move(path), sameGear ? std::abs(speed) : 0.0f);
  // Known clear as its game laid it over the costmap as it is now.
  a.pathMap = m_world.map;
  a.onTrip = true;
  a.replanning = false;
  a.stuck = false;
}

void Fleet::setPlanning(AgentId id, bool planning)
{
  if (auto* const it = stateOf(id))
    it->gamePlanning = planning;
}

void Fleet::setSpec(AgentId id, AgentSpec spec)
{
  auto* const it = stateOf(id);

  if (!it)
    return;

  NavAgentState& a = *it;

  if (spec.kind != a.spec.kind)
  {
    std::shared_ptr<const AgentKind> kind = m_state->kinds().find(spec.kind);

    if (!kind)
      return;

    stand(a);
    a.kind = std::move(kind);
    a.keep = a.kind->makeKeep();
    a.motion = a.kind->makeFollower(spec);
  }
  else if (a.motion)
    a.motion->setSpec(spec);

  a.spec = std::move(spec);
}

void Fleet::setWorld(World world)
{
  m_world = std::move(world);
  m_world.state = m_state;

  if (m_world.cost)
  {
    std::shared_ptr<const CostLayer> cost = m_world.cost;
    m_traffic.setNoWait([cost](glm::vec2 p) { return cost->noWait(p); });
  }
  else
    m_traffic.setNoWait({});
}

bool Fleet::solid(AgentId id) const
{
  auto* const it = stateOf(id);
  return it != nullptr && obstacle(*it, speedCapOf(id));
}

void Fleet::takeEvents(std::vector<Event>& out)
{
  out.clear();
  out.swap(m_events);
}

bool Fleet::takeWheel(AgentId id)
{
  auto* const it = stateOf(id);

  if (!it)
    return false;

  NavAgentState& a = *it;

  if (a.motion->handDriven())
    return true;

  const Pose2 at = a.where();
  const float hitch = a.hitchNow();
  const float speed = a.speed();
  cancel(id);
  a.replanning = false;
  a.waitingFor = 0;
  a.pose = at;
  a.hitch = hitch;
  ++a.pathId;
  a.done = true;
  return a.motion->takeWheel(at, hitch, speed);
}

void Fleet::update(double deltaTime, uint64_t step)
{
  const float dt = static_cast<float>(deltaTime);
  m_step = step;
  {
    SFS_PROFILE_SCOPE("navigation/poll");

    for (auto [entity, a] : agents())
      poll(entity.getId(), a);
  }
  {
    SFS_PROFILE_SCOPE("navigation/recheck");

    for (auto [entity, a] : agents())
      recheck(a);
  }
  {
    SFS_PROFILE_SCOPE("navigation/claims");

    for (auto [entity, a] : agents())
      claim(entity.getId(), a, dt);
  }
  {
    SFS_PROFILE_SCOPE("navigation/traffic");
    m_traffic.schedule();
  }
  {
    SFS_PROFILE_SCOPE("navigation/drive");

    for (auto [entity, a] : agents())
      drive(entity.getId(), a, dt);
  }
  SFS_PROFILE_SCOPE("navigation/deadlocks");
  // The wait-for graph: who stands held by whom, leaving out one planning
  // its way. The agents go in id order, so it's sorted by waiter.
  m_waits.clear();

  for (auto [entity, a] : agents())
  {
    const AgentId id = entity.getId();
    AgentId on = 0;

    if (!a.motion->handDriven() && a.want == AgentWant::None && !a.job)
      on = m_traffic.waitsOn(id);

    if (on && !stateOf(on))
      on = 0;

    a.waitedFor = on ? a.waitedFor + dt : 0.0f;

    if (on)
      m_waits.emplace_back(id, on);
  }

  breakDeadlocks(dt, m_waits);
}

void Fleet::worldBuilt(uint64_t build)
{
  for (auto [entity, a] : agents())
    if (a.worldAwaited <= build)
      a.worldAwaited = 0;
}

// Who, where, and what it stands for: a deadlock's log line.
std::string Fleet::describe(AgentId id) const
{
  using Why = TrafficSchedule::Why;
  auto* const it = stateOf(id);

  if (!it)
    return nameOf(id);

  const NavAgentState& a = *it;
  const TrafficSchedule sc = m_traffic.scheduleOf(id);
  const AgentId on = m_traffic.waitsOn(id);
  char text[200];
  const Pose2 p = a.where();
  std::snprintf(
      text, sizeof(text), " at (%.1f, %.1f)", p.position.x, p.position.y);
  std::string out = nameOf(id) + text;

  if (on)
  {
    const char* what = "'s body";

    if (sc.why == Why::Reserved)
      what = "'s reservation";
    else if (sc.why == Why::Zone)
      what = "'s narrow place";

    out += " waits for " + nameOf(on) + what;
  }
  else if (a.standing())
  {
    const char* what = " standing";

    if (a.job || a.want != AgentWant::None)
      what = " standing, its plan on the way";
    else if (a.gamePlanning || a.replanning)
      what = " standing, its game planning its way";

    out += what;
  }

  if (a.toWaitSpot)
    out += " (on its way to a wait spot)";

  return out;
}

void Fleet::event(AgentEvent::Kind kind,
                  AgentId id,
                  uint64_t request,
                  AgentId other,
                  std::vector<Hit> blockers)
{
  m_events.push_back({.agent = id,
                      .blockers = std::move(blockers),
                      .kind = kind,
                      .other = other,
                      .request = request});
}

bool Fleet::obstacle(const NavAgentState& a, float speedCap) const
{
  return a.still() || parked(a, speedCap) || a.stuck;
}

bool Fleet::parked(const NavAgentState& a, float speedCap) const
{
  return a.standingFor >= m_settings.parkedAfter && a.want == AgentWant::None &&
         !a.job && !a.gamePlanning &&
         (speedCap <= 0.0f ||
          (a.why == TrafficSchedule::Why::None && !a.toWaitSpot));
}

int Fleet::priorityOf(AgentId id) const
{
  const NavAgentComponent* c =
      m_registry.getEntity(id).getComponent<const NavAgentComponent>();
  return c ? c->priority : 0;
}

float Fleet::speedCapOf(AgentId id) const
{
  const NavAgentComponent* c =
      m_registry.getEntity(id).getComponent<const NavAgentComponent>();
  return c ? std::max(c->speedCap, 0.0f) : FOREVER;
}

bool Fleet::standsInWay(const NavAgentState& a, float speedCap) const
{
  return obstacle(a, speedCap) ||
         (a.gamePlanning && a.standingFor >= m_settings.parkedAfter);
}

NavAgentState* Fleet::stateOf(AgentId id)
{
  return m_registry.getEntity(id).getComponent<NavAgentState>();
}

const NavAgentState* Fleet::stateOf(AgentId id) const
{
  return m_registry.getEntity(id).getComponent<const NavAgentState>();
}

} // namespace sfs::nav
