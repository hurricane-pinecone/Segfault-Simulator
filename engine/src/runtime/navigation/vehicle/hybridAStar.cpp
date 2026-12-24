#include "hybridAStar.h"

#include "distanceTable.h"
#include "engine/core/math/angles.h"
#include "engine/core/util/flatHashMap.h"
#include "engine/core/util/stopwatch.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/grid.h"
#include "engine/runtime/navigation/planningState.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/rig.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicle/vehicleSearch.h"
#include "obstacleHeuristic.h"
#include "primitives.h"
#include "searchScratch.h"
#include "turningGuide.h"

#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

/** A cost never reached. */
constexpr float NEVER = std::numeric_limits<float>::infinity();
/** What a bin key's cell coordinates are offset by, so they're never < 0. */
constexpr int64_t BIN_CELL_BIAS = int64_t{1} << 19;
/** A bin key's cell coordinates' bits. */
constexpr int64_t BIN_CELL_MASK = 0xFFFFF;
/** Where a bin key's x cell lies. */
constexpr int BIN_X_SHIFT = 44;
/** Where a bin key's y cell lies. */
constexpr int BIN_Y_SHIFT = 24;
/** A bin key's heading bits. */
constexpr int64_t BIN_HEADING_MASK = 0x7F;
/** Where a bin key's heading lies. */
constexpr int BIN_HEADING_SHIFT = 17;
/** What a bin key's trailer angle bin is offset by, so it's never < 0. */
constexpr int64_t BIN_HITCH_BIAS = 15;
/** A bin key's trailer angle bits. */
constexpr int64_t BIN_HITCH_MASK = 0x1F;
/** Where a bin key's trailer angle lies. */
constexpr int BIN_HITCH_SHIFT = 12;
/** Nodes the blockers are looked for from, the nearest a goal first. */
constexpr std::size_t BLOCKER_FROM = 12;
/** A bin's entry once its node is grown: the bin is closed. */
constexpr uint32_t CLOSED = 1u << 31;
/** The most blockers handed back. */
constexpr std::size_t BLOCKER_MOST = ObstacleHeuristic::BLOCKER_MOST;
/**
 * What a turning guide's cost is weighted by: near what the way will cost, it
 * needs little to lead the search, and more makes it take a worse way.
 */
constexpr float GUIDED_WEIGHT = 1.1f;

} // namespace

HybridAStar::HybridAStar(const SearchContext& context)
    : HybridAStar(context,
                  context.scratch ? *context.scratch : *SearchScratch::take(),
                  context.scratch == nullptr)
{
}

HybridAStar::HybridAStar(const SearchContext& context,
                         SearchScratch& scratch,
                         bool owned)
    : m_area(context.area), m_cell(std::max(context.cell, 0.01f)),
      m_goals(context.goals), m_obstacle(context.obstacle),
      m_obstacleBase(context.obstacleBase), m_open(scratch.open),
      m_owned(owned), m_request(context.rig.request), m_rig(context.rig),
      m_scratch(scratch), m_shots(context.rig, scratch), m_stall(context.stall),
      m_startIn(context.start.startIn),
      m_towing(context.rig.towed() != nullptr), m_turning(context.turning)
{
  m_scratch.clearSearch();
  const Tunables& t = m_request.tunables;
  m_epsilon = std::max(t.epsilon, 1.0f);
  m_headingBins = std::clamp(
      static_cast<int>(std::lround(TWO_PI / std::max(t.headingBin, 1e-3f))),
      8,
      127);
  m_shotReach = m_shots.nodeReach();
  m_shotClosest = NEVER;
  m_linedIn.assign(2 * m_goals.size(), 0);

  SearchNode root;
  root.pose = context.from;
  root.hitch = context.start.hitch;
  root.gear = context.start.gear;
  root.escape = m_startIn ? context.start.escape : 0.0f;
  root.cleared = context.start.cleared;
  m_scratch.nodes.push_back(root);
}

HybridAStar::~HybridAStar()
{
  if (m_owned)
    SearchScratch::give(&m_scratch);
}

Way HybridAStar::bestSoFar() const { return chainTo(m_closest, false); }

