#include "engine/core/logger/logger.h"
#include "engine/runtime/navigation/agentEvent.h"
#include "engine/runtime/navigation/agentId.h"
#include "engine/runtime/navigation/agentKind.h"
#include "engine/runtime/navigation/agentState.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/fleet.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/traffic.h"
#include "engine/runtime/navigation/trafficState.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace sfs::nav
{

void Fleet::avoidNone(NavAgentState& a)
{
  a.avoid.clear();
  a.avoided = 0;
  a.firstTry.reset();
}

void Fleet::brake(NavAgentState& a, float dt, float stopAt)
{
  a.stopAt = stopAt;
  a.motion->step(dt, 0.0f, stopAt);
}

void Fleet::drive(AgentId id, NavAgentState& a, float dt)
{
  a.standingFor = std::abs(a.speed()) < STILL ? a.standingFor + dt : 0.0f;

  if (a.motion->handDriven())
  {
    // A driver at the wheel: its controls move it, nothing else does.
    a.motion->step(dt, speedCapOf(id), FOREVER);
    a.status =
        std::abs(a.speed()) >= STILL ? AgentStatus::Moving : AgentStatus::Idle;
    return;
  }

  const TrafficSchedule sched = m_traffic.scheduleOf(id);
  a.why = a.standing() ? TrafficSchedule::Why::None : sched.why;

  if (a.want != AgentWant::None)
  {
    standToPlan(id, a, sched, dt);
    a.status = statusOf(a);
    return;
  }

  if (a.standing())
  {
    a.status = statusOf(a);
    return;
  }

  const bool mayMoveOff = noteHolds(id, a, sched, dt);

  if (a.wayTouched)
    meetChange(id, a, sched, dt);
  else if (sched.why == TrafficSchedule::Why::Solid)
    meetSolid(id, a, sched, dt);
  else if (sched.inTheWay && !a.toWaitSpot && mayMoveOff)
    moveOff(id, a, sched, dt);
  else
    driveOn(id, a, sched, dt);

  a.status = statusOf(a);
}

void Fleet::driveOn(AgentId id,
                    NavAgentState& a,
                    const TrafficSchedule& sched,
                    float dt)
{
  float cap = FOREVER;

  for (const AgentGoal& g : a.goals)
    cap = std::min(cap, g.speedCap);

  cap = std::min(cap, speedCapOf(id));
  // Easing off to reach its stop as the crossing there clears.
  cap = std::min(cap, sched.easeTo);
  a.stopAt = sched.stopAt;

  if (sched.why != TrafficSchedule::Why::None && std::abs(a.speed()) < STILL)
    a.counters.heldSeconds += dt;

  const AgentMotion::Step st = a.motion->step(dt, cap, sched.stopAt);

  if (st.hardStopFrom > 0.0f)
  {
    ++a.counters.hardStops;
    a.counters.hardestStop = std::max(a.counters.hardestStop, st.hardStopFrom);
  }

  if (st.done)
    reachEnd(id, a);
}

void Fleet::follow(NavAgentState& a,
                   std::shared_ptr<const AgentPath> path,
                   float speed)
{
  a.pose = a.where();
  a.hitch = a.hitchNow();
  a.motion->setPath(std::move(path), speed);
  ++a.pathId;
  a.stopAt = FOREVER;
  a.done = !a.hasPath();
  a.wayTouched = false;
}

void Fleet::meetChange(AgentId id,
                       NavAgentState& a,
                       const TrafficSchedule& sched,
                       float dt)
{
  if (std::abs(a.speed()) >= STILL)
  {
    brake(a, dt, sched.stopAt);
    return;
  }

  ++a.counters.roundSolid;
  a.wayTouched = false;
  stand(a);

  if (!a.gameLed())
  {
    ask(id, a, AgentWant::Trip);
    return;
  }

  a.replanning = true;
  event(AgentEvent::Kind::NeedsPlan, id, a.request);
}

void Fleet::meetSolid(AgentId id,
                      NavAgentState& a,
                      const TrafficSchedule& sched,
                      float dt)
{
  // A static obstacle on its way, stopped there after this path was planned
  // or stuck in the way: planned round at once, braking to a stand short of
  // it meanwhile. It stands first, then plans, or its game plans.
  if (std::abs(a.speed()) >= STILL)
  {
    brake(a, dt, sched.stopAt);
    return;
  }

  if (!a.gameLed())
  {
    ++a.counters.roundSolid;
    a.forTraffic = true;
    stand(a);
    ask(id, a, AgentWant::Trip);
    return;
  }

  // The way it was handed back for already, back the same from its game for
  // the same one: no use planning it again. It stands short of that one,
  // waiting for it to move; logged once.
  const AgentPath* p = a.motion->path();
  const Pose2 end = p ? p->samples.back().pose : a.where();
  const float length = p ? p->length() : 0.0f;

  if (p && a.solidBy == sched.by &&
      glm::distance(end.position, a.solidEnd.position) <
          m_settings.sameEndDistance &&
      std::abs(math::wrapAngle(end.heading - a.solidEnd.heading)) <
          m_settings.sameEndHeading &&
      std::abs(length - a.solidLength) < m_settings.sameLength)
  {
    if (!a.solidHeld)
    {
      a.solidHeld = true;
      LOG_INFO("Navigation: " + nameOf(id) +
               "'s way planned again still runs into " + nameOf(sched.by) +
               " (a static obstacle): standing short of it till it moves");
    }

    brake(a, dt, sched.stopAt);
    return;
  }

  a.solidBy = sched.by;
  a.solidEnd = end;
  a.solidLength = length;
  a.solidHeld = false;
  ++a.counters.roundSolid;
  stand(a);
  a.replanning = true;
  event(AgentEvent::Kind::NeedsPlan, id, a.request, sched.by);
}

void Fleet::moveOff(AgentId id,
                    NavAgentState& a,
                    const TrafficSchedule& sched,
                    float dt)
{
  // In a higher one's way with nowhere clear on its path: to a wait spot.
  a.waitFrom = sched.by;
  ++a.counters.waitSpots;

  if (a.waitingFor != sched.by)
    event(AgentEvent::Kind::Yielding, id, a.request, sched.by);

  a.waitingFor = sched.by;
  a.holdGoneFor = 0.0f;
  a.forTraffic = true;
  a.toWaitSpot = true;
  avoidNone(a);
  ask(id, a, AgentWant::WaitSpot);
  // It stands, then plans.
  brake(a, dt, sched.stopAt);
}

bool Fleet::noteHolds(AgentId id,
                      NavAgentState& a,
                      const TrafficSchedule& sched,
                      float dt)
{
  using Why = TrafficSchedule::Why;
  // Standing for a higher reservation or a zone, or held by the body of
  // the one it already waits for: it waits for that one.
  const bool waits = sched.why == Why::Reserved || sched.why == Why::Zone ||
                     (sched.why == Why::Body && sched.by == a.waitingFor);
  const AgentId holder = waits ? sched.by : 0;

  // A hold that's gone ends its wait only once it has stayed gone for
  // resumeAfter: a reservation flickering at its edge as the one it waits
  // for leaves is one wait, not many.
  if (holder)
  {
    a.holdGoneFor = 0.0f;

    if (holder != a.waitingFor)
      event(AgentEvent::Kind::Yielding, id, a.request, holder);

    a.waitingFor = holder;
  }
  else if (a.waitingFor)
  {
    a.holdGoneFor += dt;

    if (a.holdGoneFor >= m_settings.resumeAfter)
    {
      event(AgentEvent::Kind::Resumed, id, a.request, a.waitingFor);
      a.waitingFor = 0;
      a.holdGoneFor = 0.0f;
    }
  }

  // Whether it can move off as its claim told traffic this frame. The resets
  // below count from its next claim: otherwise one held by it, sent to a wait
  // spot as it couldn't, would be sent off at the same time as it.
  const bool mayMoveOff = canMoveOff(id, a);

  if (std::abs(a.speed()) >= STILL)
  {
    // On its way again: a new meeting's handed back afresh, and it's out of
    // the way after all.
    a.solidBy = 0;
    a.stuck = false;
  }

  // No wait spot found off the way of the one it was in the way of: not
  // looked for again while that one still holds it, however it creeps on to
  // its stop, as it stands and a deadlock it's in is broken. It's looked for
  // again once it's held by another or by nobody.
  if (!a.toWaitSpot && (sched.why == Why::None || sched.by != a.waitFrom))
    a.yieldFailed = false;

  // Gave way in a deadlock: back to its own rank once it's on its way, free
  // of those it gave way to, as they've gone through.
  if (!a.deferTo.empty())
  {
    a.deferredFor += dt;
    const bool heldByThem =
        sched.why != Why::None &&
        std::find(a.deferTo.begin(), a.deferTo.end(), sched.by) !=
            a.deferTo.end();

    if ((!a.toWaitSpot && std::abs(a.speed()) >= STILL && !heldByThem) ||
        a.deferredFor > m_settings.deferAtMost)
      a.deferTo.clear();
  }

  return mayMoveOff;
}

void Fleet::reachEnd(AgentId id, NavAgentState& a)
{
  a.done = true;

  if (a.toWaitSpot)
  {
    // Off the higher ones' way: its way on planned from here, or handed back
    // to its game, held there by the reservations till they've passed.
    a.toWaitSpot = false;
    a.forTraffic = true;
    a.yieldTo.clear();
    a.yieldFailed = false;

    if (!a.gameLed())
    {
      ask(id, a, AgentWant::Trip);
      return;
    }

    a.replanning = true;
    event(AgentEvent::Kind::NeedsPlan, id, a.request, a.waitFrom);
    return;
  }

  if (a.blockedAtEnd)
  {
    a.blockedAtEnd = false;
    a.blocked = true;
    event(AgentEvent::Kind::Blocked, id, a.request, 0, a.blockers);
    return;
  }

  if (!a.onTrip)
    return;

  a.onTrip = false;
  a.arrived = true;

  if (a.waitingFor)
    event(AgentEvent::Kind::Resumed, id, a.request, a.waitingFor);

  a.waitingFor = 0;
  event(AgentEvent::Kind::Arrived, id, a.request);
}

void Fleet::recheck(NavAgentState& a)
{
  const std::shared_ptr<const CostmapSnapshot>& map = m_world.map;

  if (!map || a.pathMap == map)
    return;

  const AgentPath* path = a.motion->path();

  // With no way of its own left to drive, or about to be planned anew over
  // this costmap, there's nothing to check.
  if (!path || path->samples.empty() || a.done || a.wayTouched ||
      a.motion->handDriven() || a.want != AgentWant::None)
  {
    a.pathMap = map;
    return;
  }

  // A pose counts as touching only by what it didn't touch over the costmap
  // the way was known clear over: what it was meant to meet, such as what it
  // backs onto, or stood in at its start, isn't news.
  const World now{.map = map, .state = m_state};
  World before = now;
  before.map = a.pathMap;
  const uint64_t since = a.pathMap ? a.pathMap->revision() : 0;
  const int mode = a.goals.empty() ? 0 : a.goals.front().mode;
  const std::vector<AgentPath::Sample>& p = path->samples;
  float next = 0.0f;

  for (std::size_t k = std::min(a.motion->index(), p.size() - 1); k < p.size();
       ++k)
  {
    if (p[k].s < next && k + 1 < p.size())
      continue;

    next = p[k].s + m_settings.recheckEvery;
    m_recheckFeet.clear();
    a.kind->footprintInto(a.spec, p[k].pose, p[k].hitch, m_recheckFeet);
    Rect area = boundsOf(m_recheckFeet);
    area.lo -= glm::vec2(CONTACT_TOLERANCE);
    area.hi += glm::vec2(CONTACT_TOLERANCE);

    if (a.pathMap && !map->changedSince(since, area))
      continue;

    const StandAsk ask{.hitch = p[k].hitch, .mode = mode, .others = false};
    const std::optional<Hit> hit =
        a.kind->standHit(a.spec, now, p[k].pose, ask);

    if (!hit)
      continue;

    const std::optional<Hit> was =
        before.map ? a.kind->standHit(a.spec, before, p[k].pose, ask)
                   : std::nullopt;

    if (was && was->id == hit->id && was->part == hit->part)
      continue;

    a.wayTouched = true;
    break;
  }

  a.pathMap = map;
}

void Fleet::stand(NavAgentState& a)
{
  a.pose = a.where();
  a.hitch = a.hitchNow();
  a.motion->setPath(nullptr, 0.0f);
  ++a.pathId;
  a.stopAt = FOREVER;
  a.done = true;
}

void Fleet::standToPlan(AgentId id,
                        NavAgentState& a,
                        const TrafficSchedule& sched,
                        float dt)
{
  // Stand first, then plan from there: never on past where traffic has it
  // stand. With no world yet, or one that still has what it took on as a
  // solid, it waits for one.
  if (!a.standing() && std::abs(a.speed()) >= STILL)
  {
    brake(a, dt, sched.stopAt);
    return;
  }

  if (m_world.map && !a.worldAwaited)
    submit(id, a);
}

AgentStatus Fleet::statusOf(const NavAgentState& a)
{
  if (a.blocked)
    return AgentStatus::Blocked;

  if (a.arrived)
    return AgentStatus::Arrived;

  if (a.toWaitSpot)
    return AgentStatus::Yielding;

  if (a.standing())
    return a.want != AgentWant::None || a.job ? AgentStatus::Planning
                                              : AgentStatus::Idle;

  return a.waitingFor ? AgentStatus::Yielding : AgentStatus::Moving;
}

} // namespace sfs::nav
