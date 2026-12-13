#include "hybridAStar.h"

#include "engine/core/logger/logger.h"
#include "engine/core/util/stopwatch.h"
#include "engine/core/util/threadPriority.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/navigation/vehicle/motions.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicle/vehicleSearch.h"
#include "heuristic.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <any>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <queue>
#include <span>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

/**
 * Heading maps made on threads of their own at once, at most. Past that a
 * search makes its own when it needs it. The planning pool takes the machine's
 * threads less two, the game's and the render's, so a thread per search on
 * top of it would crowd the game's frame out.
 */
constexpr int HEADING_HELPERS = 1;
/** Poses grown before the heading-aware heuristic is built. */
constexpr uint32_t INFORM_AFTER = 300;

/**
 * Where this thread's searches spend their time, in milliseconds, for
 * PlanStats.
 */
struct ProfTimes
{
  /** Building the heading-aware heuristic, part of `heur`. */
  double heading = 0.0;
  /** Building heuristics. */
  double heur = 0.0;
  /** Pricing the words near a goal. */
  double near = 0.0;
  /** Trying shots. */
  double shot = 0.0;
  /** Laying out shots' words, part of `shot`. */
  double words = 0.0;
};

/** How many heading maps are being made on threads of their own. */
std::atomic<int> headingHelpers{0};
/** This thread's searches' times, handed over by takeProfTimes(). */
thread_local ProfTimes t_prof;

/**
 * One motion primitive: a few metres of a CC turn or a straight, in a gear,
 * with its samples worked out once in its own frame, from the origin facing
 * +X. Growing a node then turns and moves them, with one sine and cosine per
 * node and none per sample, instead of integrating the turn again.
 */
struct Primitive
{
  /** A sample of the primitive, in its own frame. */
  struct Sample
  {
    /** Signed metres of the step to it, less than 0 backing. */
    float ds = 0.0f;
    /** The curvature over the step to it, its middle's. */
    float k = 0.0f;
    /** Where it is. */
    glm::vec2 p{0.0f};
    /** The heading there. */
    float turn = 0.0f;
  };

  /** The bend each segment is looked over with. */
  std::vector<float> bend;
  /** The seconds each sample's step takes on ground of factor 1. */
  std::vector<float> dts;
  /** Each segment's last sample + 1. */
  std::vector<std::size_t> ends;
  /** The gear it drives in, its first segment's. */
  int gear = 1;
  /** Its first segment of any length; segs.size() for none. */
  std::size_t lead = 0;
  /** The metres of each sample's step. */
  std::vector<float> lengths;
  /** Its samples, in its own frame, along every segment in turn. */
  std::vector<Sample> samples;
  /** Its segments, from the origin facing +X. */
  std::vector<Segment> segs;
};

/**
 * Fills a primitive's samples with Motions::steps(), as Motions::walk()
 * drives them.
 * @param rig the vehicle
 * @param prim the primitive, its segments laid
 * @param step metres between samples
 */
void tabulate(const Motions& rig, Primitive& prim, float step)
{
  Pose2 at;
  prim.gear = prim.segs.empty() ? 1 : prim.segs.front().gear;
  prim.lead = prim.segs.size();

  for (std::size_t i = 0; i < prim.segs.size(); ++i)
  {
    const Segment& seg = prim.segs[i];

    if (seg.length <= 0.0f)
      continue;

    prim.lead = std::min(prim.lead, i);
    rig.steps(
        at,
        seg,
        step,
        [&](const Motions::Step& s)
        {
          at = s.at;
          prim.samples.push_back({.ds = static_cast<float>(seg.gear) * s.ds,
                                  .k = s.km,
                                  .p = s.at.position,
                                  .turn = s.at.heading});
          prim.dts.push_back(s.dt);
          prim.lengths.push_back(s.ds);
          return true;
        });
    prim.ends.push_back(prim.samples.size());
    prim.bend.push_back(std::max(std::abs(seg.k0), std::abs(seg.k1)));
  }
}

/**
 * The search's motions from a pose: a straight and turns at the two
 * tightest curvature levels either way, in each gear it may drive.
 * @param rig the vehicle
 * @return the primitives, tabulated at Tunables::checkStep
 */
std::vector<Primitive> primitivesFor(const Motions& rig)
{
  std::vector<Primitive> out;
  const float straight = 1.5f;

  for (int gear : {1, -1})
  {
    if (gear < 0 && rig.forwardOnly)
      continue;

    Primitive line;
    line.segs = {{gear, straight, 0.0f, 0.0f}};
    out.push_back(std::move(line));

    for (std::size_t li = 0; li < 2; ++li)
    {
      // About two metres: the clothoids in and out, and an arc to make it up.
      const Steering& st = rig.levels[li];
      const float arc = std::max(0.0f, 2.0f - 2.0f * st.clothoidLength());
      const float deflection = 2.0f * st.clothoidTurn() + arc * st.kappa();

      for (int sense : {1, -1})
      {
        Primitive p;

        if (st.turn(deflection, sense, gear, true, true, p.segs))
          out.push_back(std::move(p));
      }
    }
  }

  for (Primitive& p : out)
    tabulate(rig, p, rig.q.tunables.checkStep);

  return out;
}

/** A pose the search has reached. */
struct Node
{
  /**
   * Which of the way's start shapes a step has been clear of, as
   * Motions::Walk::cleared keeps them.
   */
  uint64_t cleared = 0;
  /** Metres left to get out of a touch it started in. */
  float escape = 0.0f;
  /** Seconds to it from the start. */
  float g = 0.0f;
  /** The gear it came in, 0 for the root. */
  int gear = 0;
  /** Its heuristic's seconds to the goal, weighted. */
  float h = 0.0f;
  /** The trailer's angle on its hitch. */
  float hitch = 0.0f;
  /** Its search bin, as keyOf() gives it. */
  uint64_t key = 0;
  /** The node it was grown from; -1 for the root. */
  int32_t parent = -1;
  /** Where it is. */
  Pose2 pose;
  /**
   * The primitive it came by: -1 for the root, -2 - k for the k-th extra shot.
   */
  int32_t prim = -1;
};