std::vector<Hit> HybridAStar::blockers() const
{
  // What the nodes nearest a goal ran into, growing them again.
  const std::vector<SearchNode>& nodes = m_scratch.nodes;
  std::vector<uint32_t> order(nodes.size());

  for (uint32_t k = 0; k < order.size(); ++k)
    order[k] = k;

  const std::size_t look = std::min(order.size(), BLOCKER_FROM);
  std::partial_sort(
      order.begin(),
      order.begin() + static_cast<std::ptrdiff_t>(look),
      order.end(),
      [&](uint32_t x, uint32_t y)
      { return nodes[x].h != nodes[y].h ? nodes[x].h < nodes[y].h : x < y; });
  std::vector<Hit> out;

  for (std::size_t o = 0; o < look && out.size() < BLOCKER_MOST; ++o)
  {
    const SearchNode& n = nodes[order[o]];

    for (const Primitive& prim : m_scratch.prims)
    {
      RigCheck::Walk w = walkFrom(n);

      if (m_rig.walk(
              n.pose, std::span<const Segment>(&prim.seg, 1), true, w, true) ||
          !w.hit)
        continue;

      if (out.size() < BLOCKER_MOST &&
          std::ranges::none_of(
              out, [&](const Hit& h) { return h.id == w.hit->id; }))
        out.push_back(*w.hit);
    }
  }

  return out;
}

Way HybridAStar::found() const { return chainTo(m_found, true); }

uint32_t HybridAStar::grown() const { return m_grown; }

bool HybridAStar::leftArea() const { return m_leftArea; }

VehicleSearch::Status HybridAStar::run(uint32_t budget)
{
  if (m_found >= 0)
    return Status::Found;

  // The start's own shot first, uncapped: a way with nothing in it needs no
  // search.
  if (!m_ready && !m_goals.empty() && shotsFrom(0, true))
    return Status::Found;

  ready();
  std::vector<SearchNode>& nodes = m_scratch.nodes;

  while (!m_open.empty())
  {
    if (m_grown >= budget || stalled())
      return Status::Budget;

    if (m_request.cancel && m_request.cancel->load(std::memory_order_relaxed))
      return Status::Budget;

    const uint32_t i = m_open.pop().i;

    // A node a cheaper one has taken its bin from since it was queued is
    // skipped, the cheaper one grown in its stead: lazy deletion.
    if (superseded(i))
      continue;

    // Grown once: its bin is closed, and no node reaching it later is grown
    // (Dolgov et al.).
    m_scratch.best[nodes[i].key] = i | CLOSED;
    ++m_grown;
    // A copy: growing it adds nodes, which may move them.
    const SearchNode n = nodes[i];

    if (n.h < nodes[static_cast<std::size_t>(m_closest)].h)
    {
      m_closest = static_cast<int32_t>(i);
      m_closestGrown = m_grown;
    }

    if (m_request.goalTest && n.escape <= 0.0f && m_request.goalTest(n.pose))
    {
      m_found = static_cast<int32_t>(i);
      m_scratch.shot.clear();
      return Status::Found;
    }

    if (shotDue(n) && shotsFrom(i, false))
      return Status::Found;

    for (std::size_t p = 0; p < m_scratch.prims.size(); ++p)
    {
      const Primitive& prim = m_scratch.prims[p];
      RigCheck::Walk w = walkFrom(n);
      bool clear = false;

      {
        ProfTimes& prof = profTimes();
        const StopwatchScope<8> timed(prof.grow, prof.growCalls++);
        clear =
            m_rig.walk(n.pose, std::span<const Segment>(&prim.seg, 1), true, w);
      }

      if (!clear)
        continue;

      SearchNode c;
      c.pose = {w.end.position, math::wrapAngle(w.end.heading)};
      c.hitch = w.hitch;
      c.gear = w.gear;
      c.g = n.g + w.cost;
      c.escape = w.escape;
      c.cleared = w.cleared;
      c.parent = static_cast<int32_t>(i);
      c.prim = static_cast<int32_t>(p);

      if (!m_area.contains(c.pose.position))
      {
        m_leftArea = true;
        continue;
      }

      c.key = binOf(c);
      const uint32_t* best = m_scratch.best.find(c.key);

      if (best && ((*best & CLOSED) != 0 || nodes[*best].g <= c.g))
        continue;

      // A pose no 2D way leaves for a goal is out of reach of every way.
      c.h = hOf(c.pose);

      if (!std::isfinite(c.h))
        continue;

      const auto idx = static_cast<uint32_t>(nodes.size());
      nodes.push_back(c);
      m_scratch.best[c.key] = idx;
      queue(idx);
    }
  }

  return Status::Exhausted;
}

uint32_t HybridAStar::shots() const { return m_shots.walked(); }

