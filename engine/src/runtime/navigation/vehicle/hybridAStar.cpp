#include "hybridAStar.h"

#include "engine/core/util/flatHashMap.h"
#include "engine/core/util/stopwatch.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/navigation/vehicle/motions.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehicleSearch.h"
#include "engine/runtime/navigation/vehicleParams.h"
#include "freeSpaceTable.h"
#include "heuristic.h"
#include "heuristic2d.h"
#include "primitives.h"
#include "searchScratch.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <any>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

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

/** Poses the blockers are looked for from, the nearest to the goal. */
constexpr std::size_t BLOCKER_FROM = 12;
/** The most blockers handed back. */
constexpr std::size_t BLOCKER_MOST = 8;
/** Metres between the poses a blocker is looked for at. */
constexpr float BLOCKER_STEP = 0.1f;
/** Metres either way along a blocker probe stands for. */
constexpr float BLOCKER_PROBE_ALONG = 0.05f;
/** Metres sideways a blocker probe stands for. */
constexpr float BLOCKER_PROBE_WIDE = 0.04f;

} // namespace

HybridAStar::HybridAStar(const SearchContext& ctx)
    : HybridAStar(ctx, *SearchScratch::take())
{
}

HybridAStar::HybridAStar(const SearchContext& ctx, SearchScratch& scratch)
    : m_area(ctx.area), m_open(scratch.open), m_request(ctx.motions.request),
      m_rig(ctx.motions), m_scratch(scratch),
      m_towing(ctx.motions.request.vehicle.trailer.has_value())
{
  if (ctx.kept)
  {
    if (!ctx.kept->has_value())
      ctx.kept->emplace<std::shared_ptr<HeuristicCache>>(
          std::make_shared<HeuristicCache>());

    m_cache = std::any_cast<std::shared_ptr<HeuristicCache>>(ctx.kept)->get();
  }

  for (const Goal& g : m_request.goals)
    m_scratch.seeds.push_back(g.pose);

  m_linedIn.assign(2 * m_request.goals.size(), 0);

  SearchNode root;
  root.pose = m_request.from;
  root.hitch = m_request.hitch;
  root.speed = std::abs(m_request.startSpeed);
  root.escape = m_rig.startWalk(m_request.from, m_request.hitch).escape;
  m_startIn = root.escape > 0.0f
                  ? m_rig.startOf(m_request.from, m_request.hitch, {})
                  : nullptr;

  if (!m_startIn)
    root.escape = 0.0f;

  m_scratch.nodes.push_back(root);
}

HybridAStar::~HybridAStar() { SearchScratch::give(&m_scratch); }

Way HybridAStar::bestSoFar() const { return chainTo(m_closest, false); }