/**
 * A node's search bin: Tunables::cell and headingBin, both doubled in the
 * open, where nothing needs lining up finely and the fine bins only multiply
 * the poses grown.
 * @param n the node
 * @param t the tunables
 * @param towing whether the trailer's angle is binned too
 * @param open whether no solid is within the rig's reach and openClear
 * @return the bin's key
 */
uint64_t keyOf(const Node& n, const Tunables& t, bool towing, bool open)
{
  const float cell = open ? 2.0f * t.cell : t.cell;
  const float bin = open ? 2.0f * t.headingBin : t.headingBin;
  const int64_t ix =
      static_cast<int64_t>(std::floor(n.pose.position.x / cell)) + (1 << 19);
  const int64_t iy =
      static_cast<int64_t>(std::floor(n.pose.position.y / cell)) + (1 << 19);
  const int64_t ih = static_cast<int64_t>(std::floor(
                         math::wrapAnglePositive(n.pose.heading) / bin)) +
                     (open ? 64 : 0);
  const int64_t hb =
      towing ? static_cast<int64_t>(std::lround(n.hitch / t.hitchBin)) + 15 : 0;
  return (static_cast<uint64_t>(ix & 0xFFFFF) << 44) |
         (static_cast<uint64_t>(iy & 0xFFFFF) << 24) |
         (static_cast<uint64_t>(ih & 0x7F) << 17) |
         (static_cast<uint64_t>(hb & 0x1F) << 12) | (n.gear > 0 ? 1u : 0u);
}

/**
 * The search, resumable: run() grows poses up to a budget and stops; out of
 * budget, run() again with more goes on where it stopped.
 */
class HybridAStar : public ISearch
{
public:
  /**
   * Sets the search up from where the context's request starts.
   * @param ctx the vehicle, where to look, and what one plan's searches share
   */
  explicit HybridAStar(const SearchContext& ctx)
      : m_area(ctx.area), m_corridor(ctx.corridor), m_q(ctx.motions.q),
        m_rig(ctx.motions), m_rootShots(ctx.rootShots), m_vias(ctx.vias)
  {
    if (ctx.kept)
    {
      if (!ctx.kept->has_value())
        ctx.kept->emplace<HeuristicCache>();

      m_cache = std::any_cast<HeuristicCache>(ctx.kept);
    }

    m_viaDone.assign(m_vias.size(), 0);
    Node root;
    root.pose = m_q.from;
    root.hitch = m_q.hitch;
    root.escape = m_rig.standsClear(m_q.from, m_q.hitch) ? 0.0f : ESCAPE_REACH;
    m_startIn =
        root.escape > 0.0f ? m_rig.startOf(m_q.from, m_q.hitch, {}) : nullptr;

    if (!m_startIn)
      root.escape = 0.0f;

    m_nodes.push_back(root);
  }

  HybridAStar(const HybridAStar&) = delete;

  ~HybridAStar() override
  {
    if (m_heading && m_heading->worker.joinable())
    {
      m_heading->stop = true;
      m_heading->worker.join();
    }
  }

  HybridAStar& operator=(const HybridAStar&) = delete;

  Way bestSoFar() const override { return chainTo(m_closest, false); }

  /**
   * What hems it in: what the motions out of the poses nearest the goal by
   * the heuristic run into, a handful, each collider once.
   * @return the solids met
   */
  std::vector<Space::Hit> blockers() const override
  {
    std::vector<Space::Hit> out;
    std::vector<uint32_t> order(m_nodes.size());

    for (uint32_t k = 0; k < order.size(); ++k)
      order[k] = k;

    const std::size_t look = std::min<std::size_t>(order.size(), 12);
    std::partial_sort(order.begin(),
                      order.begin() + static_cast<std::ptrdiff_t>(look),
                      order.end(),
                      [&](uint32_t x, uint32_t y) {
                        return m_nodes[x].h != m_nodes[y].h
                                   ? m_nodes[x].h < m_nodes[y].h
                                   : x < y;
                      });
    const void* body = m_rig.probe(false, 0.05f, 0.04f);
    const void* tow =
        m_q.vehicle.trailer ? m_rig.probe(true, 0.05f, 0.04f) : nullptr;

    for (std::size_t o = 0; o < look && out.size() < 8; ++o)
    {
      const Node& c = m_nodes[order[o]];

      for (const Primitive& p : m_prims)
      {
        Pose2 at = c.pose;
        float hitch = c.hitch;

        for (const Segment& seg : p.segs)
        {
          const int n =
              std::max(1, static_cast<int>(std::ceil(seg.length / 0.1f)));
          const float ds = seg.length / static_cast<float>(n);
          const float dkds =
              seg.length > 0 ? (seg.k1 - seg.k0) / seg.length : 0;
          bool hitHere = false;

          for (int i = 0; i < n && !hitHere; ++i)
          {
            const float k0 = seg.k0 + dkds * ds * static_cast<float>(i);
            at = advance(at, {seg.gear, ds, k0, k0 + dkds * ds}, ds);

            if (m_q.vehicle.trailer)
              hitch = hitchStep(*m_q.vehicle.trailer,
                                hitch,
                                static_cast<float>(seg.gear) * ds,
                                k0 + 0.5f * dkds * ds);

            std::optional<Space::Hit> h =
                body ? m_rig.space.hit(body, at) : std::nullopt;

            if (!h && tow)
              h = m_rig.space.hit(
                  tow, trailerPose(*m_q.vehicle.trailer, at, hitch));

            if (!h)
              continue;

            hitHere = true;

            if (std::none_of(out.begin(),
                             out.end(),
                             [&](const Space::Hit& x)
                             { return x.id == h->id; }))
              out.push_back(*h);
          }

          if (hitHere)
            break;
        }
      }
    }

    return out;
  }