bool HybridAStar::stalled() const
{
  return m_stall > 0 && m_grown - m_closestGrown > m_stall;
}

void HybridAStar::aim()
{
  m_aims.clear();

  // A trailer must come in straight behind: guided to the goal itself the
  // search would try every angle beside it before going back out to line up,
  // so it's guided to where the straight in starts, and only to the goals that
  // have one.
  if (m_towing)
    for (std::size_t i = 0; i < m_goals.size(); ++i)
      if (const Goal& g = m_goals[i]; g.hitch)
        if (const std::optional<Pose2> from =
                m_shots.approach(g, &m_linedIn[2 * i]))
          m_aims.push_back(
              {.past = glm::distance(from->position, g.pose.position),
               .pose = *from});

  if (!m_aims.empty())
    return;

  for (const Goal& g : m_goals)
    m_aims.push_back({.pose = g.pose});
}

uint64_t HybridAStar::binOf(const SearchNode& n) const
{
  const int64_t ix =
      static_cast<int64_t>(std::floor(n.pose.position.x / m_cell)) +
      BIN_CELL_BIAS;
  const int64_t iy =
      static_cast<int64_t>(std::floor(n.pose.position.y / m_cell)) +
      BIN_CELL_BIAS;
  const int64_t ih = headingBin(n.pose.heading, m_headingBins, false);
  const int64_t hb =
      m_towing ? static_cast<int64_t>(std::lround(
                     n.hitch / std::max(m_request.tunables.hitchBin, 1e-3f))) +
                     BIN_HITCH_BIAS
               : 0;
  return (static_cast<uint64_t>(ix & BIN_CELL_MASK) << BIN_X_SHIFT) |
         (static_cast<uint64_t>(iy & BIN_CELL_MASK) << BIN_Y_SHIFT) |
         (static_cast<uint64_t>(ih & BIN_HEADING_MASK) << BIN_HEADING_SHIFT) |
         (static_cast<uint64_t>(hb & BIN_HITCH_MASK) << BIN_HITCH_SHIFT) |
         (n.gear > 0 ? 1u : 0u);
}

Way HybridAStar::chainTo(int32_t i, bool withShot) const
{
  const std::vector<SearchNode>& nodes = m_scratch.nodes;
  std::vector<int32_t> ids;

  for (int32_t k = i; k >= 0; k = nodes[static_cast<std::size_t>(k)].parent)
    ids.push_back(k);

  std::ranges::reverse(ids);
  Way c;
  c.goal = withShot ? m_goal : -1;
  c.poses.reserve(ids.size() + 1);
  c.g.reserve(ids.size() + 1);
  c.hitch.reserve(ids.size() + 1);
  c.links.reserve(ids.size());
  c.curves.reserve(ids.size());

  for (std::size_t k = 0; k < ids.size(); ++k)
  {
    const SearchNode& n = nodes[static_cast<std::size_t>(ids[k])];
    c.poses.push_back(n.pose);
    c.g.push_back(n.g);
    c.hitch.push_back(n.hitch);

    if (k == 0)
      continue;

    c.links.push_back({m_scratch.prims[static_cast<std::size_t>(n.prim)].seg});
    c.curves.push_back(0);
  }

  const std::vector<Segment>& shot = m_scratch.shot;

  if (!withShot || shot.empty() || ids.empty())
    return c;

  RigCheck::Walk w = walkFrom(nodes[static_cast<std::size_t>(i)]);
  m_rig.walk(c.poses.back(), shot, false, w);
  c.links.push_back(shot);
  c.curves.push_back(1);
  c.poses.push_back(w.end);
  c.g.push_back(c.g.back() + w.cost);
  c.hitch.push_back(w.hitch);
  return c;
}

float HybridAStar::hOf(Pose2 p)
{
  if (m_request.goalTest || m_goals.empty())
    return 0.0f;

  ProfTimes& prof = profTimes();
  const StopwatchScope<8> timed(prof.heur, m_scratch.nodes.size());
  float table = NEVER;

  for (const Aim& a : m_aims)
  {
    // The table gives nothing beyond its square: the way on to a goal itself
    // is the obstacle heuristic's there, but one to a lined-up pose is never
    // less than the line to it.
    const float line =
        a.past > 0.0f ? glm::distance(p.position, a.pose.position) : 0.0f;
    const float turning = m_table ? m_table->at(p, a.pose) : 0.0f;
    table = std::min(table, a.past + std::max(turning, line));
  }

  // The obstacle heuristic toward a pose along the route is its cost less
  // the cost there: a lower bound still, by the triangle inequality.
  const float obstacle =
      m_obstacle ? std::max(m_obstacle->at(p.position) - m_obstacleBase, 0.0f)
                 : 0.0f;
  const float least = std::max(table * m_rig.floor, obstacle);

  if (!m_turning)
    return m_epsilon * least;

  return std::max(
      least, GUIDED_WEIGHT * m_turning->at(p).value_or(m_turning->beyond()));
}

