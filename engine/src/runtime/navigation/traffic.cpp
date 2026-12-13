#include "engine/runtime/navigation/traffic.h"

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/vector_relational.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace sfs::nav
{

namespace
{
constexpr float FOREVER = std::numeric_limits<float>::infinity();
// Seconds either side of a meeting that still count.
constexpr float TIME_SLACK = 1.0f;
// Metres short of its stop it stands there for traffic, rather than just
// slowing.
constexpr float AT_STOP = 0.5f;
// Metres round one standing still: the planners' own gap round exact boxes,
// vehicle::Tunables::gap, never less.
constexpr float STANDING_MARGIN = vehicle::Tunables{}.gap;
// Metres a way out of a touch it stands in isn't held by what it touches.
// This is the planner's own let-off, as the way was planned out of the touch
// within this.
constexpr float ESCAPE = vehicle::ESCAPE_REACH;
// m/s: easing off slower than this, a walking pace, it just stands at its
// stop and waits. A behaviour setting, not physics.
constexpr float EASE_LEAST = 1.0f;

using Why = Traffic::Schedule::Why;
} // namespace

std::span<const Footprint> Traffic::bodyOf(AgentId id) const
{
  const auto it = m_agents.find(id);
  return it == m_agents.end() ? std::span<const Footprint>()
                              : it->second.claim.body;
}

std::vector<Footprint> Traffic::claimed(AgentId id) const
{
  std::vector<Footprint> out;
  const auto it = m_agents.find(id);

  if (it == m_agents.end())
    return out;

  const Claim& c = it->second.claim;
  out = c.body;

  for (const Sample& t : c.ahead)
    out.insert(out.end(), t.boxes.begin(), t.boxes.end());

  out.insert(out.end(), c.way.begin(), c.way.end());
  return out;
}

void Traffic::cooperate(AgentId a, AgentId b, bool on)
{
  const auto key = std::minmax(a, b);

  if (on)
    m_cooperating.insert(key);
  else
    m_cooperating.erase(key);
}

Traffic::Crossing
Traffic::crossing(AgentId id, const Claim& way, bool onTheWay) const
{
  std::vector<std::pair<AgentId, const Agent*>> above;

  for (const auto& [oid, h] : m_agents)
    if (oid != id && !cooperating(id, oid) && ranksAbove(oid, id) &&
        !h.claim.solid)
      above.push_back({oid, &h});

  std::vector<std::size_t> out(above.size());
  std::vector<char> hereOnly(above.size());

  for (std::size_t k = 0; k < above.size(); ++k)
  {
    out[k] = wayOut(way, above[k].first, above[k].second->claim);
    hereOnly[k] = inStretchAhead(way, above[k].second->claim);
  }

  // Clear of them all, the narrow ground others hold, and not a no-wait
  // place: it may stand there and wait.
  const auto clear = [&](const std::vector<Footprint>& boxes)
  {
    if (boxes.empty() || inNoWait(boxes, m_noWait))
      return false;

    for (const auto& [oid, h] : above)
      if (inGround(boxes, h->claim))
        return false;

    for (const auto& [oid, o] : m_agents)
      if (oid != id && !cooperating(id, oid))
        for (std::size_t i = 0; i < o.held.areas.size(); ++i)
          if (hits(boxes, o.held.area(i)))
            return false;

    return true;
  };
  // One standing for another's body, zone or reservation comes on only
  // once that one's gone: its reservation as it stands now, up to its stop.
  // One on its way, or standing for this one, goes on once this one's out of
  // its way: its reservation is all of it, as planned.
  const auto meetsAbove = [&](const Sample& s, const Agent& h, bool here)
  {
    const Schedule& hs = h.schedule;
    return hs.why != Why::None && hs.by != id && std::isfinite(h.reservedTo)
               ? meets(s, h, true, here)
               : meetsPlanned(s, h.claim, here);
  };

  for (std::size_t i = 0; i < way.ahead.size(); ++i)
    for (std::size_t k = 0; k < above.size(); ++k)
    {
      if (i < out[k] ||
          !meetsAbove(way.ahead[i], *above[k].second, hereOnly[k] != 0))
        continue;

      for (std::size_t j = i; j-- > 0;)
        if ((onTheWay || j == 0) && clear(way.ahead[j].boxes))
          return {};

      return {static_cast<int>(i), above[k].first};
    }

  return {};
}

std::vector<std::vector<Traffic::AgentId>>
Traffic::cycles(const WaitGraph& waitsOn)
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

  for (const auto& [oid, o] : m_agents)
    if (oid != id && !cooperating(id, oid))
      for (std::size_t i = 0; i < o.held.areas.size(); ++i)
      {
        const std::span<const Footprint> area = o.held.area(i);

        if (in.empty() || !hits(in, area))
          out.insert(out.end(), area.begin(), area.end());
      }

  return out;
}