  void describe(PlanStats& s) const override
  {
    s.ways = m_ways;
    s.firstAt = m_shotAt;
    s.bestAt = m_bestAt;
    s.firstSeconds = m_ways ? m_firstCost : 0.0f;
    s.bestSeconds = m_ways ? m_shotCost : 0.0f;
  }

  Way found() const override { return chainTo(m_found, true); }

  uint32_t grown() const override { return m_grown; }

  bool leftArea() const override { return m_leftArea; }

  std::vector<Pose2>
  reachedNear(glm::vec2 at, float radius, std::size_t most) const override
  {
    std::vector<std::pair<float, uint32_t>> near;

    for (uint32_t i = 0; i < m_nodes.size(); ++i)
    {
      const float d = glm::length(m_nodes[i].pose.position - at);

      if (d <= radius && m_nodes[i].escape <= 0.0f)
        near.emplace_back(d, i);
    }

    const std::size_t keep = std::min(most, near.size());
    std::partial_sort(near.begin(),
                      near.begin() + static_cast<std::ptrdiff_t>(keep),
                      near.end());
    std::vector<Pose2> out;
    out.reserve(keep);

    for (std::size_t k = 0; k < keep; ++k)
      out.push_back(m_nodes[near[k].second].pose);

    return out;
  }

  Status run(uint32_t budget) override
  {
    const Tunables& t = m_q.tunables;
    const bool towing = m_q.vehicle.trailer.has_value();

    if (!m_ready && !m_q.goals.empty())
      tryShots(0);

    ready();

    while (!m_open.empty())
    {
      if (m_grown >= budget)
        return m_shotCost < INF ? Status::Found : Status::Budget;

      if (m_shotCost < INF && m_grown >= m_shotAt + t.improveNodes)
        return Status::Found;

      if (m_q.cancel && m_q.cancel->load(std::memory_order_relaxed))
        return Status::Budget;

      const auto [f, g, i] = m_open.top();
      m_open.pop();

      // A pose a cheaper one has taken its bin from since it was queued is
      // skipped, and the cheaper one is grown in its stead: lazy deletion.
      if (superseded(i))
        continue;

      // A shot's found a way: a pose that can't beat it all told, its time so
      // far and at least what's left, is never grown; the way is taken when
      // none is left that could. At least what's left: the heuristic's lower
      // bounds only, the 2D map's and the turning's unweighted, not its
      // near-goal words, which a manoeuvre of several cusps can beat. Keeping
      // room, the 2D map is about that rather than a strict bound.
      if (m_shotCost < INF &&
          m_nodes[i].g + std::max(m_heur.at(m_nodes[i].pose.position),
                                  m_heur.headingAt(
                                      m_nodes[i].pose, m_nodes[i].gear)) >=
              m_shotCost)
        continue;

      ++m_grown;

      if (!m_informed && m_grown >= INFORM_AFTER)
      {
        // It's priced again with the rest.
        m_open.push({f, g, i});
        inform();

        if (m_outside)
        {
          if (m_shotCost < INF)
            return Status::Found;

          m_leftArea = true;
          return Status::Exhausted;
        }

        continue;
      }

      const Node n = m_nodes[i];

      if (n.h < m_nodes[static_cast<std::size_t>(m_closest)].h)
        m_closest = static_cast<int32_t>(i);

      if (m_q.goalTest && n.escape <= 0.0f && m_q.goalTest(n.pose))
      {
        m_found = static_cast<int32_t>(i);
        m_shot.clear();
        m_foundHitch = n.hitch;
        return Status::Found;
      }

      // Shots are tried often near a goal, and now and then far off.
      if (!m_q.goals.empty())
      {
        float dist = 1e9f;

        for (const Goal& gl : m_q.goals)
          dist =
              std::min(dist, glm::length(gl.pose.position - n.pose.position));

        const uint32_t every =
            dist < 15.0f
                ? 2u
                : static_cast<uint32_t>(std::max(1.0f, dist / t.goalShotEvery));
        // Far off, with the quickest way round things much longer than
        // straight there, a shot can't make it.
        const bool hopeless =
            dist >= 15.0f && !m_heur.none() &&
            m_heur.metresAt(n.pose.position) > 1.3f * dist + 4.0f;

        if (!hopeless && m_grown % every == 0)
          tryShots(i);
      }

      if (!m_vias.empty() && m_grown % 3 == 0)
        tryVias(i);

      const glm::vec2 fw = math::directionOf(n.pose.heading);
      const glm::vec2 lw{-fw.y, fw.x};

      for (std::size_t p = 0; p < m_prims.size(); ++p)
      {
        Motions::Walk w;
        w.hitch = n.hitch;
        w.gear = n.gear;
        w.escape = n.escape;
        w.cleared = n.cleared;
        w.startIn = m_startIn;

        // Getting out of a touch goes pose by pose, by the general walk.
        if (n.escape > 0.0f
                ? !m_rig.walk(n.pose, m_prims[p].segs, t.checkStep, true, w)
                : !grow(n, fw, lw, m_prims[p], w))
          continue;

        Node c;
        c.pose = w.end;
        c.hitch = w.hitch;
        c.gear = w.gear;
        c.g = n.g + w.cost;
        c.escape = w.escape;
        c.cleared = w.cleared;
        c.parent = static_cast<int32_t>(i);
        c.prim = static_cast<int32_t>(p);

        if (!m_heur.contains(c.pose.position))
        {
          m_leftArea = true;
          continue;
        }

        c.h = hOf(c.pose, c.gear);
        c.key = keyOf(c, t, towing, m_heur.isOpen(c.pose.position));
        const auto it = m_best.find(c.key);

        if (it != m_best.end() && m_nodes[it->second].g <= c.g)
          continue;

        const uint32_t idx = static_cast<uint32_t>(m_nodes.size());
        m_nodes.push_back(c);
        m_best[c.key] = idx;
        m_open.push({c.g + c.h, c.g, idx});
      }
    }

    return m_shotCost < INF ? Status::Found : Status::Exhausted;
  }

