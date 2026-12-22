#include "engine/core/logger/logger.h"
#include "engine/runtime/navigation/agentEvent.h"
#include "engine/runtime/navigation/agentId.h"
#include "engine/runtime/navigation/agentKind.h"
#include "engine/runtime/navigation/agentState.h"
#include "engine/runtime/navigation/fleet.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/traffic.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace sfs::nav
{

void Fleet::breakDeadlocks(float dt, const Traffic::WaitGraph& waits)
{
  m_clock += dt;
  // Whom it waits on; 0 for nobody.
  const auto waitsOn = [&](AgentId id) -> AgentId
  {
    const auto it = std::lower_bound(waits.begin(),
                                     waits.end(),
                                     id,
                                     [](const std::pair<AgentId, AgentId>& w,
                                        AgentId x) { return w.first < x; });
    return it != waits.end() && it->first == id ? it->second : 0;
  };
  const auto planningWaitSpot = [](const NavAgentState& a)
  {
    return a.want == AgentWant::WaitSpot ||
           (a.job && a.jobFor == AgentWant::WaitSpot);
  };
  const auto names = [&](const std::vector<AgentId>& ids)
  {
    std::string out;

    for (const AgentId m : ids)
      out += (out.empty() ? "" : ", ") + nameOf(m);

    return out;
  };

  // Broken: none of its members waits on another of them any more, and none
  // is planning its way out.
  for (auto it = m_deadlocks.begin(); it != m_deadlocks.end();)
  {
    bool on = false;

    for (const AgentId m : it->members)
    {
      const AgentId w = waitsOn(m);

      if (w && std::find(it->members.begin(), it->members.end(), w) !=
                   it->members.end())
        on = true;

      if (const NavAgentState* a = stateOf(m); a && planningWaitSpot(*a))
        on = true;
    }

    if (on)
    {
      ++it;
      continue;
    }

    const float took = static_cast<float>(m_clock - it->since);
    ++m_deadlockStats.broken;
    m_deadlockStats.longest = std::max(m_deadlockStats.longest, took);
    char text[120];
    std::snprintf(text, sizeof(text), " broken %.1f s after they stood", took);
    LOG_INFO("Navigation: deadlock of " + names(it->members) + text +
             (it->yielder ? " (" + nameOf(it->yielder) + " gave way)"
                          : std::string()));

    for (const AgentId m : it->members)
      if (NavAgentState* a = stateOf(m))
        a->yieldFailed = false;

    it = m_deadlocks.erase(it);
  }

  // Found: the deadlock it's part of, sharing members, or a new one.
  const auto record = [&](const std::vector<AgentId>& members,
                          float stood,
                          const char* what) -> Deadlock&
  {
    for (Deadlock& d : m_deadlocks)
      for (const AgentId m : members)
        if (std::find(d.members.begin(), d.members.end(), m) != d.members.end())
        {
          for (const AgentId n : members)
            if (std::find(d.members.begin(), d.members.end(), n) ==
                d.members.end())
              d.members.push_back(n);

          return d;
        }

    Deadlock d;
    d.members = members;
    d.since = m_clock - stood;
    ++m_deadlockStats.found;
    std::string text;

    for (const AgentId m : members)
      text += (text.empty() ? "" : "; ") + describe(m);

    char stoodText[80];
    std::snprintf(stoodText, sizeof(stoodText), ", stood %.1f s", stood);
    LOG_INFO(std::string("Navigation: deadlock (") + what + "): " + text +
             stoodText);
    m_deadlocks.push_back(std::move(d));
    return m_deadlocks.back();
  };

  // Those and every one whose wait chain leads to them: the queue behind.
  const auto feeding = [&](std::vector<AgentId> group)
  {
    for (bool grew = true; grew;)
    {
      grew = false;

      for (const auto& [id, on] : waits)
        if (std::find(group.begin(), group.end(), on) != group.end() &&
            std::find(group.begin(), group.end(), id) == group.end())
        {
          group.push_back(id);
          grew = true;
        }
    }

    return group;
  };

  // Cycles: each held still by the next, all of them deadlockAfter.
  for (const std::vector<AgentId>& cycle : Traffic::cycles(waits))
  {
    float stood = FOREVER;

    for (const AgentId m : cycle)
      if (const NavAgentState* a = stateOf(m))
        stood = std::min(stood, a->waitedFor);

    if (stood < m_settings.deadlockAfter)
      continue;

    const std::vector<AgentId> group = feeding(cycle);
    resolveCycle(
        record(group, stood, "each waiting on the next"), cycle, group);
  }

  // Chains ending in one standing with no path to drive that isn't moving
  // off, its own plan or its game's long in coming: it never moves for them.
  for (const auto& [id, on] : waits)
  {
    // Not the chain's end.
    if (waitsOn(on))
      continue;

    const NavAgentState* w = stateOf(id);
    const NavAgentState* b = stateOf(on);

    if (!w || !b ||
        w->waitedFor < m_settings.parkedForGood * m_settings.parkedAfter ||
        b->standingFor < m_settings.parkedForGood * m_settings.parkedAfter ||
        !b->standing() || std::abs(b->speed()) >= STILL ||
        obstacle(*b, speedCapOf(on)) || b->motion->handDriven())
      continue;

    const std::vector<AgentId> group = feeding({on});
    resolveChain(record(group, w->waitedFor, "waiting on one not moving"),
                 id,
                 on,
                 group);
  }
}

bool Fleet::canMoveOff(AgentId id, const NavAgentState& a) const
{
  return !a.stuck && !a.yieldFailed && speedCapOf(id) > 0.0f;
}

void Fleet::resolveChain(Deadlock& d,
                         AgentId waiter,
                         AgentId end,
                         const std::vector<AgentId>& group)
{
  NavAgentState& b = *stateOf(end);

  // On its way out.
  if (b.want == AgentWant::WaitSpot ||
      (b.job && b.jobFor == AgentWant::WaitSpot) || b.toWaitSpot)
    return;

  // Lower: it moves off to a wait spot clear of the waiter's way, but not
  // while its game plans its way, as that path is coming from where it
  // stands.
  if (m_traffic.ranksAbove(waiter, end) && !b.gamePlanning && !b.yieldFailed &&
      !b.stuck &&
      yieldFor(end, b, std::vector<AgentId>(group.begin() + 1, group.end())))
  {
    d.yielder = end;
    LOG_INFO("Navigation: deadlock: " + nameOf(end) + " yields to " +
             nameOf(waiter) + ", to a wait spot clear of its way");
    return;
  }

  // Otherwise it's a static obstacle for now: the waiter plans round it.
  if (!b.stuck)
  {
    b.stuck = true;
    LOG_INFO("Navigation: deadlock: " + nameOf(end) +
             " isn't moving off: a static obstacle " + nameOf(waiter) +
             " plans round");
  }
}

void Fleet::resolveCycle(Deadlock& d,
                         const std::vector<AgentId>& cycle,
                         const std::vector<AgentId>& group)
{
  // A way out under way: its wait spot being planned.
  for (const AgentId m : cycle)
  {
    const NavAgentState& a = *stateOf(m);

    if (a.want == AgentWant::WaitSpot ||
        (a.job && a.jobFor == AgentWant::WaitSpot))
      return;
  }

  // One on its way to a wait spot but held on it: that way out failed.
  for (const AgentId m : cycle)
    if (NavAgentState& a = *stateOf(m); a.toWaitSpot)
      a.yieldFailed = true;

  // The lowest ranked yields, one at a time; failing that, the next.
  std::vector<AgentId> order = cycle;
  std::sort(order.begin(),
            order.end(),
            [&](AgentId x, AgentId y) { return m_traffic.ranksAbove(y, x); });

  for (const AgentId y : order)
  {
    NavAgentState& a = *stateOf(y);

    if (a.yieldFailed || a.stuck)
      continue;

    // Clear of all of them: the cycle and any queued behind it.
    std::vector<AgentId> others;

    for (const AgentId m : group)
      if (m != y)
        others.push_back(m);

    if (yieldFor(y, a, others))
    {
      d.yielder = y;
      LOG_INFO("Navigation: deadlock: " + nameOf(y) +
               " yields (the lowest ranked that can), to a wait spot clear "
               "of the others' ways");
      return;
    }
  }

  // Nobody can: the lowest stands for good, a static obstacle the others
  // plan round.
  // Logged once: the same ones forming it again, as a member is planned again
  // taking the others as they stand, isn't news; the others carry on round
  // the one that stands.
  NavAgentState& lowest = *stateOf(order.front());

  if (!lowest.stuck)
  {
    lowest.stuck = true;
    std::vector<AgentId> members = cycle;
    std::sort(members.begin(), members.end());
    std::erase_if(m_hopeless,
                  [&](const auto& h)
                  { return m_clock - h.second > m_settings.hopelessFor; });
    const bool known =
        std::any_of(m_hopeless.begin(),
                    m_hopeless.end(),
                    [&](const auto& h) { return h.first == members; });

    if (!known)
    {
      m_hopeless.emplace_back(members, m_clock);
      LOG_WARN("Navigation: deadlock: nobody in it can get out of the way: " +
               nameOf(order.front()) +
               " stands for good, the others planned round it");
    }
  }
}

bool Fleet::yieldFor(AgentId id,
                     NavAgentState& a,
                     const std::vector<AgentId>& members)
{
  if (a.motion->handDriven() || speedCapOf(id) <= 0.0f || !m_world.map)
    return false;

  AgentId from = m_traffic.waitsOn(id);

  if (!from || std::find(members.begin(), members.end(), from) == members.end())
    from = members.front();

  a.yieldTo = members;
  a.deferTo = members;
  a.deferredFor = 0.0f;
  a.waitFrom = from;
  ++a.counters.waitSpots;
  ++a.counters.deadlockYields;

  if (a.waitingFor != from)
    event(AgentEvent::Kind::Yielding, id, a.request, from);

  a.waitingFor = from;
  a.holdGoneFor = 0.0f;
  a.forTraffic = true;
  a.toWaitSpot = true;
  avoidNone(a);
  ask(id, a, AgentWant::WaitSpot);
  return true;
}

} // namespace sfs::nav