bool Traffic::holdsZone(AgentId id) const
{
  const auto it = m_agents.find(id);
  return it != m_agents.end() && !it->second.held.areas.empty();
}

bool Traffic::ranksAbove(AgentId a, AgentId b) const
{
  const auto x = m_agents.find(a);
  const auto y = m_agents.find(b);

  if (x == m_agents.end() || y == m_agents.end())
    return x != m_agents.end();

  const int pa = x->second.claim.priority;
  const int pb = y->second.claim.priority;
  return pa != pb ? pa > pb : a < b;
}

void Traffic::remove(AgentId id) { m_agents.erase(id); }

// A wait spot is clear of all the way each higher one has yet to go, not
// just up to where it stands for now: never where one's still to come, its
// goal included.
std::vector<Footprint> Traffic::reservedAbove(AgentId id) const
{
  std::vector<Footprint> out;

  for (const auto& [oid, h] : m_agents)
  {
    if (oid == id || cooperating(id, oid))
      continue;

    out.insert(out.end(), h.held.boxes.begin(), h.held.boxes.end());

    if (!ranksAbove(oid, id) || h.claim.solid)
      continue;

    out.insert(out.end(), h.claim.body.begin(), h.claim.body.end());

    if (h.claim.standing)
      continue;

    for (const Sample& t : h.claim.ahead)
      out.insert(out.end(), t.boxes.begin(), t.boxes.end());

    out.insert(out.end(), h.claim.way.begin(), h.claim.way.end());
  }

  return out;
}

void Traffic::schedule()
{
  m_order.clear();

  for (const auto& [id, a] : m_agents)
    m_order.push_back(id);

  std::sort(m_order.begin(),
            m_order.end(),
            [&](AgentId a, AgentId b) { return ranksAbove(a, b); });
  // Who's on its way out of whose way, this frame: each pair whose
  // grounds' bounds meet.
  m_wayOut.clear();
  m_bounds.resize(m_order.size());

  for (std::size_t k = 0; k < m_order.size(); ++k)
  {
    const Claim& c = m_agents.at(m_order[k]).claim;
    glm::vec2 lo(FOREVER);
    glm::vec2 hi(-FOREVER);
    const auto grow = [&](const std::vector<Footprint>& boxes)
    {
      for (const Footprint& f : boxes)
      {
        const float r = glm::length(f.half) + m_margin;
        lo = glm::min(lo, f.centre - r);
        hi = glm::max(hi, f.centre + r);
      }
    };
    grow(c.body);

    for (const Sample& t : c.ahead)
      grow(t.boxes);

    grow(c.way);
    m_bounds[k] = {lo, hi};
  }

  for (std::size_t lo = 0; lo < m_order.size(); ++lo)
    for (std::size_t hi = 0; hi < lo; ++hi)
    {
      const AgentId o = m_order[lo];
      const AgentId h = m_order[hi];

      if (cooperating(o, h) || m_agents.at(h).claim.solid ||
          glm::any(glm::lessThan(m_bounds[lo].second, m_bounds[hi].first)) ||
          glm::any(glm::lessThan(m_bounds[hi].second, m_bounds[lo].first)))
        continue;

      if (const std::size_t n =
              wayOut(m_agents.at(o).claim, h, m_agents.at(h).claim))
        m_wayOut.push_back({.higher = h, .lower = o, .samples = n});
    }

  std::sort(m_wayOut.begin(), m_wayOut.end());
  m_above.clear();

  for (const AgentId id : m_order)
  {
    Agent& a = m_agents.at(id);
    scheduleOne(id, a, m_above);
    // It reserves only up to where it will stand.
    a.reservedTo = a.schedule.why == Why::None ? FOREVER : a.schedule.stopAt;
    m_above.push_back(id);
  }
}

