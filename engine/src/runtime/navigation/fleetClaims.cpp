#include "engine/core/math/angles.h"
#include "engine/core/util/profiling.h"
#include "engine/runtime/navigation/agentId.h"
#include "engine/runtime/navigation/agentKind.h"
#include "engine/runtime/navigation/agentState.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/fleet.h"
#include "engine/runtime/navigation/footprintCheck.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/ground.h"
#include "engine/runtime/navigation/traffic.h"
#include "engine/runtime/navigation/trafficState.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace sfs::nav
{

bool Fleet::bends(std::span<const AgentPath::Sample> p, std::size_t k) const
{
  if (k == 0 || p[k].s <= p[k - 1].s)
    return false;

  const float turned =
      std::abs(math::wrapAngle(p[k].pose.heading - p[k - 1].pose.heading)) +
      std::abs(p[k].hitch - p[k - 1].hitch);
  const float curvature = turned / (p[k].s - p[k - 1].s);
  return 0.125f * m_settings.claimEvery * m_settings.claimEvery * curvature >
         CONTACT_TOLERANCE;
}

void Fleet::claim(AgentId id, NavAgentState& a, float dt)
{
  TrafficClaim& c = m_traffic.claim(id);
  recycle(c);
  c.priority = priorityOf(id);

  // Giving way in a deadlock: above those it gives way to while it goes to
  // its wait spot, so they let it in, and below them once there till it's on
  // its way free of them, so they go through first.
  for (const AgentId m : a.deferTo)
    if (stateOf(m))
      c.priority = a.toWaitSpot && !a.yieldTo.empty()
                       ? std::max(c.priority, priorityOf(m) + 1)
                       : std::min(c.priority, priorityOf(m) - 1);

  a.kind->footprintInto(a.spec, a.where(), a.hitchNow(), c.body);
  c.here = c.body.size();
  c.escapeReach = a.kind->escapeReach();
  c.standing = a.standing();
  c.solid = obstacle(a, speedCapOf(id));
  c.still = std::abs(a.speed()) < STILL;
  c.leaving = a.toWaitSpot ? a.waitFrom : 0;
  c.leavingAll = a.toWaitSpot && !a.yieldTo.empty();
  c.cantMoveOff = !a.toWaitSpot && !canMoveOff(id, a);
  c.s = 0.0f;

  if (c.standing)
    return;

  c.s = a.motion->s();
  const std::vector<AgentPath::Sample>& p = a.motion->path()->samples;
  const std::size_t i0 = std::min(a.motion->index(), p.size() - 1);
  const float t0 = p[i0].time;
  // Samples on a fixed grid along the path, the same whichever frame it's
  // claimed in; its end too: where it will stand.
  float last = -1.0f;
  // Its stopping stretch is its body: braking now, it still goes there, but
  // never past where it was told to stand. Every claimEvery along it, and
  // where it stands at its end.
  const float stopTo = std::min(c.s + a.motion->stoppingDistance(dt), a.stopAt);

  for (std::size_t k = i0 + 1; k < p.size() && p[k].s <= stopTo; ++k)
    if (onClaimGrid(p, k, m_settings.claimEvery, last) || k + 1 == p.size() ||
        p[k + 1].s > stopTo)
      a.kind->footprintInto(a.spec, p[k].pose, p[k].hitch, c.body);

  // Its next seconds, and on at least through its stopping stretch: it
  // stands short of whatever that reaches. Looked at closely over what it's
  // about to drive, so its corners can't swing out into another between two.
  last = -1.0f;
  std::size_t k = i0;
  const float nearTo = stopTo + m_settings.claimEvery;

  for (; k < p.size() &&
         (p[k].time - t0 < m_settings.claimSeconds || p[k].s <= stopTo);
       ++k)
    if (onClaimGrid(p,
                    k,
                    p[k].s <= nearTo && bends(p, k) ? m_settings.claimEveryNear
                                                    : m_settings.claimEvery,
                    last))
    {
      TrafficSample& t = c.ahead.emplace_back();
      t.boxes = takeSpare();
      a.kind->footprintInto(a.spec, p[k].pose, p[k].hitch, t.boxes);
      t.enter = p[k].time - t0 - m_settings.claimWindow;
      t.exit = p[k].time - t0 + m_settings.claimWindow;
      t.s = p[k].s;
    }

  for (; k < p.size() && p[k].s - c.s <= m_settings.wayReach; ++k)
    if (onClaimGrid(p, k, m_settings.claimEvery, last))
      a.kind->footprintInto(a.spec, p[k].pose, p[k].hitch, c.way);

  zones(a, c.s, i0, c.zones);

  // Where its way started: a way planned out of a touch there is let off
  // that touch.
  if (c.still)
    a.kind->footprintInto(a.spec, p[0].pose, p[0].hitch, c.start);
}

void Fleet::nextInto(const NavAgentState& a, std::vector<Footprint>& out) const
{
  const std::vector<AgentPath::Sample>& p = a.motion->path()->samples;
  const std::size_t from = std::min(a.motion->index(), p.size() - 1);
  float last = -1.0f;

  for (std::size_t k = from;
       k < p.size() && p[k].time - p[from].time < m_settings.claimSeconds;
       ++k)
    if (onClaimGrid(p, k, m_settings.claimEvery, last))
      a.kind->footprintInto(a.spec, p[k].pose, p[k].hitch, out);
}

bool Fleet::onClaimGrid(std::span<const AgentPath::Sample> p,
                        std::size_t k,
                        float every,
                        float& last)
{
  if (last >= 0.0f && k + 1 != p.size() &&
      std::floor(p[k].s / every) == std::floor(last / every))
    return false;

  last = p[k].s;
  return true;
}

void Fleet::recycle(TrafficClaim& c)
{
  for (TrafficSample& t : c.ahead)
  {
    t.boxes.clear();
    m_spareBoxes.push_back(std::move(t.boxes));
  }

  for (TrafficZone& z : c.zones)
  {
    z.area.clear();
    m_spareBoxes.push_back(std::move(z.area));
  }

  c.ahead.clear();
  c.body.clear();
  c.start.clear();
  c.way.clear();
  c.zones.clear();
}

std::vector<Footprint> Fleet::takeSpare()
{
  if (m_spareBoxes.empty())
    return {};

  std::vector<Footprint> out = std::move(m_spareBoxes.back());
  m_spareBoxes.pop_back();
  return out;
}

// Narrow is where one as wide as it can't pass it on either side, as the
// statics hem both sides in: a gateway, a lane between buildings. Stretches
// with less than two of its lengths between them are one: it takes them all
// at once, never holding one while it waits for the next.
void Fleet::zones(NavAgentState& a,
                  float s,
                  std::size_t from,
                  std::vector<TrafficZone>& out)
{
  const AgentPath* path = a.motion->path();

  if (!path || !m_world.map || a.spec.boxes.empty())
    return;

  const std::vector<AgentPath::Sample>& p = path->samples;
  // Narrows are looked for, and their ground taken, every claimEvery metres
  // from where each walk starts, and at its end.
  const auto spaced = [&](float at, float& last, bool end)
  {
    if (at - last < m_settings.claimEvery && !end)
      return false;

    last = at;
    return true;
  };

  if (a.narrowsOf != a.pathId)
  {
    SFS_PROFILE_SCOPE("navigation/claims: narrow places");
    a.narrowsOf = a.pathId;
    a.narrows.clear();
    const BoxBounds all = boundsOf(a.spec.boxes);
    const float gap = m_traffic.margin();
    std::array<CheckBody, 2> probe;

    for (int side = 0; side < 2; ++side)
    {
      // Another as wide.
      const Box3 b{.back = all.back,
                   .bottom = all.bottom,
                   .front = all.front,
                   .half = all.half,
                   .shift = (side ? 1.0f : -1.0f) * (2.0f * all.half + gap),
                   .top = all.top};
      probe[side] = checkBodyOf(std::span<const Box3>(&b, 1), 0.0f);
    }

    const float length = all.front - all.back;
    const Obstacles statics{.map = m_world.map.get()};
    const Ground* ground = m_world.map->ground();
    float last = -1.0e9f;

    for (const AgentPath::Sample& q : p)
    {
      if (!spaced(q.s, last, &q == &p.back()))
        continue;

      if (!hitAt(probe[0], q.pose, ground, glm::vec2(0.0f), statics) ||
          !hitAt(probe[1], q.pose, ground, glm::vec2(0.0f), statics))
        continue;

      if (!a.narrows.empty() && q.s - a.narrows.back().second < 2.0f * length)
        a.narrows.back().second = q.s;
      else
        a.narrows.push_back({q.s, q.s});
    }
  }

  for (const auto& [lo, hi] : a.narrows)
  {
    if (hi < s)
      continue;

    if (lo > s + m_settings.wayReach)
      break;

    TrafficZone& z = out.emplace_back();
    z.area = takeSpare();
    z.from = lo;
    z.to = hi;
    float last = -1.0e9f;

    for (std::size_t k = from; k < p.size() && p[k].s <= hi; ++k)
      if (p[k].s >= lo &&
          spaced(p[k].s, last, k + 1 == p.size() || p[k + 1].s > hi))
        a.kind->footprintInto(a.spec, p[k].pose, p[k].hitch, z.area);

    if (z.area.empty())
    {
      m_spareBoxes.push_back(std::move(z.area));
      out.pop_back();
    }
  }
}

} // namespace sfs::nav
