#include "engine/runtime/navigation/traffic.h"

#include "engine/core/components/navAgentComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/logger/logger.h"
#include "engine/runtime/navigation/agentId.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/trafficState.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/vector_relational.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace sfs::nav
{

namespace
{
using Why = TrafficSchedule::Why;
} // namespace

Traffic::Traffic(Registry& registry) : Traffic(registry, Settings{}) {}

Traffic::Traffic(Registry& registry, Settings settings)
    : m_registry(registry), m_settings(settings)
{
}

std::span<const Footprint> Traffic::bodyOf(AgentId id) const
{
  const NavTrafficState* const it = stateOf(id);
  return !it ? std::span<const Footprint>() : it->claim.body;
}

TrafficClaim& Traffic::claim(AgentId id)
{
  if (NavTrafficState* state = stateOf(id))
    return state->claim;

  const Entity entity = m_registry.getEntity(id);

  if (!entity.isValid())
  {
    LOG_ERROR("Traffic: no living entity " + std::to_string(id) +
              " for a claim: it claims nothing");
    m_lostClaim = TrafficClaim{};
    return m_lostClaim;
  }

  entity.addComponent<NavTrafficState>();
  return entity.getComponent<NavTrafficState>()->claim;
}

std::vector<Footprint> Traffic::claimed(AgentId id) const
{
  std::vector<Footprint> out;
  const NavTrafficState* const it = stateOf(id);

  if (!it)
    return out;

  const TrafficClaim& c = it->claim;
  out = c.body;

  for (const TrafficSample& t : c.ahead)
    out.insert(out.end(), t.boxes.begin(), t.boxes.end());

  out.insert(out.end(), c.way.begin(), c.way.end());
  return out;
}

Traffic::Crossing
Traffic::crossing(AgentId id, TrafficClaim& way, bool onTheWay)
{
  for (TrafficSample& t : way.ahead)
    t.bounds = boundsOf(t.boxes);

  m_crossing.clear();

  for (const auto [entity, h] : agents())
  {
    const AgentId oid = entity.getId();

    if (oid == id || cooperating(id, oid) || !ranksAbove(oid, id) ||
        h.claim.solid)
      continue;

    m_crossing.push_back({.agent = &h,
                          .hereOnly = inStretchAhead(way, h.claim),
                          .id = oid,
                          .out = wayOut(way, oid, h.claim)});
  }

  // Clear of them all, the narrow ground others hold, and not a no-wait
  // place: it may stand there and wait.
  const auto clear = [&](const std::vector<Footprint>& boxes)
  {
    if (boxes.empty() || inNoWait(boxes, m_noWait))
      return false;

    for (const Above& h : m_crossing)
      if (inGround(boxes, h.agent->claim))
        return false;

    for (const auto [entity, o] : agents())
    {
      const AgentId oid = entity.getId();

      if (oid == id || cooperating(id, oid))
        continue;

      for (std::size_t i = 0; i < o.held.areas.size(); ++i)
        if (footprintsMeet(boxes, o.held.area(i)))
          return false;
    }

    return true;
  };
  // One standing for another's body, zone or reservation comes on only
  // once that one's gone: its reservation as it stands now, up to its stop.
  // One on its way, or standing for this one, goes on once this one's out of
  // its way: its reservation is all of it, as planned.
  const auto meetsAbove = [&](const TrafficSample& s, const Above& h)
  {
    const TrafficSchedule& hs = h.agent->schedule;
    return hs.why != Why::None && hs.by != id &&
                   std::isfinite(h.agent->reservedTo)
               ? meets(s, *h.agent, true, h.hereOnly)
               : meetsPlanned(s, h.agent->claim, h.hereOnly);
  };

  for (std::size_t i = 0; i < way.ahead.size(); ++i)
    for (const Above& h : m_crossing)
    {
      if (i < h.out || !meetsAbove(way.ahead[i], h))
        continue;

      for (std::size_t j = i; j-- > 0;)
        if ((onTheWay || j == 0) && clear(way.ahead[j].boxes))
          return {};

      return {static_cast<int>(i), h.id};
    }

  return {};
}

std::vector<std::vector<AgentId>> Traffic::cycles(const WaitGraph& waitsOn)
{
  // Each waits on at most one: follow each chain; a chain coming back on
  // itself is a cycle, found once, from its lowest id. Each waiter is marked
  // as it's followed: on the chain now, or followed already.
  enum : char
  {
    UNSEEN,
    ON_CHAIN,
    FOLLOWED,
  };

  thread_local std::vector<char> seen;
  thread_local std::vector<std::size_t> chain;
  std::vector<std::vector<AgentId>> out;
  const std::size_t n = waitsOn.size();
  seen.assign(n, UNSEEN);
  const auto indexOf = [&](AgentId id)
  {
    const auto it = std::lower_bound(waitsOn.begin(),
                                     waitsOn.end(),
                                     id,
                                     [](const std::pair<AgentId, AgentId>& w,
                                        AgentId x) { return w.first < x; });
    return it != waitsOn.end() && it->first == id
               ? static_cast<std::size_t>(it - waitsOn.begin())
               : n;
  };

  for (std::size_t start = 0; start < n; ++start)
  {
    if (seen[start] != UNSEEN)
      continue;

    chain.clear();
    std::size_t cur = start;

    while (cur < n && seen[cur] == UNSEEN)
    {
      seen[cur] = ON_CHAIN;
      chain.push_back(cur);
      const AgentId next = waitsOn[cur].second;
      cur = next ? indexOf(next) : n;
    }

    // Back on this chain: a cycle. Joining a chain already followed isn't.
    if (cur < n && seen[cur] == ON_CHAIN)
    {
      const auto from = std::find(chain.begin(), chain.end(), cur);
      std::vector<AgentId> cycle;
      cycle.reserve(static_cast<std::size_t>(chain.end() - from));

      for (auto it = from; it != chain.end(); ++it)
        cycle.push_back(waitsOn[*it].first);

      const auto lowest = std::min_element(cycle.begin(), cycle.end());
      std::rotate(cycle.begin(), lowest, cycle.end());

      if (cycle.size() >= 2)
        out.push_back(std::move(cycle));
    }

    for (const std::size_t i : chain)
      seen[i] = FOLLOWED;
  }

  return out;
}

std::vector<Footprint>
Traffic::heldBesides(AgentId id, const std::vector<Footprint>& in) const
{
  std::vector<Footprint> out;

  for (const auto [entity, o] : agents())
  {
    const AgentId oid = entity.getId();

    if (oid == id || cooperating(id, oid))
      continue;

    for (std::size_t i = 0; i < o.held.areas.size(); ++i)
    {
      const std::span<const Footprint> area = o.held.area(i);

      if (in.empty() || !footprintsMeet(in, area))
        out.insert(out.end(), area.begin(), area.end());
    }
  }

  return out;
}

bool Traffic::holdsZone(AgentId id) const
{
  const NavTrafficState* const it = stateOf(id);
  return it != nullptr && !it->held.areas.empty();
}

bool Traffic::ranksAbove(AgentId a, AgentId b) const
{
  const NavTrafficState* const x = stateOf(a);
  const NavTrafficState* const y = stateOf(b);

  if (!x || !y)
    return x != nullptr;

  const int pa = x->claim.priority;
  const int pb = y->claim.priority;
  return pa != pb ? pa > pb : a < b;
}

void Traffic::remove(AgentId id)
{
  if (const Entity entity = m_registry.getEntity(id); entity.isValid())
    entity.removeComponent<NavTrafficState>();
}

// A wait spot is clear of all the way each higher one has yet to go, not
// just up to where it stands for now: never where one's still to come, its
// goal included.
std::vector<Footprint> Traffic::reservedAbove(AgentId id) const
{
  std::vector<Footprint> out;

  for (const auto [entity, h] : agents())
  {
    const AgentId oid = entity.getId();

    if (oid == id || cooperating(id, oid))
      continue;

    out.insert(out.end(), h.held.boxes.begin(), h.held.boxes.end());

    if (!ranksAbove(oid, id) || h.claim.solid)
      continue;

    out.insert(out.end(), h.claim.body.begin(), h.claim.body.end());

    if (h.claim.standing)
      continue;

    for (const TrafficSample& t : h.claim.ahead)
      out.insert(out.end(), t.boxes.begin(), t.boxes.end());

    out.insert(out.end(), h.claim.way.begin(), h.claim.way.end());
  }

  return out;
}

void Traffic::schedule()
{
  m_order.clear();

  for (auto [entity, a] : agents())
  {
    m_order.push_back(entity.getId());

    for (TrafficSample& t : a.claim.ahead)
      t.bounds = boundsOf(t.boxes);
  }

  std::sort(m_order.begin(),
            m_order.end(),
            [&](AgentId a, AgentId b) { return ranksAbove(a, b); });
  // Who's on its way out of whose way, this frame: each pair whose
  // grounds' bounds meet.
  m_wayOut.clear();
  m_bounds.resize(m_order.size());

  for (std::size_t k = 0; k < m_order.size(); ++k)
  {
    const TrafficClaim& c = stateOf(m_order[k])->claim;
    Rect& bounds = m_bounds[k];
    bounds = boundsOf(c.body);

    for (const TrafficSample& t : c.ahead)
    {
      bounds.lo = glm::min(bounds.lo, t.bounds.lo);
      bounds.hi = glm::max(bounds.hi, t.bounds.hi);
    }

    const Rect way = boundsOf(c.way);
    bounds.lo = glm::min(bounds.lo, way.lo);
    bounds.hi = glm::max(bounds.hi, way.hi);
  }

  for (std::size_t lo = 0; lo < m_order.size(); ++lo)
    for (std::size_t hi = 0; hi < lo; ++hi)
    {
      const AgentId o = m_order[lo];
      const AgentId h = m_order[hi];

      if (cooperating(o, h) || stateOf(h)->claim.solid ||
          !footprintBoundsNear(m_bounds[lo], m_bounds[hi], m_settings.margin))
        continue;

      if (const std::size_t n = wayOut(stateOf(o)->claim, h, stateOf(h)->claim))
        m_wayOut.push_back({.higher = h, .lower = o, .samples = n});
    }

  std::sort(m_wayOut.begin(), m_wayOut.end());
  m_above.clear();

  for (const AgentId id : m_order)
  {
    NavTrafficState& a = *stateOf(id);
    scheduleOne(id, a, m_above);
    // It reserves only up to where it will stand.
    a.reservedTo = a.schedule.why == Why::None ? FOREVER : a.schedule.stopAt;
    m_above.push_back(id);
  }
}

TrafficSchedule Traffic::scheduleOf(AgentId id) const
{
  const NavTrafficState* const it = stateOf(id);
  return !it ? TrafficSchedule{} : it->schedule;
}

AgentId Traffic::waitsOn(AgentId id) const
{
  const NavTrafficState* const it = stateOf(id);

  if (!it)
    return 0;

  const NavTrafficState& a = *it;
  const TrafficSchedule& sc = a.schedule;

  if (a.claim.standing || !a.claim.still || !sc.by || !has(sc.by))
    return 0;

  if (sc.why != Why::Reserved && sc.why != Why::Zone && sc.why != Why::Body)
    return 0;

  return sc.stopAt <= a.claim.s + m_settings.atStop || sc.inTheWay ? sc.by : 0;
}

// One standing still, or a static obstacle, is passed as close as its exact
// boxes allow: planners keep clear of it already. One not moving too: a wait
// spot planned right past it is never stood short of.
float Traffic::bodyMargin(const TrafficClaim& c) const
{
  return c.standing || c.solid || c.still ? CONTACT_TOLERANCE
                                          : m_settings.margin;
}

float Traffic::clearIn(AgentId id,
                       const TrafficClaim& c,
                       std::size_t first,
                       const std::vector<AgentId>& above) const
{
  float clear = 0.0f;

  for (const AgentId hid : above)
  {
    const NavTrafficState& h = *stateOf(hid);
    const TrafficClaim& hc = h.claim;

    if (cooperating(id, hid) || hc.solid)
      continue;

    bool met = false;

    for (std::size_t j = first; j < c.ahead.size() && !met; ++j)
      met = meets(c.ahead[j], h);

    if (!met)
      continue;

    // One that will stand on its way, at its stop or for good, or whose way
    // meets ours past its timed seconds: no telling when it's clear.
    if (hc.standing || hc.still || hc.ahead.empty() ||
        std::isfinite(h.reservedTo))
      return FOREVER;

    for (std::size_t j = first; j < c.ahead.size(); ++j)
    {
      const TrafficSample& s = c.ahead[j];

      if (footprintsMeet(s.boxes, hc.way, m_settings.margin))
        return FOREVER;

      if (footprintsMeet(s.boxes, hc.body, bodyMargin(hc)))
        clear = std::max(clear, hc.ahead.front().exit + m_settings.timeSlack);

      for (const TrafficSample& t : hc.ahead)
        if (footprintsMeet(
                s.bounds, s.boxes, t.bounds, t.boxes, m_settings.margin))
          clear = std::max(clear, t.exit + m_settings.timeSlack);
    }
  }

  return clear;
}

bool Traffic::clearOfAbove(AgentId id,
                           const std::vector<Footprint>& boxes,
                           AgentId meeting) const
{
  const Rect bounds = boundsOf(boxes);

  for (const auto [entity, h] : agents())
  {
    const AgentId oid = entity.getId();

    if (oid == id || cooperating(id, oid))
      continue;

    for (std::size_t i = 0; i < h.held.areas.size(); ++i)
      if (footprintsMeet(boxes, h.held.area(i)))
        return false;

    if (!ranksAbove(oid, id) || h.claim.solid)
      continue;

    if (footprintsMeet(boxes, h.claim.body, m_settings.margin))
      return false;

    if (h.claim.standing)
      continue;

    for (const TrafficSample& t : h.claim.ahead)
      if (t.s <= h.reservedTo &&
          footprintsMeet(bounds, boxes, t.bounds, t.boxes, m_settings.margin))
        return false;

    if (oid == meeting && footprintsMeet(boxes, h.claim.way, m_settings.margin))
      return false;
  }

  return true;
}

bool Traffic::cooperating(AgentId a, AgentId b) const
{
  const Entity x = m_registry.getEntity(a);
  const Entity y = m_registry.getEntity(b);
  return x.isValid() && y.isValid() &&
         (x.target<NavPairedWith>() == y || y.target<NavPairedWith>() == x);
}

// Standing still touching the body of one standing still too, its way
// starting in that touch: its way out isn't held by that body over its
// escape reach, only past it, as the planner lets any way out of a touch off
// within that reach of its start. A way that only came into the touch,
// standing at once there, isn't let off: it would drive on deeper. One moving
// never is, as it's passed at the moving margin.
bool Traffic::escaping(const TrafficClaim& c, const TrafficClaim& o) const
{
  return c.still && (o.standing || o.solid || o.still) &&
         footprintsMeet(c.body, o.body, CONTACT_TOLERANCE) &&
         footprintsMeet(c.start, o.body, CONTACT_TOLERANCE);
}

Traffic::Meeting Traffic::firstMeeting(AgentId id,
                                       const TrafficClaim& c,
                                       const std::vector<AgentId>& above) const
{
  // The first sample any of them meets; at the same sample, the one ranked
  // highest. One that stands for its body, or for the narrow place it holds,
  // doesn't count: that one waits for it to go on, so it goes first.
  Meeting m{.by = 0, .first = c.ahead.size()};

  for (const AgentId h : above)
  {
    const NavTrafficState& ha = *stateOf(h);

    if (cooperating(id, h) || ha.claim.solid || waitsFor(ha, id) ||
        wayOutOf(id, h))
      continue;

    const bool escapes = escaping(c, ha.claim);
    const bool hereOnly = inStretchAhead(c, ha.claim);

    for (std::size_t i = 0; i < m.first; ++i)
      if (meets(c.ahead[i],
                ha,
                !(escapes && c.ahead[i].s <= c.escapeReach),
                hereOnly))
      {
        m.first = i;
        m.by = h;
        break;
      }
  }

  return m;
}

void Traffic::hold(HeldGround& held,
                   std::span<const Footprint> area,
                   float from)
{
  held.areas.push_back(
      {.count = area.size(), .first = held.boxes.size(), .from = from});
  held.boxes.insert(held.boxes.end(), area.begin(), area.end());
}

// Its narrow ground: what it holds, granted or still under its body, and, in
// order along its way, each narrow stretch it comes to, granted whole while
// nobody keeps ground it overlaps. Zones go by rank as reservations do. One
// ranked below that holds such ground but isn't committed to it yet, its body
// and stopping stretch not in it, gives it up to this one; only one ranked
// above, or one that can't stop short of it, keeps it. A static obstacle
// holds none: it has no way out of the narrow place it stands in, so one
// waiting for it to leave would wait for ever. Its body holds the others, who
// plan round it.
void Traffic::holdZones(AgentId id, NavTrafficState& a)
{
  const TrafficClaim& c = a.claim;

  if (c.solid)
  {
    a.held.areas.clear();
    a.held.boxes.clear();
    return;
  }

  const float reach = c.ahead.empty() ? c.s : c.ahead.back().s;
  const auto keptFrom = [&](const std::vector<Footprint>& area)
  {
    for (const auto [entity, o] : agents())
    {
      const AgentId oid = entity.getId();

      if (oid == id || cooperating(id, oid))
        continue;

      for (std::size_t i = 0; i < o.held.areas.size(); ++i)
        if (footprintsMeet(area, o.held.area(i)) &&
            (ranksAbove(oid, id) ||
             footprintsMeet(o.claim.body, o.held.area(i))))
          return true;
    }

    return false;
  };
  const auto takeFromBelow = [&](const std::vector<Footprint>& area)
  {
    for (auto [entity, o] : agents())
    {
      const AgentId oid = entity.getId();

      if (oid == id || cooperating(id, oid))
        continue;

      for (std::size_t i = o.held.areas.size(); i-- > 0;)
        if (footprintsMeet(area, o.held.area(i)))
          release(o.held, i);
    }
  };
  const auto holds = [](const HeldGround& held, std::span<const Footprint> area)
  {
    for (std::size_t i = 0; i < held.areas.size(); ++i)
      if (footprintsMeet(area, held.area(i)))
        return true;

    return false;
  };
  HeldGround& next = m_heldScratch;
  next.areas.clear();
  next.boxes.clear();

  if (!c.standing)
    for (const TrafficZone& z : c.zones)
    {
      // Reached once its claim comes into the stretch's ground: its body
      // gets there before the point it's on does.
      if (z.area.empty() ||
          (z.from > reach &&
           (c.ahead.empty() || !footprintsMeet(c.ahead.back().boxes, z.area))))
        break;

      if (!holds(a.held, z.area))
      {
        if (keptFrom(z.area))
          break; // it waits for it: entering it is stopped below

        takeFromBelow(z.area);
      }

      hold(next, z.area, footprintsMeet(c.body, z.area) ? -FOREVER : z.from);
    }

  // Still in it: held till it's out.
  for (std::size_t i = 0; i < a.held.areas.size(); ++i)
    if (footprintsMeet(c.body, a.held.area(i)) && !holds(next, a.held.area(i)))
      hold(next, a.held.area(i), -FOREVER);

  std::swap(a.held, next);
}

bool Traffic::inGround(std::span<const Footprint> boxes,
                       const TrafficClaim& h) const
{
  if (footprintsMeet(boxes, h.body, m_settings.margin))
    return true;

  if (h.standing)
    return false;

  const Rect bounds = boundsOf(boxes);

  for (const TrafficSample& t : h.ahead)
    if (footprintsMeet(bounds, boxes, t.bounds, t.boxes, m_settings.margin))
      return true;

  return footprintsMeet(boxes, h.way, m_settings.margin);
}

bool Traffic::inStretchAhead(const TrafficClaim& c, const TrafficClaim& o) const
{
  const std::span<const Footprint> here = c.bodyHere();

  if (here.empty() || o.body.empty() ||
      !footprintsMeet(here, o.stretch(), bodyMargin(o)))
    return false;

  // Going away: the first of its samples past where it is takes its front
  // further from that one's.
  const glm::vec2 apart = here.front().centre - o.body.front().centre;

  for (const TrafficSample& t : c.ahead)
    if (t.s > c.s && !t.boxes.empty())
      return glm::dot(t.boxes.front().centre - here.front().centre, apart) >
             0.0f;

  return false;
}

bool Traffic::meets(const TrafficSample& s,
                    const NavTrafficState& h,
                    bool body,
                    bool hereOnly) const
{
  return meetsUpTo(s, h.claim, h.reservedTo, body, hereOnly);
}

bool Traffic::meetsPlanned(const TrafficSample& s,
                           const TrafficClaim& h,
                           bool hereOnly) const
{
  if (meetsUpTo(s, h, FOREVER, true, hereOnly))
    return true;

  if (h.standing || h.ahead.empty())
    return false;

  // Its way on past its next seconds: there from when they end.
  return s.exit + m_settings.timeSlack >= h.ahead.back().enter &&
         footprintsMeet(s.boxes, h.way, m_settings.margin);
}

// Its reservation: its body, till it moves on or for good while it stands,
// and its next seconds up to where it will stand, each in its time window.
bool Traffic::meetsUpTo(const TrafficSample& s,
                        const TrafficClaim& c,
                        float upTo,
                        bool body,
                        bool hereOnly) const
{
  const bool stands =
      c.standing || c.ahead.empty() || upTo <= c.s + m_settings.atStop;
  const float bodyUntil = stands ? FOREVER : c.ahead.front().exit;
  const std::span<const Footprint> holding =
      hereOnly ? c.bodyHere() : std::span<const Footprint>(c.body);

  if (body && s.enter <= bodyUntil + m_settings.timeSlack &&
      footprintsMeet(s.boxes, holding, bodyMargin(c)))
    return true;

  if (stands)
    return false;

  for (const TrafficSample& t : c.ahead)
  {
    if (t.s > upTo)
      break;

    if (windowsMeet(s, t) &&
        footprintsMeet(s.bounds, s.boxes, t.bounds, t.boxes, m_settings.margin))
      return true;
  }

  return false;
}

void Traffic::release(HeldGround& held, std::size_t i)
{
  const HeldGround::Area gone = held.areas[i];
  const auto begin =
      held.boxes.begin() + static_cast<std::ptrdiff_t>(gone.first);
  held.boxes.erase(begin, begin + static_cast<std::ptrdiff_t>(gone.count));
  held.areas.erase(held.areas.begin() + static_cast<std::ptrdiff_t>(i));

  for (std::size_t k = i; k < held.areas.size(); ++k)
    held.areas[k].first -= gone.count;
}

// Never hold-and-wait: the narrow ground it isn't in yet, beyond where it
// stands, is given up, to be granted again once it can go on to it.
void Traffic::releaseShort(NavTrafficState& a, float stopAt)
{
  for (std::size_t i = a.held.areas.size(); i-- > 0;)
    if (a.held.areas[i].from > stopAt)
      release(a.held, i);
}

void Traffic::scheduleOne(AgentId id,
                          NavTrafficState& a,
                          const std::vector<AgentId>& above)
{
  TrafficSchedule out;
  holdZones(id, a);
  const TrafficClaim& c = a.claim;

  if (c.standing)
  {
    a.schedule = out;
    return;
  }

  // Whose narrow ground it waits for standing in that one's way out.
  AgentId inHoldersWay = 0;

  for (const auto [entity, o] : agents())
  {
    const AgentId oid = entity.getId();

    if (oid == id || cooperating(id, oid))
      continue;

    stopForBody(c, oid, o.claim, out);
    stopForWayOut(id, c, oid, o.claim, out);

    if (stopForZones(c, oid, o, out))
      inHoldersWay = oid;
  }

  const Meeting meeting = firstMeeting(id, c, above);
  bool nowhere = meeting.by && stopForReserved(id, c, meeting, out);

  if (out.why == Why::Zone && out.by == inHoldersWay)
    nowhere = true;

  if (standsInHigherWay(id, c, above, out))
    nowhere = true;

  // Its stop short of a crossing the higher ones will have cleared in time:
  // it eases off to get there as it clears, rather than braking to a stand.
  if (meeting.by && !nowhere && out.why == Why::Reserved &&
      out.by == meeting.by && out.stopAt > c.s + m_settings.atStop)
  {
    const float clear = clearIn(id, c, meeting.first, above);

    if (std::isfinite(clear) && clear > 0.0f)
    {
      const float v = (out.stopAt - c.s) / clear;

      if (v >= m_settings.easeLeast)
        out.easeTo = v;
    }
  }

  out.inTheWay = nowhere;
  a.schedule = out;

  if (out.why != Why::None)
    releaseShort(a, out.stopAt);
}

float Traffic::standBefore(const TrafficClaim& c, std::size_t i)
{
  return i > 0 ? c.ahead[i - 1].s : c.s;
}

// Standing for traffic, or for its body head-on, in the way of a higher one
// that stands for its body, or held by the body of one that waits for its
// narrow place: it must move off, or each waits on the other. Not when that
// one is moving off already, as one in the way that can move off is sent to a
// wait spot by its fleet.
bool Traffic::standsInHigherWay(AgentId id,
                                const TrafficClaim& c,
                                const std::vector<AgentId>& above,
                                TrafficSchedule& out) const
{
  const bool standsHere =
      out.why != Why::None && out.stopAt <= c.s + m_settings.atStop;

  for (const AgentId h : above)
  {
    const NavTrafficState& ha = *stateOf(h);
    const TrafficSchedule& hs = ha.schedule;
    const bool forBody = hs.why == Why::Body && hs.by == id;
    const bool movingOff = hs.inTheWay && !ha.claim.cantMoveOff;

    if (!waitsFor(ha, id) || movingOff || cooperating(id, h) ||
        !((forBody && standsHere) || (out.why == Why::Body && out.by == h)))
      continue;

    if (out.why != Why::Reserved)
      out.by = h;

    return true;
  }

  return false;
}

const NavTrafficState* Traffic::stateOf(AgentId id) const
{
  return m_registry.getEntity(id).getComponent<const NavTrafficState>();
}

NavTrafficState* Traffic::stateOf(AgentId id)
{
  return m_registry.getEntity(id).getComponent<NavTrafficState>();
}

// Never on into another's body, whatever the ranks; a static obstacle on its
// way is planned round. Already in its stopping stretch, going on away from
// it, only where it is now holds it: that one stands short of this one's
// body, never this one for that one's stretch.
void Traffic::stopForBody(const TrafficClaim& c,
                          AgentId oid,
                          const TrafficClaim& o,
                          TrafficSchedule& out) const
{
  const bool escapes = escaping(c, o);
  const std::span<const Footprint> holding =
      inStretchAhead(c, o) ? o.bodyHere() : std::span<const Footprint>(o.body);
  const Rect bounds = boundsOf(holding);
  const float margin = bodyMargin(o);

  for (std::size_t i = 0; i < c.ahead.size(); ++i)
  {
    if (escapes && c.ahead[i].s <= c.escapeReach)
      continue;

    if (footprintsMeet(
            c.ahead[i].bounds, c.ahead[i].boxes, bounds, holding, margin))
    {
      takeStop(out, o.solid ? Why::Solid : Why::Body, standBefore(c, i), oid);
      return;
    }
  }
}

// Out of every higher reservation: where its way first meets one, it stands
// at the last point before that clear of them all.
bool Traffic::stopForReserved(AgentId id,
                              const TrafficClaim& c,
                              const Meeting& m,
                              TrafficSchedule& out) const
{
  for (std::size_t j = m.first; j-- > 0;)
  {
    const TrafficSample& s = c.ahead[j];

    if (s.boxes.empty() || !clearOfAbove(id, s.boxes, m.by) ||
        inNoWait(s.boxes, m_noWait))
      continue;

    takeStop(out, Why::Reserved, s.s, m.by);
    return false;
  }

  takeStop(out, Why::Reserved, c.s, m.by);
  return !clearOfAbove(id, c.body, m.by) || inNoWait(c.bodyHere(), m_noWait);
}

// One below on its way out of its way: it stands short of that way out where
// they'd meet in time, as for a body. Not where it's on that way out already:
// it can't stand short of that; it goes on, as its own way says.
void Traffic::stopForWayOut(AgentId id,
                            const TrafficClaim& c,
                            AgentId oid,
                            const TrafficClaim& o,
                            TrafficSchedule& out) const
{
  const std::size_t n = wayOutOf(oid, id);

  for (std::size_t j = 0; j < n; ++j)
    if (footprintsMeet(c.body, o.ahead[j].boxes, m_settings.margin))
      return;

  const float margin = bodyMargin(o);

  for (std::size_t i = 0; i < c.ahead.size(); ++i)
    for (std::size_t j = 0; j < n; ++j)
    {
      const TrafficSample& s = c.ahead[i];
      const TrafficSample& t = o.ahead[j];

      if (windowsMeet(s, t) &&
          footprintsMeet(s.bounds, s.boxes, t.bounds, t.boxes, margin))
      {
        takeStop(out, Why::Body, standBefore(c, i), oid);
        return;
      }
    }
}

// Never into narrow ground another holds; once in it, on through. Waiting
// for it, never in that one's way out of it nor in a no-wait place; already
// in its way with nowhere clear short of it, it moves off.
bool Traffic::stopForZones(const TrafficClaim& c,
                           AgentId oid,
                           const NavTrafficState& o,
                           TrafficSchedule& out) const
{
  if (c.leavingAll || c.leaving == oid)
    return false;

  bool inTheWay = false;

  for (std::size_t k = 0; k < o.held.areas.size(); ++k)
  {
    const std::span<const Footprint> area = o.held.area(k);

    if (footprintsMeet(c.body, area))
      continue;

    for (std::size_t i = 0; i < c.ahead.size(); ++i)
    {
      if (!footprintsMeet(c.ahead[i].boxes, area))
        continue;

      const std::optional<float> stop = waitShortOf(c, i, o.claim);
      takeStop(out, Why::Zone, stop.value_or(standBefore(c, i)), oid);
      inTheWay = inTheWay || (!stop && inGround(c.bodyHere(), o.claim));
      break;
    }
  }

  return inTheWay;
}

// The nearest stop wins; at the same stop, the reason that ranks first.
void Traffic::takeStop(TrafficSchedule& out,
                       TrafficSchedule::Why why,
                       float s,
                       AgentId by)
{
  if (s < out.stopAt || (s == out.stopAt && whyRank(why) > whyRank(out.why)))
  {
    out.why = why;
    out.stopAt = s;
    out.by = by;
  }
}

bool Traffic::waitsFor(const NavTrafficState& h, AgentId id)
{
  const TrafficSchedule& hs = h.schedule;
  return (hs.why == Why::Body || hs.why == Why::Zone) && hs.by == id;
}

std::optional<float> Traffic::waitShortOf(const TrafficClaim& c,
                                          std::size_t i,
                                          const TrafficClaim& h) const
{
  const auto clear = [&](std::span<const Footprint> boxes) {
    return !boxes.empty() && !inGround(boxes, h) && !inNoWait(boxes, m_noWait);
  };

  for (std::size_t j = i; j-- > 0;)
    if (clear(c.ahead[j].boxes))
      return c.ahead[j].s;

  if (clear(c.bodyHere()))
    return c.s;

  return std::nullopt;
}

// Moving through it, or leaving it for a wait spot: committed to getting
// out; held standing there it would only be in that one's way.
std::size_t
Traffic::wayOut(const TrafficClaim& c, AgentId hid, const TrafficClaim& h) const
{
  if (h.standing || h.solid || c.standing || c.ahead.empty())
    return 0;

  const bool leaving = c.leavingAll || c.leaving == hid;

  if (c.still && !leaving)
    return 0;

  // Where it is, or the sample it's on: a stop there is a stop in it.
  const bool in =
      inGround(c.bodyHere(), h) || inGround(c.ahead.front().boxes, h);

  if (leaving)
  {
    // Off to a wait spot clear of that one's way: its way out is all of
    // its way there up to the last of it in that one's ground.
    for (std::size_t i = c.ahead.size(); i-- > 0;)
      if (inGround(c.ahead[i].boxes, h))
        return std::min(i + 2, c.ahead.size());

    return in ? 1 : 0;
  }

  if (!in)
    return 0;

  for (std::size_t i = 0; i < c.ahead.size(); ++i)
    if (!inGround(c.ahead[i].boxes, h))
      return i + 1;

  // Not out within its next seconds: it's going along that one's way, not
  // out of it.
  return 0;
}

std::size_t Traffic::wayOutOf(AgentId lower, AgentId higher) const
{
  const auto it = std::lower_bound(m_wayOut.begin(),
                                   m_wayOut.end(),
                                   WayOut{.higher = higher, .lower = lower});
  return it != m_wayOut.end() && it->lower == lower && it->higher == higher
             ? it->samples
             : 0;
}

int Traffic::whyRank(TrafficSchedule::Why why)
{
  switch (why)
  {
  case Why::Solid:
    return 4;
  case Why::Reserved:
    return 3;
  case Why::Zone:
    return 2;
  case Why::Body:
    return 1;
  default:
    return 0;
  }
}

bool Traffic::windowsMeet(const TrafficSample& a, const TrafficSample& b) const
{
  return a.enter <= b.exit + m_settings.timeSlack &&
         b.enter <= a.exit + m_settings.timeSlack;
}

bool inNoWait(std::span<const Footprint> boxes,
              const std::function<bool(glm::vec2)>& noWait)
{
  if (!noWait)
    return false;

  for (const Footprint& f : boxes)
  {
    if (noWait(f.centre))
      return true;

    for (const glm::vec2& corner : cornersOf(f))
      if (noWait(corner))
        return true;
  }

  return false;
}

} // namespace sfs::nav