Traffic::Schedule Traffic::scheduleOf(AgentId id) const
{
  const auto it = m_agents.find(id);
  return it == m_agents.end() ? Schedule{} : it->second.schedule;
}

Traffic::AgentId Traffic::waitsOn(AgentId id) const
{
  const auto it = m_agents.find(id);

  if (it == m_agents.end())
    return 0;

  const Agent& a = it->second;
  const Schedule& sc = a.schedule;

  if (a.claim.standing || !a.claim.still || !sc.by || !has(sc.by))
    return 0;

  if (sc.why != Why::Reserved && sc.why != Why::Zone && sc.why != Why::Body)
    return 0;

  return sc.stopAt <= a.claim.s + AT_STOP || sc.inTheWay ? sc.by : 0;
}

// One standing still, or a static obstacle, is passed as close as its exact
// boxes allow: planners keep clear of it already. One not moving too: a
// wait spot planned past it at the planners' gap is never stood short of.
float Traffic::bodyMargin(const Claim& c) const
{
  return c.standing || c.solid || c.still ? STANDING_MARGIN : m_margin;
}

float Traffic::clearIn(AgentId id,
                       const Claim& c,
                       std::size_t first,
                       const std::vector<AgentId>& above) const
{
  float clear = 0.0f;

  for (const AgentId hid : above)
  {
    const Agent& h = m_agents.at(hid);
    const Claim& hc = h.claim;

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
      const std::vector<Footprint>& boxes = c.ahead[j].boxes;

      if (hits(boxes, hc.way, m_margin))
        return FOREVER;

      if (hits(boxes, hc.body, bodyMargin(hc)))
        clear = std::max(clear, hc.ahead.front().exit + TIME_SLACK);

      for (const Sample& t : hc.ahead)
        if (hits(boxes, t.boxes, m_margin))
          clear = std::max(clear, t.exit + TIME_SLACK);
    }
  }

  return clear;
}

bool Traffic::clearOfAbove(AgentId id,
                           const std::vector<Footprint>& boxes,
                           AgentId meeting) const
{
  for (const auto& [oid, h] : m_agents)
  {
    if (oid == id || cooperating(id, oid))
      continue;

    for (std::size_t i = 0; i < h.held.areas.size(); ++i)
      if (hits(boxes, h.held.area(i)))
        return false;

    if (!ranksAbove(oid, id) || h.claim.solid)
      continue;

    if (hits(boxes, h.claim.body, m_margin))
      return false;

    if (h.claim.standing)
      continue;

    for (const Sample& t : h.claim.ahead)
      if (t.s <= h.reservedTo && hits(boxes, t.boxes, m_margin))
        return false;

    if (oid == meeting && hits(boxes, h.claim.way, m_margin))
      return false;
  }

  return true;
}

bool Traffic::cooperating(AgentId a, AgentId b) const
{
  return m_cooperating.contains(std::minmax(a, b));
}

// Standing still touching the body of one standing still too, its way
// starting in that touch: its way out isn't held by that body over its first
// ESCAPE metres, only past them, as the planner lets any way out of a touch
// off within ESCAPE_REACH of its start. A way that only came into the touch,
// standing at once there, isn't let off: it would drive on deeper. One moving
// never is, as it's passed at the moving margin.
bool Traffic::escaping(const Claim& c, const Claim& o) const
{
  return c.still && (o.standing || o.solid || o.still) &&
         hits(c.body, o.body, STANDING_MARGIN) &&
         hits(c.start, o.body, STANDING_MARGIN);
}