  uint32_t shots() const override { return m_shots; }

private:
  /**
   * The heading-aware map, made on a thread of its own from the moment the
   * search starts, as it needs nothing the search does: ready, or nearly, by
   * the time the search has grown INFORM_AFTER poses, instead of the search
   * standing while it's made. It's the same map either way, so the search is
   * the same.
   */
  struct Heading
  {
    /** Whether the map was made, set by the worker before it ends. */
    bool made = false;
    /** The map, the heuristic's inputs it's made from to begin with. */
    Heuristic map;
    /** Set to stop the worker early, the search being over. */
    std::atomic<bool> stop{false};
    /** The thread making it. */
    std::thread worker;
  };

  /** An open node: its f, its g and its index. */
  using Item = std::tuple<float, float, uint32_t>;

  /**
   * Adds a node a shot got to, grown whatever else is in its bin, as it lines
   * up exactly where it was aimed, which superseded() allows for.
   * @param from the node shot from
   * @param at where the shot got to
   * @param word the shot
   * @param w the shot's walk, carried on from `from`
   */
  void addShot(uint32_t from,
               Pose2 at,
               std::span<const Segment> word,
               const Motions::Walk& w)
  {
    Node c;
    c.pose = at;
    c.hitch = w.hitch;
    c.gear = w.gear;
    c.g = m_nodes[from].g + w.cost;
    c.escape = w.escape;
    c.cleared = w.cleared;
    c.parent = static_cast<int32_t>(from);
    c.prim = -2 - static_cast<int32_t>(m_extra.size());
    m_extra.emplace_back(word.begin(), word.end());
    c.h = hOf(c.pose, c.gear);
    c.key = keyOf(c,
                  m_q.tunables,
                  m_q.vehicle.trailer.has_value(),
                  m_heur.isOpen(c.pose.position));
    const uint32_t idx = static_cast<uint32_t>(m_nodes.size());
    m_nodes.push_back(c);

    if (const auto it = m_best.find(c.key);
        it == m_best.end() || m_nodes[it->second].g > c.g)
      m_best[c.key] = idx;

    m_open.push({c.g + c.h, c.g, idx});
  }

  /**
   * Whether a shot of at least some seconds from a node can't beat the way
   * found, which offer() would turn down, so it isn't walked. It allows a hair
   * over, so the walk's own sum of the same times never comes in under it.
   * @param from the node shot from
   * @param least the least seconds the shot takes
   * @return true when it can't beat the way found
   */
  bool cantBeat(uint32_t from, float least) const
  {
    return m_shotCost < INF &&
           m_nodes[from].g + least > m_shotCost * 1.001f + 1.0e-3f;
  }

  /**
   * The way to a node: the primitives' and shots' segments, and the shot into
   * the goal when it's the way found.
   * @param i the node
   * @param withShot whether the way found's shot into its goal is added
   * @return the way
   */
  Way chainTo(int32_t i, bool withShot) const
  {
    std::vector<int32_t> ids;

    for (int32_t k = i; k >= 0; k = m_nodes[static_cast<std::size_t>(k)].parent)
      ids.push_back(k);

    std::reverse(ids.begin(), ids.end());
    Way c;
    c.goal = withShot ? m_goal : -1;

    for (std::size_t k = 0; k < ids.size(); ++k)
    {
      const Node& n = m_nodes[static_cast<std::size_t>(ids[k])];
      c.poses.push_back(n.pose);
      c.g.push_back(n.g);
      c.hitch.push_back(n.hitch);

      if (k > 0)
        c.links.push_back(n.prim >= 0
                              ? m_prims[static_cast<std::size_t>(n.prim)].segs
                              : m_extra[static_cast<std::size_t>(-2 - n.prim)]);
    }

    if (withShot && !m_shot.empty())
    {
      Motions::Walk w;
      w.hitch = c.hitch.back();
      w.gear = m_nodes[static_cast<std::size_t>(i)].gear;
      m_rig.walk(c.poses.back(), m_shot, m_q.tunables.checkStep, false, w);
      c.links.push_back(m_shot);
      c.poses.push_back(m_q.goals[static_cast<std::size_t>(m_goal)].pose);
      c.g.push_back(c.g.back() + w.cost);
      c.hitch.push_back(w.hitch);
    }

    return c;
  }

  /**
   * Drives a primitive from a node: its poses from the table, checked and
   * priced as Motions::walk() does, by the same functions.
   * @param n the node
   * @param f the way it faces
   * @param l its left
   * @param prim the primitive
   * @param w the walk, carried on from the node; its end is the new pose
   * @return false if the primitive touches, passes the trailer's limits or
   * meets barred ground
   */
  bool grow(const Node& n,
            glm::vec2 f,
            glm::vec2 l,
            const Primitive& prim,
            Motions::Walk& w)
  {
    if (m_rig.forwardOnly && prim.gear < 0)
      return false;

    if (prim.lead < prim.segs.size())
      m_rig.startOn(prim.segs[prim.lead], w);

    m_poses.clear();
    m_hitches.clear();
    m_poses.push_back(n.pose);
    m_hitches.push_back(w.hitch);

    for (const Primitive::Sample& sm : prim.samples)
    {
      const float was = w.hitch;
      w.hitch = m_rig.hitchAfter(w.hitch, sm.ds, sm.k);

      if (!m_rig.hitchKept(was, w.hitch, prim.gear, w.slack))
        return false;

      m_poses.push_back({n.pose.position + f * sm.p.x + l * sm.p.y,
                         n.pose.heading + sm.turn});
      m_hitches.push_back(w.hitch);
    }

    std::size_t from = 0;

    for (std::size_t sg = 0; sg < prim.ends.size(); ++sg)
    {
      const std::size_t to = prim.ends[sg];

      if (to > from && !m_rig.clearRange(m_poses,
                                         m_hitches,
                                         prim.bend[sg],
                                         std::abs(prim.samples[to - 1].ds),
                                         from,
                                         to))
        return false;

      from = to;
    }

    // Priced once it's found clear, in the same order: a motion that touches
    // is never priced.
    if (!m_rig.priceSteps(m_poses, m_hitches, prim.dts, prim.lengths, true, w))
      return false;

    m_rig.settleRoom(m_poses.back(), m_hitches.back(), w);
    w.end = m_poses.back();
    w.end.heading = math::wrapAngle(w.end.heading);
    return true;
  }