void HybridAStar::queue(uint32_t i)
{
  const SearchNode& n = m_scratch.nodes[i];
  m_open.push({.f = n.g + n.h, .h = n.h, .i = i});
}

void HybridAStar::ready()
{
  if (m_ready)
    return;

  m_ready = true;
  const Tunables& t = m_request.tunables;
  const bool forwardOnly = m_rig.forwardOnly || m_towing;
  primitivesInto(
      m_rig.minRadius, m_cell, t.headingBin, forwardOnly, m_scratch.prims);

  if (!m_request.goalTest && !m_goals.empty())
  {
    // The rig's distance table, made once for every plan of a rig alike.
    const std::filesystem::path folder =
        m_request.state ? m_request.state->settings().tableCache
                        : std::filesystem::path();
    const StopwatchScope timed(profTimes().heur);
    const StopwatchScope got(profTimes().tables);
    m_table = DistanceTable::shared(
        DistanceTable::keyOf(
            m_rig.minRadius, !forwardOnly, m_cell, t.headingBin),
        folder);
  }

  aim();
  SearchNode& root = m_scratch.nodes[0];
  root.h = hOf(root.pose);
  root.key = binOf(root);
  m_scratch.best[root.key] = 0;
  queue(0);
}

bool HybridAStar::shotDue(const SearchNode& n)
{
  if (m_goals.empty())
    return false;

  // Nav2 Smac's analytic expansion schedule (Dolgov et al.: more often as
  // the goal nears): once every Tunables::goalShotEvery metres of the
  // closest any node has come to a goal, but never more often than every
  // Tunables::shotEveryLeast nodes, the countdown cut short as soon as a
  // node comes closer.
  for (const Goal& g : m_goals)
    m_shotClosest =
        std::min(m_shotClosest, glm::length(g.pose.position - n.pose.position));

  const Tunables& t = m_request.tunables;
  const int least = std::max(t.shotEveryLeast, 1);
  const int every = std::max(
      static_cast<int>(m_shotClosest / std::max(t.goalShotEvery, 0.1f)), least);
  m_shotIn = std::min(m_shotIn, every);

  if (m_shotIn > 1)
  {
    --m_shotIn;
    return false;
  }

  m_shotIn = every;
  return true;
}

bool HybridAStar::shotsFrom(uint32_t from, bool root)
{
  const SearchNode n = m_scratch.nodes[from];

  // Shot from once per bin: another node there would shoot the same words.
  if (!m_scratch.shotFrom.insert(binOf(n)))
    return false;

  const RigCheck::Walk w = walkFrom(n);

  for (std::size_t gi = 0; gi < m_goals.size(); ++gi)
  {
    const Goal& g = m_goals[gi];

    // A node's shot reaches only so far (Smac's analytic expansion max
    // length); the start's own reaches any goal.
    if (!root && glm::length(g.pose.position - n.pose.position) > m_shotReach)
      continue;

    RigCheck::Walk end;

    if (!m_shots.shoot(w,
                       n.pose,
                       g,
                       root ? NEVER : m_shotReach,
                       &m_linedIn[2 * gi],
                       m_scratch.shot,
                       end))
      continue;

    m_found = static_cast<int32_t>(from);
    m_goal = static_cast<int>(gi);
    return true;
  }

  return false;
}

bool HybridAStar::superseded(uint32_t i) const
{
  const uint32_t* best = m_scratch.best.find(m_scratch.nodes[i].key);
  return best && (*best & ~CLOSED) != i;
}

RigCheck::Walk HybridAStar::walkFrom(const SearchNode& n) const
{
  RigCheck::Walk w;
  w.hitch = n.hitch;
  w.gear = n.gear;
  w.escape = n.escape;
  w.cleared = n.cleared;
  w.startIn = m_startIn;
  return w;
}

ProfTimes& profTimes()
{
  thread_local ProfTimes times;
  return times;
}

ProfTimes takeProfTimes() { return std::exchange(profTimes(), ProfTimes{}); }

} // namespace sfs::nav::vehicle