// Its narrow ground: what it holds, granted or still under its body, and, in
// order along its way, each narrow stretch it comes to, granted whole while
// nobody keeps ground it overlaps. Zones go by rank as reservations do. One
// ranked below that holds such ground but isn't committed to it yet, its body
// and stopping stretch not in it, gives it up to this one; only one ranked
// above, or one that can't stop short of it, keeps it.
void Traffic::holdZones(AgentId id, Agent& a)
{
  const Claim& c = a.claim;
  const float reach = c.ahead.empty() ? c.s : c.ahead.back().s;
  const auto keptFrom = [&](const std::vector<Footprint>& area)
  {
    for (const auto& [oid, o] : m_agents)
    {
      if (oid == id || cooperating(id, oid))
        continue;

      for (std::size_t i = 0; i < o.held.areas.size(); ++i)
        if (hits(area, o.held.area(i)) &&
            (ranksAbove(oid, id) || hits(o.claim.body, o.held.area(i))))
          return true;
    }

    return false;
  };
  const auto takeFromBelow = [&](const std::vector<Footprint>& area)
  {
    for (auto& [oid, o] : m_agents)
    {
      if (oid == id || cooperating(id, oid))
        continue;

      for (std::size_t i = o.held.areas.size(); i-- > 0;)
        if (hits(area, o.held.area(i)))
          o.held.erase(i);
    }
  };
  const auto holds = [](const Held& held, std::span<const Footprint> area)
  {
    for (std::size_t i = 0; i < held.areas.size(); ++i)
      if (hits(area, held.area(i)))
        return true;

    return false;
  };
  Held& next = m_heldScratch;
  next.clear();

  if (!c.standing)
    for (const Zone& z : c.zones)
    {
      // Reached once its claim comes into the stretch's ground: its body
      // gets there before the point it's on does.
      if (z.area.empty() ||
          (z.from > reach &&
           (c.ahead.empty() || !hits(c.ahead.back().boxes, z.area))))
        break;

      if (!holds(a.held, z.area))
      {
        if (keptFrom(z.area))
          break; // it waits for it: entering it is stopped below

        takeFromBelow(z.area);
      }

      next.add(z.area, hits(c.body, z.area) ? -FOREVER : z.from);
    }

  // Still in it: held till it's out.
  for (std::size_t i = 0; i < a.held.areas.size(); ++i)
    if (hits(c.body, a.held.area(i)) && !holds(next, a.held.area(i)))
      next.add(a.held.area(i), -FOREVER);

  std::swap(a.held, next);
}

bool Traffic::inGround(std::span<const Footprint> boxes, const Claim& h) const
{
  if (hits(boxes, h.body, m_margin))
    return true;

  if (h.standing)
    return false;

  for (const Sample& t : h.ahead)
    if (hits(boxes, t.boxes, m_margin))
      return true;

  return hits(boxes, h.way, m_margin);
}

bool Traffic::inStretchAhead(const Claim& c, const Claim& o) const
{
  const std::span<const Footprint> here = c.bodyHere();

  if (here.empty() || o.body.empty() || !hits(here, o.stretch(), bodyMargin(o)))
    return false;

  // Going away: the first of its samples past where it is takes its front
  // further from that one's.
  const glm::vec2 apart = here.front().centre - o.body.front().centre;

  for (const Sample& t : c.ahead)
    if (t.s > c.s && !t.boxes.empty())
      return glm::dot(t.boxes.front().centre - here.front().centre, apart) >
             0.0f;

  return false;
}