  /**
   * A pose's heuristic, weighted: the most of the 2D part, the heading-aware
   * part and, near a goal, the quickest word there.
   * @param p the pose
   * @param gear the gear it drives in now, 0 standing
   * @return seconds times Tunables::searchWeight
   */
  float hOf(Pose2 p, int gear = 0)
  {
    float h = std::max(m_heur.at(p.position), m_heur.headingAt(p, gear));

    // Near a goal its turning matters: the quickest word there, unchecked,
    // remembered per fine bin, as many poses come close to each other.
    for (std::size_t gi = 0; gi < m_q.goals.size(); ++gi)
    {
      const Goal& g = m_q.goals[gi];

      if (glm::length(g.pose.position - p.position) >= 4.0f * m_rig.minRadius)
        continue;

      const uint64_t key =
          (static_cast<uint64_t>(gi) << 52) ^
          (static_cast<uint64_t>(
               static_cast<int64_t>(std::floor(p.position.x / 0.1f)) & 0xFFFFF)
           << 32) ^
          (static_cast<uint64_t>(
               static_cast<int64_t>(std::floor(p.position.y / 0.1f)) & 0xFFFFF)
           << 12) ^
          static_cast<uint64_t>(
              std::floor(math::wrapAnglePositive(p.heading) / 0.01f));
      float least = INF;

      if (const auto it = m_near.find(key); it != m_near.end())
        least = it->second;
      else
      {
        const StopwatchScope prof(t_prof.near);
        Steering::Words w;
        w.reverse = !m_rig.forwardOnly;
        w.cusps = !m_rig.forwardOnly;
        // The three-point turns are taken, not the C|CSCs, and every word
        // however it arrives: the words with cusps are sampled too sparsely
        // to bound one asked to arrive in a gear.
        w.cuspSamples = 0;
        m_rig.levels[0].paths(p,
                              g.pose,
                              w,
                              [&](std::span<const Segment> word) {
                                least = std::min(least, m_rig.estimate(word));
                              });
        m_near.emplace(key, least);
      }

      if (std::isfinite(least))
        h = std::max(h, least);
    }

    return h * m_q.tunables.searchWeight;
  }

  /**
   * Builds the heading-aware heuristic, once the search has grown
   * INFORM_AFTER poses, which a plain way never needs, and prices every pose
   * waiting again with it.
   */
  void inform()
  {
    m_informed = true;
    const StopwatchScope prof(t_prof.heur);
    const StopwatchScope heading(t_prof.heading);
    std::vector<Pose2> seeds;

    for (const Goal& g : m_q.goals)
      seeds.push_back(g.pose);

    if (m_heading)
    {
      m_heading->worker.join();

      if (m_heading->made)
        m_heur.takeHeading(std::move(m_heading->map));
      else
        m_heur.buildHeading(m_rig, seeds, m_q.from);

      m_heading.reset();
    }
    else
      m_heur.buildHeading(m_rig, seeds, m_q.from);

    // When its motions never got from the goals to the start in the area, and
    // ran into the area's edge, the way is likely outside it and searching on
    // here only floods. The search ends here as if it had left the area, and
    // the planner widens it. That's never a proof: the planner says "no way"
    // only when the area is everything there is. It isn't done when the area
    // is the planner's widest already: everything there is, and 30 m round it
    // and the trip.
    if (!m_heur.nearStart && m_heur.metEdge)
    {
      const Rect widest = searchBounds(m_q);
      m_outside = m_area.lo.x > widest.lo.x + 1.0f ||
                  m_area.lo.y > widest.lo.y + 1.0f ||
                  m_area.hi.x < widest.hi.x - 1.0f ||
                  m_area.hi.y < widest.hi.y - 1.0f;
    }

    std::vector<Item> waiting;
    waiting.reserve(m_open.size() + 1);

    while (!m_open.empty())
    {
      waiting.push_back(m_open.top());
      m_open.pop();
    }

    for (const auto& [f, g, i] : waiting)
    {
      if (superseded(i))
        continue;

      Node& n = m_nodes[i];
      n.h = hOf(n.pose, n.gear);
      m_open.push({n.g + n.h, n.g, i});
    }
  }

  /**
   * Offers a shot that gets to a goal: the way found if it's the quickest yet,
   * all told: to its node, the shot, and braking to a stand at the goal, as
   * the speed profile has it.
   * @param from the node shot from
   * @param word the shot
   * @param w the shot's walk
   * @param gi the goal it gets to
   * @return true when it's the way found now
   */
  bool offer(uint32_t from,
             std::vector<Segment> word,
             const Motions::Walk& w,
             int gi)
  {
    const float stop = stopOf(word);
    const float total = m_nodes[from].g + w.cost + stop;

    if (total >= m_shotCost)
      return false;

    if (m_shotCost == INF)
    {
      m_shotAt = m_grown;
      m_firstCost = total;
    }

    ++m_ways;
    m_bestAt = m_grown;
    m_shotCost = total;
    m_found = static_cast<int32_t>(from);
    m_shot = std::move(word);
    m_goal = gi;
    m_foundHitch = w.hitch;
    return true;
  }