std::vector<Space::Hit> HybridAStar::blockers() const
{
  if (m_sealed)
    return m_scratch.walls;

  const std::vector<SearchNode>& nodes = m_scratch.nodes;
  std::vector<Space::Hit> out;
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
  const std::optional<Towed>& trailer = m_request.vehicle.trailer;
  const void* body =
      m_rig.probe(false, BLOCKER_PROBE_ALONG, BLOCKER_PROBE_WIDE);
  const void* tow =
      trailer ? m_rig.probe(true, BLOCKER_PROBE_ALONG, BLOCKER_PROBE_WIDE)
              : nullptr;

  for (std::size_t o = 0; o < look && out.size() < BLOCKER_MOST; ++o)
  {
    const SearchNode& c = nodes[order[o]];

    for (const Primitive& p : m_scratch.prims)
    {
      Pose2 at = c.pose;
      float hitch = c.hitch;

      for (const Segment& seg : p.segs)
      {
        if (seg.length <= 0.0f)
          continue;

        TrailerAlong along(m_rig.towed(), seg, hitch);
        const bool hitHere = !m_rig.steps(
            at,
            seg,
            BLOCKER_STEP,
            [&](const Motions::Step& s)
            {
              at = s.at;
              hitch =
                  *along.to(s.part, s.parts, [](float, float) { return true; });
              std::optional<Space::Hit> h =
                  body ? m_rig.space.hit(body, at) : std::nullopt;

              if (!h && tow)
                h = m_rig.space.hit(tow, trailerPose(*trailer, at, hitch));

              if (!h)
                return true;

              if (std::none_of(out.begin(),
                               out.end(),
                               [&](const Space::Hit& x)
                               { return x.id == h->id; }))
                out.push_back(*h);

              return false;
            });

        if (hitHere)
          break;
      }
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

  // The start's own shot first: a window often needs no search at all.
  if (!m_ready && !m_request.goals.empty() && tryShots(0))
    return Status::Found;

  ready();

  if (m_sealed)
    return takeSpare() ? Status::Found : Status::Exhausted;

  std::vector<SearchNode>& nodes = m_scratch.nodes;

  while (!m_open.empty())
  {
    // At the plan's cap the spare way beats none.
    if (m_grown >= budget)
      return budget >= m_request.budgetCap && takeSpare() ? Status::Found
                                                          : Status::Budget;

    if (m_request.cancel && m_request.cancel->load(std::memory_order_relaxed))
      return Status::Budget;

    // Nothing left to grow can beat the spare way within the bound.
    if (m_open.top().f >= m_spareCost && takeSpare())
      return Status::Found;

    const OpenItem top = m_open.pop();
    const uint32_t i = top.i;

    // A pose a cheaper one has taken its bin from since it was queued is
    // skipped, and the cheaper one is grown in its stead: lazy deletion.
    if (superseded(i))
      continue;

    ++m_grown;
    // A copy: growing it adds nodes, which may move them.
    const SearchNode n = nodes[i];

    if (n.h < nodes[static_cast<std::size_t>(m_closest)].h)
      m_closest = static_cast<int32_t>(i);

    if (m_request.goalTest && n.escape <= 0.0f && m_request.goalTest(n.pose))
    {
      m_found = static_cast<int32_t>(i);
      m_scratch.shot.clear();
      return Status::Found;
    }

    if (shotDue(n) && tryShots(i))
      return Status::Found;

    const glm::vec2 fw = math::directionOf(n.pose.heading);
    const glm::vec2 lw = math::leftOf(fw);
    const Heuristic& heur = m_scratch.heur;

    for (std::size_t p = 0; p < m_scratch.prims.size(); ++p)
    {
      const Primitive& prim = m_scratch.prims[p];
      Motions::Walk w = walkFrom(n);

      // Getting out of a touch goes pose by pose, by the general walk.
      bool grown = false;
      {
        ProfTimes& prof = profTimes();
        const StopwatchScope<8> timed(prof.grow, prof.growCalls++);
        grown =
            n.escape > 0.0f
                ? m_rig.walk(
                      n.pose, prim.segs, m_request.tunables.checkStep, true, w)
                : grow(n, fw, lw, prim, w);
      }

      if (!grown)
        continue;

      SearchNode c = childOf(i, w, static_cast<int32_t>(p));

      if (!heur.contains(c.pose.position))
      {
        m_leftArea = true;
        continue;
      }

      c.h = hOf(c);
      c.key = binOf(c);
      const uint32_t* best = m_scratch.best.find(c.key);

      if (best && nodes[*best].g <= c.g)
        continue;

      const auto idx = static_cast<uint32_t>(nodes.size());
      nodes.push_back(c);
      m_scratch.best[c.key] = idx;
      queue(idx);
    }
  }

  return takeSpare() ? Status::Found : Status::Exhausted;
}

uint32_t HybridAStar::shots() const { return m_shots; }

uint64_t HybridAStar::binOf(const SearchNode& n) const
{
  const Tunables& t = m_request.tunables;
  const int64_t ix =
      static_cast<int64_t>(std::floor(n.pose.position.x / t.cell)) +
      BIN_CELL_BIAS;
  const int64_t iy =
      static_cast<int64_t>(std::floor(n.pose.position.y / t.cell)) +
      BIN_CELL_BIAS;
  const int64_t ih = static_cast<int64_t>(
      std::floor(math::wrapAnglePositive(n.pose.heading) / t.headingBin));
  const int64_t hb =
      m_towing ? static_cast<int64_t>(std::lround(n.hitch / t.hitchBin)) +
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

  std::reverse(ids.begin(), ids.end());
  Way c;
  c.goal = withShot ? m_goal : -1;
  c.poses.reserve(ids.size() + 1);
  c.g.reserve(ids.size() + 1);
  c.hitch.reserve(ids.size() + 1);
  c.links.reserve(ids.size());

  for (std::size_t k = 0; k < ids.size(); ++k)
  {
    const SearchNode& n = nodes[static_cast<std::size_t>(ids[k])];
    c.poses.push_back(n.pose);
    c.g.push_back(n.g);
    c.hitch.push_back(n.hitch);

    if (k > 0)
      c.links.push_back(m_scratch.prims[static_cast<std::size_t>(n.prim)].segs);
  }

  const std::vector<Segment>& shot = m_scratch.shot;

  if (!withShot || shot.empty() || ids.empty())
    return c;

  const SearchNode& last = nodes[static_cast<std::size_t>(i)];
  Motions::Walk w = walkFrom(last);
  w.cost = 0.0f;
  m_rig.walk(c.poses.back(), shot, m_request.tunables.checkStep, false, w);
  c.links.push_back(shot);
  c.poses.push_back(w.end);
  c.g.push_back(c.g.back() + w.cost);
  c.hitch.push_back(w.hitch);
  return c;
}

SearchNode
HybridAStar::childOf(uint32_t from, const Motions::Walk& w, int32_t prim) const
{
  SearchNode c;
  c.pose = w.end;
  c.hitch = w.hitch;
  c.gear = w.gear;
  c.g = m_scratch.nodes[from].g + w.cost;
  c.escape = w.escape;
  c.cleared = w.cleared;
  c.speed = w.speed;
  c.parent = static_cast<int32_t>(from);
  c.prim = prim;
  return c;
}

bool HybridAStar::grow(const SearchNode& n,
                       glm::vec2 f,
                       glm::vec2 l,
                       const Primitive& prim,
                       Motions::Walk& w)
{
  if (!m_rig.mayDrive(prim.gear) ||
      !m_rig.gearChangeKept(w.gear, prim.gear, w.hitch))
    return false;

  if (prim.lead < prim.segs.size())
    m_rig.startOn(prim.segs[prim.lead], w);

  std::vector<Pose2>& poses = m_scratch.poses;
  std::vector<float>& hitches = m_scratch.hitches;
  poses.clear();
  hitches.clear();
  poses.push_back(n.pose);
  hitches.push_back(w.hitch);
  std::size_t first = 0;
  std::size_t laid = 0;

  // The trailer's angle by THE motion model along each segment, from the
  // node's own: the search's state is the one its way's samples hold.
  for (const Segment& seg : prim.segs)
  {
    if (seg.length <= 0.0f)
      continue;

    const std::size_t end = prim.ends[laid++];
    const int parts = static_cast<int>(end - first);
    TrailerAlong along(m_rig.towed(), seg, w.hitch);
    const auto kept = [&](float was, float now)
    { return m_rig.hitchKept(was, now, seg.gear); };

    for (std::size_t i = first; i < end; ++i)
    {
      const std::optional<float> swung =
          along.to(static_cast<int>(i - first) + 1, parts, kept);

      if (!swung)
        return false;

      const Primitive::Sample& sm = prim.samples[i];
      w.hitch = *swung;
      poses.push_back({n.pose.position + f * sm.p.x + l * sm.p.y,
                       n.pose.heading + sm.turn});
      hitches.push_back(w.hitch);
    }

    first = end;
  }

  std::size_t from = 0;

  for (std::size_t sg = 0; sg < prim.ends.size(); ++sg)
  {
    const std::size_t to = prim.ends[sg];

    if (to > from && !m_rig.clearRange(poses,
                                       hitches,
                                       prim.bend[sg],
                                       std::abs(prim.samples[to - 1].ds),
                                       from,
                                       to))
      return false;

    from = to;
  }

  // Priced once it's found clear, in the same order: a motion that touches
  // is never priced.
  if (!m_rig.priceSteps(poses, hitches, prim.dts, prim.lengths, true, w))
    return false;

  m_rig.settleRoom(poses.back(), hitches.back(), w);
  w.end = poses.back();
  w.end.heading = math::wrapAngle(w.end.heading);
  return true;
}

float HybridAStar::hOf(const SearchNode& n) const
{
  const Heuristic& heur = m_scratch.heur;
  const VehicleModel& v = m_request.vehicle;
  const float top =
      std::min(std::max(v.topSpeed, v.reverseSpeed), m_request.speedCap);
  ProfTimes& prof = profTimes();
  const StopwatchScope<8> timed(prof.lookups, prof.lookupCalls++);
  const float secs = heur.at(n.pose.position);

  if (secs >= UNKNOWN)
    return secs * std::max(m_request.tunables.epsilon, 1.0f);

  // The time lost getting up to speed is reckoned over the way round what's
  // solid, and never over less than the straight line to the nearest goal.
  float straight = INF;

  for (const Goal& g : m_request.goals)
    straight =
        std::min(straight, glm::length(g.pose.position - n.pose.position));

  const float metres = std::isfinite(straight)
                           ? std::max(heur.metresAt(n.pose.position), straight)
                           : heur.metresAt(n.pose.position);

  const float obstacle =
      secs + (metres > 0.0f ? v.speedUpSeconds(n.speed, metres, top) : 0.0f);
  const float table =
      freeSpaceSeconds(m_rig, m_tables, m_request.goals, n.pose, n.hitch);
  return std::max(obstacle, table) * std::max(m_request.tunables.epsilon, 1.0f);
}

void HybridAStar::queue(uint32_t i)
{
  const SearchNode& n = m_scratch.nodes[i];
  m_open.push({n.g + n.h, n.g, i});
}

void HybridAStar::ready()
{
  if (m_ready)
    return;

  m_ready = true;
  const StopwatchScope prof(profTimes().heur);
  Heuristic& heur = m_scratch.heur;
  heur.reset(obstacleFor(m_rig, m_area, m_scratch.seeds, m_cache));

  // Sealed off within the window round the solids and barred ground, no way
  // gets there in it: known before anything is grown. Only from a start that
  // stands clear and to goals that are poses, as a way let off its touches
  // near either end may pass through solid cells, and with steps no longer
  // than the 2D map's cells, so no step jumps one.
  const Tunables& t = m_request.tunables;

  if (!m_startIn && !m_request.goalTest && heur.obstacle() &&
      t.checkStep <= t.heuristicCell &&
      heur.obstacle()->sealedFrom(
          m_rig, m_scratch.seeds, m_request.from.position, m_scratch.walls))
  {
    m_sealed = true;
    return;
  }

  // The rig's free-space table for each goal, made once for every plan of a
  // rig alike.
  if (!m_request.goalTest)
    for (const GoalKind& kind : GoalKind::ofAll(m_request.goals, m_towing))
    {
      const Stopwatch got;
      m_tables.push_back(FreeSpaceTable::shared(m_rig, kind));
      profTimes().tables += got.milliseconds();
    }

  primitivesInto(m_rig, m_scratch.prims);
  SearchNode& root = m_scratch.nodes[0];
  root.h = hOf(root);
  root.key = binOf(root);
  m_scratch.best[root.key] = 0;
  queue(0);
}

bool HybridAStar::shotDue(const SearchNode& n)
{
  if (m_request.goals.empty())
    return false;

  // Nav2 Smac's analytic expansion schedule (Dolgov et al.: more often as
  // the goal nears): once every Tunables::goalShotEvery metres of the
  // closest any pose has come to a goal, but never more often than every
  // Tunables::shotEveryLeast poses, the countdown cut short as soon as a
  // pose comes closer.
  for (const Goal& g : m_request.goals)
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

bool HybridAStar::superseded(uint32_t i) const
{
  const uint32_t* best = m_scratch.best.find(m_scratch.nodes[i].key);
  return best && *best != i;
}

Motions::Walk HybridAStar::walkFrom(const SearchNode& n) const
{
  Motions::Walk w;
  w.hitch = n.hitch;
  w.gear = n.gear;
  w.escape = n.escape;
  w.cleared = n.cleared;
  w.speed = n.speed;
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