// Its reservation: its body, till it moves on or for good while it stands,
// and its next seconds up to where it will stand, each in its time window.
bool Traffic::meets(const Sample& s,
                    const Agent& h,
                    bool body,
                    bool hereOnly) const
{
  const Claim& c = h.claim;
  const bool stands =
      c.standing || c.ahead.empty() || h.reservedTo <= c.s + AT_STOP;
  const float bodyUntil = stands ? FOREVER : c.ahead.front().exit;
  const std::span<const Footprint> holding =
      hereOnly ? c.bodyHere() : std::span<const Footprint>(c.body);

  if (body && s.enter <= bodyUntil + TIME_SLACK &&
      hits(s.boxes, holding, bodyMargin(c)))
    return true;

  if (stands)
    return false;

  for (const Sample& t : c.ahead)
  {
    if (t.s > h.reservedTo)
      break;

    if (s.enter > t.exit + TIME_SLACK || t.enter > s.exit + TIME_SLACK)
      continue;

    if (hits(s.boxes, t.boxes, m_margin))
      return true;
  }

  return false;
}

bool Traffic::meetsPlanned(const Sample& s, const Claim& h, bool hereOnly) const
{
  const bool stands = h.standing || h.ahead.empty();
  const float bodyUntil = stands ? FOREVER : h.ahead.front().exit;
  const std::span<const Footprint> holding =
      hereOnly ? h.bodyHere() : std::span<const Footprint>(h.body);

  if (s.enter <= bodyUntil + TIME_SLACK &&
      hits(s.boxes, holding, bodyMargin(h)))
    return true;

  if (stands)
    return false;

  for (const Sample& t : h.ahead)
    if (s.enter <= t.exit + TIME_SLACK && t.enter <= s.exit + TIME_SLACK &&
        hits(s.boxes, t.boxes, m_margin))
      return true;

  // Its way on past its next seconds: there from when they end.
  return s.exit + TIME_SLACK >= h.ahead.back().enter &&
         hits(s.boxes, h.way, m_margin);
}

// Never hold-and-wait: the narrow ground it isn't in yet, beyond where it
// stands, is given up, to be granted again once it can go on to it.
void Traffic::releaseShort(Agent& a, float stopAt)
{
  for (std::size_t i = a.held.areas.size(); i-- > 0;)
    if (a.held.areas[i].from > stopAt)
      a.held.erase(i);
}