  /**
   * Whether a word is worth checking: its reference point never in a cell
   * where it certainly touches. It's cheap, with no boxes and no trailer.
   * @param from where the word starts
   * @param word the word
   * @return false when it certainly touches
   */
  bool plausible(Pose2 from, std::span<const Segment> word) const
  {
    Pose2 at = from;

    for (const Segment& seg : word)
    {
      if (seg.length <= 0.0f)
        continue;

      const int n = std::max(1, static_cast<int>(std::ceil(seg.length / 0.5f)));
      const float ds = seg.length / static_cast<float>(n);
      const float dkds = (seg.k1 - seg.k0) / seg.length;

      for (int i = 0; i < n; ++i)
      {
        const float k0 = seg.k0 + dkds * ds * static_cast<float>(i);
        at = advance(at, {seg.gear, ds, k0, k0 + dkds * ds}, ds);

        if (m_heur.blocked(at.position))
          return false;
      }
    }

    return true;
  }

  /**
   * Builds the heuristic and the primitives, and grows the start: only once a
   * search is needed, so a plain way the first shot finds costs neither.
   */
  void ready()
  {
    if (m_ready)
      return;

    m_ready = true;
    const StopwatchScope prof(t_prof.heur);
    std::vector<Pose2> seeds;

    for (const Goal& g : m_q.goals)
      seeds.push_back(g.pose);

    m_heur.flat =
        flatFor(m_rig, m_area, seeds, m_corridor, m_q.corridorWidth, m_cache);

    if (!seeds.empty() && headingHelpers.fetch_add(1) < HEADING_HELPERS)
    {
      m_heading = std::make_unique<Heading>();
      m_heading->map = m_heur.headingInputs();
      Heading* job = m_heading.get();
      try
      {
        job->worker = std::thread(
            [job, seeds, this]
            {
              // Planning runs at the planning workers' lower priority.
              lowerThisThreadPriority();

              // A map that fails here is made again on the search's thread.
              try
              {
                job->map.buildHeading(m_rig, seeds, m_q.from, &job->stop);
                job->made = !job->stop.load();
              }
              catch (...)
              {
                LOG_WARN("Navigation: a heading map failed on its own thread; "
                         "the search makes it again");
                job->made = false;
              }

              --headingHelpers;
            });
      }
      catch (...)
      {
        LOG_WARN("Navigation: no thread could be made for a heading map; the "
                 "search makes it when it's needed");
        m_heading.reset();
        --headingHelpers;
      }
    }
    else if (!seeds.empty())
      --headingHelpers;

    m_prims = primitivesFor(m_rig);
    Node& root = m_nodes[0];
    root.h = hOf(root.pose);
    root.key = keyOf(root,
                     m_q.tunables,
                     m_q.vehicle.trailer.has_value(),
                     m_heur.isOpen(root.pose.position));
    m_best[root.key] = 0;
    m_open.push({root.h, 0.0f, 0});
    tryRootShots();
  }

  /**
   * The time braking to a stand at the end of a word, as the speed profile
   * has it.
   * @param word the word
   * @return seconds
   */
  float stopOf(std::span<const Segment> word) const
  {
    for (auto it = word.rbegin(); it != word.rend(); ++it)
      if (it->length > 0.0f)
        return m_q.vehicle.stopSeconds(
            m_rig.speedFor(it->gear, it->k1, (it->k1 - it->k0) / it->length));

    return 0.0f;
  }

  /**
   * Whether a node has lost its bin to a cheaper pose since it was queued.
   * Never a shot's, addShot()'s: it lines up exactly where it was aimed, as
   * through a gap, which the bin's other poses may not, so it's grown
   * whatever else is in its bin.
   * @param i the node
   * @return true when a cheaper pose holds its bin
   */
  bool superseded(uint32_t i) const
  {
    if (m_nodes[i].prim < -1)
      return false;

    const auto it = m_best.find(m_nodes[i].key);
    return it != m_best.end() && it->second != i;
  }

  /**
   * Motions::wordsInto(), timed into PlanStats::wordsMs, into one of the
   * search's own lists.
   * @param a where the words start
   * @param b where they end
   * @param cusps whether words with cusps are laid too
   * @param cuspSamples how many first turns each way the words with cusps try
   * @param list which of the search's two lists to lay them in
   * @return the words, cheapest first
   */
  const Motions::WordList&
  timedWords(Pose2 a, Pose2 b, bool cusps, int cuspSamples, int list = 0) const
  {
    const StopwatchScope prof(t_prof.words);
    Motions::WordList& out = m_wordLists[list];
    m_rig.wordsInto(a, b, cusps, cuspSamples, out);
    return out;
  }

  /**
   * Shoots from the start at each of SearchContext::rootShots: a node at each
   * a shot gets to. A way the search from the other end finishes with a shot
   * from there is retraced from here, so a goal-side search from a stand
   * entered only by a curve no primitive follows still gets out of it.
   */
  void tryRootShots()
  {
    const StopwatchScope prof(t_prof.shot);
    // A copy: adding nodes moves them.
    const Node root = m_nodes[0];

    for (const Pose2& target : m_rootShots)
    {
      if (!m_heur.contains(target.position))
        continue;

      int tried = 0;
      const Motions::WordList& words = timedWords(root.pose, target, false, 0);

      for (std::size_t wi = 0; wi < words.size() && tried < 3; ++wi)
      {
        const std::span<const Segment> word = words.at(wi);

        if (!plausible(root.pose, word))
          continue;

        ++tried;
        ++m_shots;
        Motions::Walk w;
        w.hitch = root.hitch;
        w.gear = root.gear;
        w.escape = root.escape;
        w.cleared = root.cleared;
        w.startIn = m_startIn;

        if (!m_rig.walk(root.pose, word, m_q.tunables.checkStep, true, w) ||
            !arrives(w.end, target))
          continue;

        addShot(0, target, word, w);
        break;
      }
    }
  }

  /**
   * Shoots from a node at the goals, offering each shot that gets there with
   * offer(). It shoots once per search bin, as another pose in the same bin
   * shoots the same.
   * @param from the node shot from
   * @return true when a shot became the way found
   */
  bool tryShots(uint32_t from)
  {
    const StopwatchScope prof(t_prof.shot);
    const Node& n = m_nodes[from];

    if (!m_shotFrom
             .insert(
                 keyOf(n, m_q.tunables, m_q.vehicle.trailer.has_value(), false))
             .second)
      return false;

    bool offered = false;

    for (std::size_t gi = 0; gi < m_q.goals.size(); ++gi)
    {
      const Goal& g = m_q.goals[gi];
      int tried = 0;
      // Words with cusps are laid only close to the goal: further off the
      // search turns round on its own, and they're most of the words' cost.
      const bool close = glm::length(g.pose.position - n.pose.position) <
                         4.0f * m_rig.minRadius;
      // When none of them could beat the way found, even straight there flat
      // out, nothing is looked at: the offers are the same by construction.
      const bool direct =
          !cantBeat(from, m_rig.leastTime(n.pose.position, g.pose.position));
      const Motions::WordList* words =
          direct ? &timedWords(n.pose, g.pose, close, 2) : nullptr;

      for (std::size_t wi = 0; words && wi < words->size(); ++wi)
      {
        const std::span<const Segment> word = words->at(wi);

        // A goal to be come to in one gear takes only words ending in it.
        if (!arrivesAsAsked(g, word, m_rig.length))
          continue;

        if (tried++ >= 3)
          break;

        // offer() would turn it down, walked or not.
        if (cantBeat(from, m_rig.leastTime(word) + stopOf(word)))
          continue;

        if (!plausible(n.pose, word))
          continue;

        ++m_shots;
        Motions::Walk w;
        w.hitch = n.hitch;
        w.gear = n.gear;
        w.escape = n.escape;
        w.cleared = n.cleared;
        w.startIn = m_startIn;

        if (!m_rig.walk(n.pose, word, m_q.tunables.checkStep, true, w) ||
            !arrives(w.end, g.pose))
          continue;

        if (g.hitch &&
            std::abs(math::wrapAngle(w.hitch - *g.hitch)) > g.hitchTolerance)
          continue;

        offered = offer(from,
                        std::vector<Segment>(word.begin(), word.end()),
                        w,
                        static_cast<int>(gi)) ||
                  offered;
      }

      // Its approach, as a driver parks in a bay: a goal hemmed in, in a shed
      // or a gap, is reached straight in, the way it faces or backing in, from
      // its lined-up pose a turn or two out in the open: a shot there and the
      // straight on, both walked as any. Without it, a goal with room to turn
      // only straight out of it floods the search round it.
      if (!close)
        continue;

      const glm::vec2 f(std::cos(g.pose.heading), std::sin(g.pose.heading));
      // Asked to come to it in a gear, the straight in is at least the rig's
      // length, the whole rig coming in that way.
      const float out = g.arriveGear != 0
                            ? std::max(2.0f * m_rig.minRadius, m_rig.length)
                            : 2.0f * m_rig.minRadius;

      for (const int gear : {1, -1})
      {
        if ((gear < 0 && m_rig.forwardOnly) ||
            (g.arriveGear != 0 && gear != g.arriveGear))
          continue;

        // It lines up behind the goal to drive in forward, ahead of it to back
        // in.
        const Pose2 lined{
            g.pose.position - f * (out * static_cast<float>(gear)),
            g.pose.heading};
        const Segment in{gear, out, 0.0f, 0.0f};

        // Nothing here can be offered when not even straight to where it lines
        // up and in could beat the way found.
        if (cantBeat(from,
                     m_rig.leastTime(n.pose.position, lined.position) +
                         m_rig.leastTime(std::span<const Segment>(&in, 1)) +
                         stopOf(std::span<const Segment>(&in, 1))))
          continue;

        Motions::Walk last;
        last.gear = gear;

        if (!m_rig.walk(lined,
                        std::span<const Segment>(&in, 1),
                        m_q.tunables.checkStep,
                        true,
                        last) ||
            !arrives(last.end, g.pose))
          continue;

        int triedIn = 0;
        const Motions::WordList& inWords =
            timedWords(n.pose, lined, true, 2, 1);

        for (std::size_t wi = 0; wi < inWords.size(); ++wi)
        {
          const std::span<const Segment> word = inWords.at(wi);

          if (triedIn++ >= 3)
            break;

          if (!plausible(n.pose, word))
            continue;

          ++m_shots;
          std::vector<Segment> whole(word.begin(), word.end());
          whole.push_back(in);
          Motions::Walk w;
          w.hitch = n.hitch;
          w.gear = n.gear;
          w.escape = n.escape;
          w.cleared = n.cleared;
          w.startIn = m_startIn;

          if (!m_rig.walk(n.pose, whole, m_q.tunables.checkStep, true, w) ||
              !arrives(w.end, g.pose))
            continue;

          if (g.hitch &&
              std::abs(math::wrapAngle(w.hitch - *g.hitch)) > g.hitchTolerance)
            continue;

          offered =
              offer(from, std::move(whole), w, static_cast<int>(gi)) || offered;
          break;
        }
      }
    }

    return offered;
  }