void Traffic::scheduleOne(AgentId id,
                          Agent& a,
                          const std::vector<AgentId>& above)
{
  Schedule out;
  holdZones(id, a);
  const Claim& c = a.claim;

  if (c.standing)
  {
    a.schedule = out;
    return;
  }

  const auto rank = [](Why w)
  {
    switch (w)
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
  };
  const auto take = [&](Why why, float s, AgentId by)
  {
    if (s < out.stopAt || (s == out.stopAt && rank(why) > rank(out.why)))
    {
      out.why = why;
      out.stopAt = s;
      out.by = by;
    }
  };
  const auto before = [&](std::size_t i)
  { return i > 0 ? c.ahead[i - 1].s : c.s; };
  // Whose narrow ground it waits for standing in that one's way out.
  AgentId inHoldersWay = 0;

  for (const auto& [oid, o] : m_agents)
  {
    if (oid == id || cooperating(id, oid))
      continue;

    // Never on into another's body, whatever the ranks; a static obstacle
    // on its way is planned round. Already in its stopping stretch, going on
    // away from it, only where it is now holds it: that one stands short of
    // this one's body, never this one for that one's stretch.
    const bool escapes = escaping(c, o.claim);
    const std::span<const Footprint> holding =
        inStretchAhead(c, o.claim) ? o.claim.bodyHere()
                                   : std::span<const Footprint>(o.claim.body);

    for (std::size_t i = 0; i < c.ahead.size(); ++i)
    {
      if (escapes && c.ahead[i].s <= ESCAPE)
        continue;

      if (hits(c.ahead[i].boxes, holding, bodyMargin(o.claim)))
      {
        take(o.claim.solid ? Why::Solid : Why::Body, before(i), oid);
        break;
      }
    }

    // One below on its way out of its way: it stands short of that way out
    // where they'd meet in time, as for a body.
    // Not where it's on that way out already: it can't stand short of
    // that; it goes on, as its own way says.
    const std::size_t out = wayOutOf(oid, id);
    const auto onIt = [&]
    {
      for (std::size_t j = 0; j < out; ++j)
        if (hits(c.body, o.claim.ahead[j].boxes, m_margin))
          return true;

      return false;
    };

    if (out && !onIt())
    {
      const Claim& oc = o.claim;
      bool met = false;

      for (std::size_t i = 0; i < c.ahead.size() && !met; ++i)
        for (std::size_t j = 0; j < out && !met; ++j)
        {
          const Sample& t = oc.ahead[j];

          if (c.ahead[i].enter > t.exit + TIME_SLACK ||
              t.enter > c.ahead[i].exit + TIME_SLACK ||
              !hits(c.ahead[i].boxes, t.boxes, bodyMargin(oc)))
            continue;

          take(Why::Body, before(i), oid);
          met = true;
        }
    }

    // Never into narrow ground another holds; once in it, on through.
    // Waiting for it, never in that one's way out of it nor in a no-wait
    // place; already in its way with nowhere clear short of it, it moves
    // off.
    for (std::size_t k = 0; k < o.held.areas.size(); ++k)
    {
      const std::span<const Footprint> area = o.held.area(k);

      if (c.leavingAll || c.leaving == oid || hits(c.body, area))
        continue;

      for (std::size_t i = 0; i < c.ahead.size(); ++i)
        if (hits(c.ahead[i].boxes, area))
        {
          const std::optional<float> stop = waitShortOf(c, i, o.claim);
          take(Why::Zone, stop.value_or(before(i)), oid);

          if (!stop && inGround(c.bodyHere(), o.claim))
            inHoldersWay = oid;

          break;
        }
    }
  }

  // Out of every higher reservation: where its way first meets one, it
  // stands at the last point before that clear of them all. One that stands
  // for its body, or for the narrow place it holds, doesn't count: that one
  // waits for it to go on, so it goes first.
  const auto waitsForMe = [&](const Agent& h)
  {
    const Schedule& hs = h.schedule;
    return (hs.why == Why::Body || hs.why == Why::Zone) && hs.by == id;
  };
  // The first sample any of them meets; at the same sample, the one
  // ranked highest.
  std::size_t first = c.ahead.size();
  AgentId by = 0;

  for (const AgentId h : above)
  {
    const Agent& ha = m_agents.at(h);

    if (cooperating(id, h) || ha.claim.solid || waitsForMe(ha) ||
        wayOutOf(id, h))
      continue;

    const bool escapes = escaping(c, ha.claim);
    const bool hereOnly = inStretchAhead(c, ha.claim);

    for (std::size_t i = 0; i < first; ++i)
      if (meets(c.ahead[i], ha, !(escapes && c.ahead[i].s <= ESCAPE), hereOnly))
      {
        first = i;
        by = h;
        break;
      }
  }

  bool nowhere = false;

  if (by)
  {
    bool held = false;

    for (std::size_t j = first; j-- > 0;)
    {
      const Sample& s = c.ahead[j];

      if (s.boxes.empty() || !clearOfAbove(id, s.boxes, by) ||
          inNoWait(s.boxes, m_noWait))
        continue;

      take(Why::Reserved, s.s, by);
      held = true;
      break;
    }

    if (!held)
    {
      take(Why::Reserved, c.s, by);
      nowhere =
          !clearOfAbove(id, c.body, by) || inNoWait(c.bodyHere(), m_noWait);
    }
  }

  if (out.why == Why::Zone && out.by == inHoldersWay)
    nowhere = true;

  // Standing for traffic, or for its body head-on, in the way of a higher one
  // that stands for its body, or held by the body of one that waits for its
  // narrow place: it must move off, or each waits on the other. Not when that
  // one is moving off already, as one in the way that can move off is sent
  // to a wait spot by its fleet.
  const bool standsHere = out.why != Why::None && out.stopAt <= c.s + AT_STOP;

  for (const AgentId h : above)
  {
    const Agent& ha = m_agents.at(h);
    const Schedule& hs = ha.schedule;
    const bool forBody = hs.why == Why::Body && hs.by == id;
    const bool movingOff = hs.inTheWay && !ha.claim.cantMoveOff;

    if (waitsForMe(ha) && !movingOff && !cooperating(id, h) &&
        ((forBody && standsHere) || (out.why == Why::Body && out.by == h)))
    {
      nowhere = true;

      if (out.why != Why::Reserved)
        out.by = h;

      break;
    }
  }

  // Its stop short of a crossing the higher ones will have cleared in time:
  // it eases off to get there as it clears, rather than braking to a stand.
  if (by && !nowhere && out.why == Why::Reserved && out.by == by &&
      out.stopAt > c.s + AT_STOP)
  {
    const float clear = clearIn(id, c, first, above);

    if (std::isfinite(clear) && clear > 0.0f)
    {
      const float v = (out.stopAt - c.s) / clear;

      if (v >= EASE_LEAST)
        out.easeTo = v;
    }
  }

  out.inTheWay = nowhere;
  a.schedule = out;

  if (out.why != Why::None)
    releaseShort(a, out.stopAt);
}

std::optional<float>
Traffic::waitShortOf(const Claim& c, std::size_t i, const Claim& h) const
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
std::size_t Traffic::wayOut(const Claim& c, AgentId hid, const Claim& h) const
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

void Traffic::Held::add(std::span<const Footprint> area, float from)
{
  areas.push_back({.count = area.size(), .first = boxes.size(), .from = from});
  boxes.insert(boxes.end(), area.begin(), area.end());
}

void Traffic::Held::clear()
{
  areas.clear();
  boxes.clear();
}

void Traffic::Held::erase(std::size_t i)
{
  const Area gone = areas[i];
  const auto begin = boxes.begin() + static_cast<std::ptrdiff_t>(gone.first);
  boxes.erase(begin, begin + static_cast<std::ptrdiff_t>(gone.count));
  areas.erase(areas.begin() + static_cast<std::ptrdiff_t>(i));

  for (std::size_t k = i; k < areas.size(); ++k)
    areas[k].first -= gone.count;
}

bool hits(std::span<const Footprint> a,
          std::span<const Footprint> b,
          float margin)
{
  for (const Footprint& p : a)
    for (const Footprint& q : b)
      if (overlaps(p, q, margin))
        return true;

  return false;
}

bool inNoWait(std::span<const Footprint> boxes,
              const std::function<bool(glm::vec2)>& noWait)
{
  if (!noWait)
    return false;

  for (const Footprint& f : boxes)
  {
    const glm::vec2 x = f.half.x * math::directionOf(f.heading);
    const glm::vec2 y = f.half.y * math::leftOf(math::directionOf(f.heading));

    if (noWait(f.centre) || noWait(f.centre + x + y) ||
        noWait(f.centre + x - y) || noWait(f.centre - x + y) ||
        noWait(f.centre - x - y))
      return true;
  }

  return false;
}

bool overlaps(const Footprint& a, const Footprint& b, float margin)
{
  const glm::vec2 fa = math::directionOf(a.heading);
  const glm::vec2 fb = math::directionOf(b.heading);
  const std::array<glm::vec2, 4> axes{
      fa, math::leftOf(fa), fb, math::leftOf(fb)};
  const glm::vec2 d = b.centre - a.centre;
  // Both grown by half the margin: the same answer either way round.
  const glm::vec2 ha = a.half + 0.5f * margin;
  const glm::vec2 hb = b.half + 0.5f * margin;

  for (const glm::vec2& ax : axes)
  {
    const float ra = ha.x * std::abs(glm::dot(fa, ax)) +
                     ha.y * std::abs(glm::dot(math::leftOf(fa), ax));
    const float rb = hb.x * std::abs(glm::dot(fb, ax)) +
                     hb.y * std::abs(glm::dot(math::leftOf(fb), ax));

    if (std::abs(glm::dot(d, ax)) > ra + rb)
      return false;
  }

  return true;
}

} // namespace sfs::nav