  /**
   * Shoots at the next gap's middle ahead, the nearest to the goal still
   * behind the node's heuristic, within reach: a node there, lined up through
   * it.
   * @param from the node shot from
   */
  void tryVias(uint32_t from)
  {
    const StopwatchScope prof(t_prof.shot);
    const Node& n = m_nodes[from];
    const float hn = m_heur.at(n.pose.position);
    std::size_t v = m_vias.size();
    float vh = -1.0f;

    for (std::size_t k = 0; k < m_vias.size(); ++k)
    {
      const float hk = m_heur.at(m_vias[k].position);
      const float d = glm::length(m_vias[k].position - n.pose.position);

      if (m_viaDone[k] || hk >= hn || d > 14.0f || d < 1.0f)
        continue;

      if (hk > vh)
      {
        vh = hk;
        v = k;
      }
    }

    if (v < m_vias.size())
    {
      int tried = 0;
      const Motions::WordList& words = timedWords(n.pose, m_vias[v], false, 10);

      for (std::size_t wi = 0; wi < words.size(); ++wi)
      {
        const std::span<const Segment> word = words.at(wi);

        if (std::any_of(word.begin(),
                        word.end(),
                        [](const Segment& sg) { return sg.gear < 0; }))
          continue;

        if (tried++ >= 2)
          break;

        if (!plausible(n.pose, word))
          continue;

        ++m_shots;
        Motions::Walk w;
        w.hitch = n.hitch;
        w.gear = n.gear;
        w.escape = n.escape;
        w.cleared = n.cleared;
        w.startIn = m_startIn;

        if (!m_rig.walk(n.pose, word, m_q.tunables.checkStep, true, w) ||
            !arrives(w.end, m_vias[v]))
          continue;

        addShot(from, m_vias[v], word, w);
        m_viaDone[v] = 1;
        break;
      }
    }
  }

  /** The area the search keeps within. */
  Rect m_area;
  /** The cheapest node in each search bin. */
  std::unordered_map<uint64_t, uint32_t> m_best;
  /** Poses grown when the best way was found. */
  uint32_t m_bestAt = 0;
  /** The plan's cache, SearchContext::kept. */
  HeuristicCache* m_cache = nullptr;
  /** The node with the least heuristic: the clear way so far. */
  int32_t m_closest = 0;
  /** The polyline the search keeps within the corridor's width of. */
  std::vector<glm::vec2> m_corridor;
  /** The shots nodes came by: prim -2 - k for the k-th. */
  std::vector<std::vector<Segment>> m_extra;
  /** The first way's seconds. */
  float m_firstCost = INF;
  /** The node the way found ends at, or shoots from. */
  int32_t m_found = -1;
  /** The trailer's angle where the way found ends. */
  float m_foundHitch = 0.0f;
  /** The goal the way found reaches. */
  int m_goal = -1;
  /** Poses grown so far. */
  uint32_t m_grown = 0;
  /** The heading-aware map being made on a thread of its own, if any. */
  std::unique_ptr<Heading> m_heading;
  /** The heuristic. */
  Heuristic m_heur;
  /** grow()'s scratch: the trailer's angles. */
  std::vector<float> m_hitches;
  /** Whether the heading-aware heuristic has been built. */
  bool m_informed = false;
  /** Whether a motion left the area, or the search ended as if one had. */
  bool m_leftArea = false;
  /** The near-goal words' seconds by fine bin. */
  std::unordered_map<uint64_t, float> m_near;
  /** Every pose reached, the root first. */
  std::vector<Node> m_nodes;
  /** The poses waiting to be grown, the least f first. */
  std::priority_queue<Item, std::vector<Item>, std::greater<>> m_open;
  /** Whether inform() found the way likely outside the area. */
  bool m_outside = false;
  /** grow()'s scratch: the poses. */
  std::vector<Pose2> m_poses;
  /** The motions grown from each pose. */
  std::vector<Primitive> m_prims;
  /** The plan. */
  const PlanRequest& m_q;
  /** Whether ready() has run. */
  bool m_ready = false;
  /** The plan's vehicle, its space and costs. */
  const Motions& m_rig;
  /**
   * Poses shot at from the start before anything is grown, the context's
   * rootShots.
   */
  std::vector<Pose2> m_rootShots;
  /** The way found's last stretch, the shot into its goal. */
  std::vector<Segment> m_shot;
  /** Poses grown when the first shot found a way. */
  uint32_t m_shotAt = 0;
  /**
   * The quickest way to a goal a shot has found so far, all told. It's taken
   * once no pose still open could beat it, never just the first, or once
   * Tunables::improveNodes more have been grown looking for one.
   */
  float m_shotCost = INF;
  /** The search bins shots have been tried from. */
  std::unordered_set<uint64_t> m_shotFrom;
  /** Shots tried. */
  uint32_t m_shots = 0;
  /**
   * The shapes the way stood touching where it starts, given to every walk
   * from a node; null when it starts clear.
   */
  std::shared_ptr<const std::vector<Space::Overlap>> m_startIn;
  /** 1 for each via a node has been put at. */
  std::vector<uint8_t> m_viaDone;
  /** The middles of the tight gaps on the way, the context's vias. */
  std::vector<Pose2> m_vias;
  /** How many ways shots have found. */
  uint32_t m_ways = 0;
  /** timedWords()' lists, laid out flat. */
  mutable Motions::WordList m_wordLists[2];
};
} // namespace

void takeProfTimes(double& heur,
                   double& shot,
                   double& heading,
                   double& words,
                   double& near)
{
  heur = t_prof.heur;
  shot = t_prof.shot;
  heading = t_prof.heading;
  words = t_prof.words;
  near = t_prof.near;
  t_prof = {};
}

std::vector<HeuristicParts> heuristicAt(const PlanRequest& request,
                                        std::span<const Pose2> poses)
{
  std::vector<HeuristicParts> out(poses.size());

  if (!request.space || request.goals.empty())
    return out;

  const Motions rig(request);
  const Rect area = searchArea(request, {}, request.margin);
  std::vector<Pose2> seeds;
  seeds.reserve(request.goals.size());

  for (const Goal& g : request.goals)
    seeds.push_back(g.pose);

  Heuristic h;
  h.flat = flatFor(
      rig, area, seeds, request.corridor, request.corridorWidth, nullptr);
  h.buildHeading(rig, seeds, request.from);

  for (std::size_t i = 0; i < poses.size(); ++i)
    out[i] = {.heading = h.headingAt(poses[i]),
              .turning = h.turningAt(poses[i]),
              .twoD = h.at(poses[i].position)};

  return out;
}

void addHybridAStar(Searches& searches)
{
  searches.add("hybridAStar",
               [](const SearchContext& c)
               { return std::make_unique<HybridAStar>(c); });
}

} // namespace sfs::nav::vehicle
