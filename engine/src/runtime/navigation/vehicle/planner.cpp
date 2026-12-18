#include "engine/runtime/navigation/vehicle/planner.h"

#include "engine/core/logger/logger.h"
#include "engine/core/util/profiling.h"
#include "engine/core/util/stopwatch.h"
#include "engine/runtime/navigation/coarseGraph.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planScheduler.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/search.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/navigation/vehicle/motions.h"
#include "engine/runtime/navigation/vehicle/routeDump.h"
#include "engine/runtime/navigation/vehicle/smoother.h"
#include "engine/runtime/navigation/vehicle/speedProfile.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicle/vehicleSearch.h"
#include "freeSpaceTable.h"
#include "hybridAStar.h"
#include "planMemory.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <any>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

/** Words tried for each stretch of drivable curves, in each gear's pass. */
constexpr int CURVE_TRIES = 3;
/**
 * Metres added round a barred stretch's discs, past the rig's half width, so
 * the coarse route keeps clear of the place that failed.
 */
constexpr float BAR_SPARE = 1.0f;
/** Metres between the discs barring a stretch of the route. */
constexpr float BAR_STEP = 1.0f;

/** How a window's search ended. */
enum class WindowEnd
{
  /** A way through it. */
  Found,
  /** Every pose it could reach in the window grown, none getting there. */
  Exhausted,
  /** Out of the plan's budget cap, or cancelled. */
  Budget,
  /** No search of the request's name. */
  NoSearch,
};

/** One plan's layering: its request, rig and what it has laid so far. */
struct Layering
{
  /** The ground barred for the coarse route, after windows that failed. */
  std::vector<CoarseGraph::Bar> bars;
  /** What the window searches keep across the plan (SearchContext::kept). */
  std::any kept;
  /** The plan. */
  const PlanRequest& q;
  /** The result, its stats counted as it goes. */
  PlanResult r;
  /** The plan's rig. */
  const Motions& rig;
  /** The coarse route, the start first and the first goal last. */
  std::vector<glm::vec2> route;
  /**
   * Whether the route is the straight line from the start to the first
   * goal, with neither a corridor nor the coarse graph's to go by.
   */
  bool straight = false;
  /** The way laid so far, from the start. */
  Way way;
  /** The walk carried on to the end of the way laid. */
  Motions::Walk walk;
};

/**
 * Lays a way as it'll be driven: sampled, checked by THE check at
 * Tunables::checkStep, the one every stretch and window was checked by, and
 * its speed profile laid.
 * @param rig the plan's vehicle
 * @param q the plan
 * @param segs the way
 * @param r the result its path, seconds and the check's stats go in
 */
void finish(const Motions& rig,
            const PlanRequest& q,
            std::vector<Segment> segs,
            PlanResult& r)
{
  r.path = {};
  r.path.start = q.from;
  r.path.startHitch = q.hitch;
  r.path.segments = std::move(segs);
  sample(r.path,
         q.tunables.sampleStep,
         q.vehicle.trailer ? &*q.vehicle.trailer : nullptr);
  Motions::Walk w = rig.finalCheck(q.from, q.hitch);
  // It's checked along its own segments by THE motion model and THE check,
  // so a touch here is a bug: told, never searched again.
  const Stopwatch checkStart;
  const bool clear =
      rig.walk(q.from, r.path.segments, q.tunables.checkStep, true, w, true);
  r.stats.exactMs = checkStart.milliseconds();
  r.startIn = w.startIn;

  if (!clear && r.state != PlanState::Partial)
  {
    const glm::vec2 at = w.hit ? w.hit->point : w.end.position;
    LOG_WARN("Navigation: a planned way fails its final check at (" +
             std::to_string(at.x) + ", " + std::to_string(at.y) + ")");
  }

  // Rolling the way it sets off, its profile starts at that speed. Rolling
  // the other way, it stops and shuttles first, as the search priced it.
  const auto first =
      std::find_if(r.path.segments.begin(),
                   r.path.segments.end(),
                   [](const Segment& s) { return s.length > 0.0f; });
  const bool moving = first != r.path.segments.end() && q.startSpeed != 0.0f;
  const bool sameWay = moving && (q.startSpeed > 0.0f) == (first->gear > 0);
  const bool otherWay = moving && !sameWay;
  const Stopwatch profileStart;
  profile(
      r.path, q.vehicle, q.speedCap, sameWay ? std::abs(q.startSpeed) : 0.0f);

  if (otherWay)
  {
    const float stopping =
        q.vehicle.reverseSeconds(std::abs(q.startSpeed), 0.0f);

    for (PathPoint& p : r.path.points)
      p.time += stopping;
  }

  r.stats.profileMs = profileStart.milliseconds();
  r.seconds = r.path.duration();
}

/**
 * Whether two lists of shapes a way out is held to are the same.
 * @param a one list; null for none
 * @param b the other
 * @return true if they're the same
 */
bool sameShapes(const std::shared_ptr<const std::vector<Space::Overlap>>& a,
                const std::shared_ptr<const std::vector<Space::Overlap>>& b)
{
  return a == b || (a && b && *a == *b);
}

/**
 * Whether two requests ask for the same plan but for their budgets and
 * their cancel flags. The space, cost and coarse graph aren't compared: the
 * request's resumeKey vouches for them. A request with a goal test is never
 * the same as another, as a test can't be compared.
 * @param a one request
 * @param b the other
 * @return true if they're the same
 */
bool samePlan(const PlanRequest& a, const PlanRequest& b)
{
  return !a.goalTest && !b.goalTest && a.corridor == b.corridor &&
         a.from == b.from && a.goals == b.goals && a.hitch == b.hitch &&
         a.margin == b.margin && a.mode == b.mode &&
         a.resumeKey == b.resumeKey && a.search == b.search &&
         a.smooth == b.smooth && a.speedCap == b.speedCap &&
         sameShapes(a.startIn, b.startIn) && a.startSpeed == b.startSpeed &&
         a.tunables == b.tunables && a.vehicle == b.vehicle;
}

/**
 * Metres along a polyline from its start to each of its points.
 * @param line the polyline
 * @return the metres, one per point
 */
std::vector<float> runningLengths(std::span<const glm::vec2> line)
{
  std::vector<float> out(line.size(), 0.0f);

  for (std::size_t i = 1; i < line.size(); ++i)
    out[i] = out[i - 1] + glm::length(line[i] - line[i - 1]);

  return out;
}

/**
 * Appends a stretch to the way laid: its segments as one link to the pose
 * the walk carried on to.
 * @param l the plan's layering
 * @param segs the stretch
 * @param w the walk carried on along it
 */
void layLink(Layering& l, std::span<const Segment> segs, const Motions::Walk& w)
{
  const float before = l.way.g.back();
  l.way.links.emplace_back(segs.begin(), segs.end());
  l.way.poses.push_back(w.end);
  l.way.g.push_back(before + w.cost);
  l.way.hitch.push_back(w.hitch);
  l.walk = w;
  l.walk.cost = 0.0f;
}

/**
 * Appends a window's way to the way laid, the walk carried on along it
 * without checking it again, as the window's search checked it by the same
 * walk.
 * @param l the plan's layering
 * @param part the window's way, from where the way laid ends
 */
void layWindow(Layering& l, const Way& part)
{
  for (std::size_t k = 0; k < part.links.size(); ++k)
  {
    Motions::Walk w = l.walk;
    w.cost = 0.0f;
    static_cast<void>(l.rig.walk(
        l.way.poses.back(), part.links[k], l.q.tunables.checkStep, false, w));
    w.end = part.poses[k + 1];
    w.hitch = part.hitch[k + 1];
    w.cost = part.g[k + 1] - part.g[k];
    layLink(l, part.links[k], w);
  }
}

/**
 * The poses the drivable curves are laid through: each inner point of the
 * coarse route, facing halfway between the ways in and out of it. Points
 * closer than a turning radius to the last kept, or to the route's end, are
 * passed over, as no curve turns that sharply between them, and so is a
 * pose the rig can't stand at clear (its trailer straight behind it): the
 * route hugs what it rounds at the rig's half width, and a curve or a window
 * aimed at a pose touching it could never get there.
 * @param route the coarse route, the start first and the first goal last
 * @param rig the rig
 * @return the poses, in order; each one's index in the route alongside
 */
std::vector<std::pair<Pose2, std::size_t>>
throughPoses(std::span<const glm::vec2> route, const Motions& rig)
{
  const float minRadius = rig.minRadius;

  std::vector<std::pair<Pose2, std::size_t>> out;

  if (route.size() < 3)
    return out;

  glm::vec2 last = route.front();

  for (std::size_t i = 1; i + 1 < route.size(); ++i)
  {
    if (glm::length(route[i] - last) < minRadius ||
        glm::length(route.back() - route[i]) < minRadius)
      continue;

    const glm::vec2 in = route[i] - route[i - 1];
    const glm::vec2 out2 = route[i + 1] - route[i];
    const float inLen = glm::length(in);
    const float outLen = glm::length(out2);

    if (inLen < 1e-4f || outLen < 1e-4f)
      continue;

    glm::vec2 d = in / inLen + out2 / outLen;

    if (glm::dot(d, d) < 1e-6f)
      d = out2;

    const Pose2 pose{route[i], std::atan2(d.y, d.x)};

    if (!rig.standsClear(pose, 0.0f) ||
        !std::isfinite(rig.groundAt(pose, 0.0f)))
      continue;

    out.push_back({pose, i});
    last = route[i];
  }

  return out;
}

/**
 * One stretch of drivable curves: the cheapest continuous-curvature word from
 * where the way laid ends to a pose that's clear by THE walk, carried on from
 * the way's own state, of the CURVE_TRIES quickest, each priced by the walk
 * with its ground and the room it keeps. Forward words first, the rig driven
 * as a driver drives the open road; near the ends of the trip, where a cusp
 * may be needed, a word that backs is taken only when it's quicker than the
 * cheapest forward one by more than Tunables::forwardSlack.
 * @param l the plan's layering
 * @param to the pose to get to
 * @param goal the goal it's to when it's one, its gear and trailer's angle
 *   kept; null for a pose on the way
 * @param nearEnds whether the stretch is near the trip's start or end
 * @param words the word list to lay into, reused
 * @return true when the stretch was laid
 */
bool layStretch(Layering& l,
                Pose2 to,
                const Goal* goal,
                bool nearEnds,
                Motions::WordList& words)
{
  const Motions& rig = l.rig;
  const Pose2 at = l.way.poses.back();
  const float checkStep = l.q.tunables.checkStep;
  const bool mayBack = nearEnds && rig.mayDrive(-1);
  rig.wordsInto(at, to, mayBack, words);
  const float slack = 1.0f + std::max(l.q.tunables.forwardSlack, 0.0f);
  std::optional<Motions::Walk> forward;
  std::size_t forwardWord = 0;
  int tried = 0;

  for (std::size_t wi = 0; wi < words.size() && tried < CURVE_TRIES; ++wi)
  {
    const std::span<const Segment> word = words.at(wi);

    if (backs(word) || (goal && !arrivesAsAsked(*goal, word, rig.length)))
      continue;

    ++tried;
    Motions::Walk w = l.walk;
    w.cost = 0.0f;

    if (!rig.walk(at, word, checkStep, true, w) || !arrives(w.end, to) ||
        (goal && !goal->hitchOk(w.hitch)) ||
        (forward && w.cost >= forward->cost))
      continue;

    forward = w;
    forwardWord = wi;
  }

  float beat = forward ? forward->cost / slack : INF;
  std::optional<Motions::Walk> backing;
  std::size_t backingWord = 0;
  tried = 0;

  for (std::size_t wi = 0; mayBack && wi < words.size() && tried < CURVE_TRIES;
       ++wi)
  {
    const std::span<const Segment> word = words.at(wi);

    if (rig.estimate(word) >= beat)
      break;

    if (!backs(word) || (goal && !arrivesAsAsked(*goal, word, rig.length)))
      continue;

    ++tried;
    Motions::Walk w = l.walk;
    w.cost = 0.0f;

    if (!rig.walk(at, word, checkStep, true, w) || !arrives(w.end, to) ||
        (goal && !goal->hitchOk(w.hitch)) || w.cost >= beat)
      continue;

    backing = w;
    backingWord = wi;
    beat = w.cost;
  }

  if (backing)
  {
    layLink(l, words.at(backingWord), *backing);
    return true;
  }

  if (!forward)
    return false;

  layLink(l, words.at(forwardWord), *forward);
  return true;
}

/**
 * Searches a window: the plan's search from where the way laid ends to its
 * goals, kept within the window, its budget doubled up to the plan's cap,
 * handing the clear way so far on at each doubling.
 * @param l the plan's layering
 * @param goals the window's goals
 * @param goalTest the window's goal region besides them; empty for none
 * @param area the window
 * @param onPartial called with each clear way so far; may be empty
 * @param found the window's way when it's found
 * @param blockers what hems it in when it's exhausted
 * @return how it ended
 */
WindowEnd searchWindow(Layering& l,
                       std::vector<Goal> goals,
                       const std::function<bool(Pose2)>& goalTest,
                       Rect area,
                       const std::function<void(const PlanResult&)>& onPartial,
                       Way& found,
                       std::vector<Space::Hit>& blockers)
{
  SFS_PROFILE_SCOPE("nav/plan window");
  const PlanRequest& q = l.q;
  const bool atStart = l.way.links.empty();
  PlanRequest sq = q;
  sq.from = l.way.poses.back();
  sq.hitch = l.walk.hitch;
  sq.goals = std::move(goals);
  sq.goalTest = goalTest;
  sq.startIn = atStart ? q.startIn : nullptr;
  sq.startSpeed =
      atStart ? q.startSpeed : static_cast<float>(l.walk.gear) * l.walk.speed;
  const Motions rig(sq);
  std::unique_ptr<VehicleSearch> s = makeSearch(
      sq, SearchContext{.area = area, .kept = &l.kept, .motions = rig});
  ++l.r.stats.windows;

  if (!s)
    return WindowEnd::NoSearch;

  uint32_t budget = std::max<uint32_t>(q.nodeBudget, 1);
  const uint32_t nodesBefore = l.r.stats.nodes;
  const uint32_t shotsBefore = l.r.stats.shots;

  for (;;)
  {
    const SearchBase::Status st = s->run(budget);
    l.r.stats.nodes = nodesBefore + s->grown();
    l.r.stats.shots = shotsBefore + s->shots();

    if (st == SearchBase::Status::Found)
    {
      found = s->found();
      return WindowEnd::Found;
    }

    if (st == SearchBase::Status::Exhausted)
    {
      blockers = s->blockers();
      return WindowEnd::Exhausted;
    }

    found = s->bestSoFar();
    const bool cancelled =
        q.cancel && q.cancel->load(std::memory_order_relaxed);

    if (st == SearchBase::Status::Unknown || cancelled || budget >= q.budgetCap)
      return WindowEnd::Budget;

    if (onPartial)
    {
      PlanResult partial{.goal = -1, .stats = l.r.stats};
      Layering soFar{.q = q, .rig = l.rig, .way = l.way, .walk = l.walk};
      layWindow(soFar, found);
      std::vector<Segment> segs;

      for (const std::vector<Segment>& link : soFar.way.links)
        segs.insert(segs.end(), link.begin(), link.end());

      partial.state = PlanState::Partial;
      finish(l.rig, q, std::move(segs), partial);
      partial.why = "out of budget: searching on";
      onPartial(partial);
    }

    budget =
        static_cast<uint32_t>(std::min<uint64_t>(2ull * budget, q.budgetCap));
  }
}

/**
 * Bars the stretch of the coarse route a window found no way along, for the
 * route planned again round it: discs along the route between two of its
 * points, kept off the trip's ends by the rig's turning room so the route
 * can still leave and arrive.
 * @param l the plan's layering
 * @param from the route's point the stretch starts at
 * @param to the route's point the stretch ends at
 * @return false when nothing of the stretch could be barred
 */
bool barStretch(Layering& l, std::size_t from, std::size_t to)
{
  const std::vector<float> along = runningLengths(l.route);
  const float total = along.back();
  const float keep = 2.0f * l.rig.minRadius;
  const float radius =
      std::max(l.rig.reachY, l.q.vehicle.trailer ? l.rig.towY : 0.0f) +
      BAR_SPARE;
  const std::size_t barsBefore = l.bars.size();

  for (float s = along[from]; s <= along[to] + 1e-4f; s += BAR_STEP)
  {
    if (s < keep || s > total - keep)
      continue;

    const auto it = std::upper_bound(along.begin(), along.end(), s);
    const std::size_t i = std::clamp<std::size_t>(
        static_cast<std::size_t>(it - along.begin()), 1, l.route.size() - 1);
    const float piece = std::max(along[i] - along[i - 1], 1e-4f);
    const float t = std::clamp((s - along[i - 1]) / piece, 0.0f, 1.0f);
    l.bars.push_back(
        {l.route[i - 1] + (l.route[i] - l.route[i - 1]) * t, radius});
  }

  return l.bars.size() > barsBefore;
}

/**
 * Plans the coarse route from the start to the first goal: the request's own
 * corridor, else the coarse graph's, round the ground barred so far, else the
 * straight line.
 * @param l the plan's layering
 * @return false when the coarse graph finds none round what's barred
 */
bool routeOf(Layering& l)
{
  const PlanRequest& q = l.q;
  const glm::vec2 from = q.from.position;
  const glm::vec2 to = q.goals.front().pose.position;

  l.straight = false;

  if (!q.corridor.empty())
  {
    l.route = q.corridor;
    l.route.front() = from;
    l.route.back() = to;
    return true;
  }

  if (!q.graph)
  {
    l.route = {from, to};
    l.straight = true;
    return true;
  }

  const Stopwatch graphStart;
  const float half =
      std::max(l.rig.reachY, q.vehicle.trailer ? l.rig.towY : 0.0f);
  l.route = q.graph->route(from, to, half, nullptr, 0.6f, l.bars);
  l.r.stats.graphMs += graphStart.milliseconds();

  if (!l.route.empty())
    return true;

  // The coarse graph is no proof of none: only round ground already barred.
  if (!l.bars.empty())
    return false;

  l.route = {from, to};
  l.straight = true;
  return true;
}

/**
 * The first pose on the coarse route between two distances along it that
 * the rig stands clear at, its trailer straight behind it, facing along the
 * route's piece it's on: a window's end where the route's own next pose is
 * far off.
 * @param l the plan's layering
 * @param along metres along the route to each of its points
 * @param from metres along it to look from
 * @param to metres along it to look to
 * @return the pose and the index of the route's point the piece it's on
 *   starts at; none where it stands clear nowhere between them
 */
std::optional<std::pair<Pose2, std::size_t>>
poseOnRoute(const Layering& l,
            std::span<const float> along,
            float from,
            float to)
{
  std::size_t i = 1;

  for (float s = from; s <= to; s += BAR_STEP)
  {
    while (i + 1 < along.size() && along[i] < s)
      ++i;

    if (i >= along.size() || along[i] < s)
      return std::nullopt;

    const glm::vec2 a = l.route[i - 1];
    const glm::vec2 b = l.route[i];
    const float piece = along[i] - along[i - 1];

    if (piece < 1e-4f)
      continue;

    const glm::vec2 d = (b - a) / piece;
    const Pose2 pose{a + d * (s - along[i - 1]), std::atan2(d.y, d.x)};

    if (l.rig.standsClear(pose, 0.0f) &&
        std::isfinite(l.rig.groundAt(pose, 0.0f)))
      return std::pair{pose, i - 1};
  }

  return std::nullopt;
}

/**
 * The window round a stretch: the box of where it starts, where it ends and
 * the route between, with the rig's turning room and the request's margin
 * round them, times `growth`.
 * @param l the plan's layering
 * @param ends the stretch's own points
 * @param from the route's first point in it
 * @param to the route's last point in it
 * @param growth how many times its margin is grown
 * @return the window
 */
Rect windowOf(const Layering& l,
              std::initializer_list<glm::vec2> ends,
              std::size_t from,
              std::size_t to,
              float growth)
{
  std::vector<glm::vec2> points(ends);

  for (std::size_t i = from; i <= to && i < l.route.size(); ++i)
    points.push_back(l.route[i]);

  const float turning = 2.0f * l.rig.minRadius + l.rig.length;
  return windowRound(points, (std::max(l.q.margin, 0.0f) + turning) * growth);
}

/**
 * The layered plan: the coarse route, drivable curves along it, and a window
 * search where they fail, grown once, then the route's stretch barred and the
 * route planned again.
 * @param l the plan's layering, its rig ready
 * @param onPartial called with each clear way so far; may be empty
 */
void layPlan(Layering& l,
             const std::function<void(const PlanResult&)>& onPartial)
{
  const PlanRequest& q = l.q;
  const Motions& rig = l.rig;
  const float growth = std::max(q.tunables.windowGrowth, 1.0f);
  const float nearEnd = NEAR_GOAL_RADII * rig.minRadius;
  Motions::WordList words;
  std::vector<Space::Hit> blockers;
  const auto restart = [&]
  {
    l.way = {};
    l.way.poses = {q.from};
    l.way.g = {0.0f};
    l.way.hitch = {q.hitch};
    l.walk = rig.startWalk(q.from, q.hitch);
  };
  const auto partial = [&](std::string why)
  {
    l.r.state = PlanState::Partial;
    l.r.why = std::move(why);
  };

  // A goal region: one window round the start, grown once.
  if (q.goalTest)
  {
    restart();
    std::vector<glm::vec2> ends{q.from.position};

    for (const Goal& g : q.goals)
      ends.push_back(g.pose.position);

    const float turning = 2.0f * rig.minRadius + rig.length;

    for (const float grown : {1.0f, growth})
    {
      Way found;
      const Rect area =
          windowRound(ends, (std::max(q.margin, 0.0f) + turning) * grown);
      const WindowEnd end = searchWindow(
          l, q.goals, q.goalTest, area, onPartial, found, blockers);

      if (end == WindowEnd::Found)
      {
        layWindow(l, found);
        l.r.goal = found.goal;
        l.r.state = PlanState::Found;
        return;
      }

      if (end == WindowEnd::NoSearch)
        return partial("no search named '" + q.search + "'");

      if (end == WindowEnd::Budget)
      {
        layWindow(l, found);
        return partial("out of budget");
      }
    }

    l.r.state = PlanState::Blocked;
    l.r.why = "no way: none in the window round its start, grown once";
    l.r.blockers = std::move(blockers);
    return;
  }

  for (int reroutes = 0;; ++reroutes)
  {
    if (!routeOf(l))
    {
      l.r.state = PlanState::Blocked;
      l.r.why = "no way: no coarse route round the stretches barred";
      l.r.blockers = std::move(blockers);
      return;
    }

    restart();
    const std::vector<std::pair<Pose2, std::size_t>> through =
        throughPoses(l.route, rig);
    const std::vector<float> along = runningLengths(l.route);
    const float tripEnd = along.back();
    // The route's point the way laid has got to, and metres along the route
    // to where it has got to.
    std::size_t reached = 0;
    float reachedAt = 0.0f;
    std::size_t next = 0;
    bool barred = false;

    for (;;)
    {
      if (q.cancel && q.cancel->load(std::memory_order_relaxed))
        return partial("cancelled");

      const Pose2 at = l.way.poses.back();
      const bool nearStart =
          glm::length(at.position - q.from.position) < nearEnd;

      // Drivable curves to the next pose on the route, or to a goal.
      const Stopwatch curvesStart;
      bool laid = false;

      if (next < through.size())
      {
        const auto& [pose, index] = through[next];
        const bool nearGoal = tripEnd - along[index] < nearEnd;
        laid = layStretch(l, pose, nullptr, nearStart || nearGoal, words);

        if (laid)
        {
          reached = index;
          reachedAt = along[index];
        }
      }
      else
        for (std::size_t gi = 0; gi < q.goals.size() && !laid; ++gi)
        {
          laid = layStretch(l, q.goals[gi].pose, &q.goals[gi], true, words);

          if (laid)
            l.r.goal = static_cast<int>(gi);
        }

      l.r.stats.curvesMs += curvesStart.milliseconds();

      if (laid && next >= through.size())
      {
        ++l.r.stats.stretches;
        l.r.state = PlanState::Found;
        return;
      }

      if (laid)
      {
        ++l.r.stats.stretches;
        ++next;
        continue;
      }

      // Where the curves fail, a window: from where the way laid ends (the
      // start while it's still getting out of a touch) to the first pose on
      // the route the rig's turning room past the failing one, or past a
      // turning room on where that one is further off, or the goals.
      if (l.walk.escape > 0.0f)
      {
        restart();
        reached = 0;
        reachedAt = 0.0f;
      }

      const float turning = 2.0f * rig.minRadius + rig.length;
      const float failAt =
          next < through.size() ? along[through[next].second] : tripEnd;
      const float edge = std::min(failAt, reachedAt + turning) + turning;
      std::size_t target = next;

      while (target < through.size() && along[through[target].second] < edge)
        ++target;

      // Where the next pose on the route is further on than another turning
      // room, the window ends at a pose on the route itself, facing along it,
      // so a window never spans a long stretch the curves can lay. Not on the
      // straight line a route is without one, which knows nothing of the
      // ground it crosses.
      const float targetAt =
          target < through.size() ? along[through[target].second] : tripEnd;
      const std::optional<std::pair<Pose2, std::size_t>> onRoute =
          !l.straight && targetAt > edge + turning
              ? poseOnRoute(l, along, edge, edge + turning)
              : std::nullopt;
      const bool toGoals = !onRoute && target >= through.size();
      std::size_t routeTo = l.route.size() - 1;
      glm::vec2 endPoint = q.goals.front().pose.position;
      std::vector<Goal> windowGoals = q.goals;

      if (onRoute)
      {
        routeTo = onRoute->second;
        endPoint = onRoute->first.position;
        windowGoals = {Goal{.pose = onRoute->first}};
      }
      else if (!toGoals)
      {
        routeTo = through[target].second;
        endPoint = through[target].first.position;
        windowGoals = {Goal{.pose = through[target].first}};
      }

      Way found;
      WindowEnd end = WindowEnd::Exhausted;

      for (const float grown : {1.0f, growth})
      {
        const Rect area = windowOf(l,
                                   {l.way.poses.back().position, endPoint},
                                   reached,
                                   routeTo,
                                   grown);
        end =
            searchWindow(l, windowGoals, {}, area, onPartial, found, blockers);

        if (end != WindowEnd::Exhausted)
          break;
      }

      if (end == WindowEnd::NoSearch)
        return partial("no search named '" + q.search + "'");

      if (end == WindowEnd::Budget)
      {
        layWindow(l, found);
        return partial("out of budget");
      }

      if (end == WindowEnd::Found)
      {
        layWindow(l, found);

        if (toGoals)
        {
          l.r.goal = found.goal;
          l.r.state = PlanState::Found;
          return;
        }

        // A pose on the route leaves the route's next pose still to come.
        reached = routeTo;
        reachedAt = onRoute
                        ? along[routeTo] + glm::length(onRoute->first.position -
                                                       l.route[routeTo])
                        : along[routeTo];
        next = onRoute ? target : target + 1;
        continue;
      }

      // The window found no way, grown once: the route's stretch is barred
      // and the route planned again round it, up to the end of the route's
      // piece a pose on it lies in.
      const std::size_t barTo =
          onRoute ? std::min(routeTo + 1, l.route.size() - 1) : routeTo;
      barred =
          reroutes < q.tunables.mostReroutes && barStretch(l, reached, barTo);
      break;
    }

    if (!barred)
    {
      l.r.state = PlanState::Blocked;
      l.r.why = "no way: none in the window round a stretch, grown once, nor "
                "on another route";
      l.r.blockers = std::move(blockers);
      return;
    }

    ++l.r.stats.reroutes;
  }
}

/**
 * One plan of planNow(): its goals checked, then laid.
 * @param q the plan
 * @param onPartial called with each clear way so far; may be empty
 * @return the plan's result
 */
PlanResult planLayered(const PlanRequest& q,
                       const std::function<void(const PlanResult&)>& onPartial)
{
  const Stopwatch start;
  PlanResult early;

  if (!q.space || (q.goals.empty() && !q.goalTest))
  {
    early.state = PlanState::Blocked;
    early.why = "no space or no goal";
    return early;
  }

  const Motions rig(q);
  early.stats.setupMs = start.milliseconds();

  // A goal nothing can stand at, something standing on it or the cost layer
  // barring the ground under it, is never reached: known at once, as Nav2
  // Smac refuses a goal of lethal cost. Not when the plan starts touching
  // something and the goal is within getting out of that, as the way out is
  // let off its touch.
  if (!q.goals.empty() && !q.goalTest)
  {
    const bool startClear = rig.standsClear(q.from, q.hitch);
    std::vector<Space::Hit> onGoals;
    std::optional<Pose2> barred;
    bool reachable = false;

    for (const Goal& g : q.goals)
    {
      if (!std::isfinite(rig.groundAt(g.pose, g.hitch)))
      {
        barred = barred.value_or(g.pose);
        continue;
      }

      if (!startClear &&
          glm::length(g.pose.position - q.from.position) <= ESCAPE_REACH)
      {
        reachable = true;
        break;
      }

      const std::optional<Space::Hit> hit = rig.touches(g.pose, g.hitch);

      if (!hit)
      {
        reachable = true;
        break;
      }

      onGoals.push_back(*hit);
    }

    if (!reachable)
    {
      early.state = PlanState::Blocked;
      early.why =
          onGoals.empty()
              ? "no way: where it's to stop is ground it's kept off (at (" +
                    std::to_string(barred->position.x) + ", " +
                    std::to_string(barred->position.y) + "))"
              : "no way: something stands where it's to stop (at (" +
                    std::to_string(onGoals.front().point.x) + ", " +
                    std::to_string(onGoals.front().point.y) + "))";
      early.blockers = std::move(onGoals);
      early.stats.ms = start.milliseconds();
      return early;
    }
  }

  Layering l{.q = q, .r = early, .rig = rig};

  // What the window searches build that another may use again: with a
  // state, the 2D heuristics kept for plans of the same world and vehicle.
  if (PlanMemory* memory = memoryOf(q))
    l.kept = memory->heuristicsFor(q);

  layPlan(l, onPartial);
  PlanResult& r = l.r;
  r.stats.plain = r.stats.windows == 0;
  const Stopwatch finishStart;
  std::vector<Segment> segs;
  const Goal* goal =
      r.goal >= 0 ? &q.goals[static_cast<std::size_t>(r.goal)] : nullptr;

  if (r.state == PlanState::Found && q.smooth && l.way.links.size() > 1)
    segs = smooth(rig, l.way, goal);
  else
    for (const std::vector<Segment>& link : l.way.links)
      segs.insert(segs.end(), link.begin(), link.end());

  r.stats.smoothMs = finishStart.milliseconds();

  if (r.state != PlanState::Blocked)
    finish(rig, q, std::move(segs), r);

  r.stats.finishMs = finishStart.milliseconds();
  r.stats.ms = start.milliseconds();
  return r;
}

/**
 * The plan its requester left out of budget for the same request asked again,
 * taken out of the kept ones, with its cap doubled. One kept past its state's
 * keptSteps, or that the request doesn't continue, is dropped.
 * @param q the request
 * @return the plan; none to go on with
 */
std::optional<Grown> takeGrown(const PlanRequest& q)
{
  PlanMemory* memory = memoryOf(q);

  if (q.resumeKey == 0 || !memory)
    return std::nullopt;

  std::optional<Grown> grown = memory->take(q.requester, q.resumeKey);

  if (!grown || q.step > grown->q.step + q.state->settings().keptSteps ||
      !samePlan(grown->q, q))
    return std::nullopt;

  grown->q.budgetCap = static_cast<uint32_t>(std::min<uint64_t>(
      2ull * grown->q.budgetCap, std::numeric_limits<uint32_t>::max()));
  ++grown->doublings;
  return grown;
}

/**
 * Metres along a step THE check found touching before its first touch, to a
 * centimetre: its pieces from the start walked again, halving between the
 * longest clear and the shortest touching.
 * @param rig the check's rig
 * @param from where the step starts
 * @param step the step, no longer than the check's step
 * @param w the walk as it was where the step starts
 * @return the metres to the touch, at most the step's length
 */
float touchWithin(const Motions& rig,
                  Pose2 from,
                  const Segment& step,
                  const Motions::Walk& w)
{
  float clear = 0.0f;
  float touching = step.length;

  while (touching - clear > 0.01f)
  {
    const float mid = 0.5f * (clear + touching);
    const Segment part{step.gear,
                       mid,
                       step.k0,
                       step.k0 + (step.k1 - step.k0) * mid / step.length};
    Motions::Walk again = w;

    if (rig.walk(
            from, std::span<const Segment>(&part, 1), step.length, true, again))
      clear = mid;
    else
      touching = mid;
  }

  return touching;
}

} // namespace

bool Goal::hitchOk(float angle) const
{
  if (!hitch)
    return true;

  return std::abs(math::wrapAngle(angle - *hitch)) <= hitchTolerance;
}

bool arrivesAsAsked(const Goal& goal,
                    std::span<const Segment> segments,
                    float run)
{
  return goal.arriveGear == 0 || (lastGear(segments) == goal.arriveGear &&
                                  lastRun(segments) >= run - 1e-3f);
}

bool backs(std::span<const Segment> segments)
{
  return std::ranges::any_of(
      segments, [](const Segment& s) { return s.length > 0.0f && s.gear < 0; });
}

float groundAt(const PlanRequest& request,
               Pose2 pose,
               std::optional<float> hitch)
{
  return Motions(request, false).groundAt(pose, hitch);
}

int lastGear(std::span<const Segment> segments)
{
  for (auto it = segments.rbegin(); it != segments.rend(); ++it)
    if (it->length > 0.0f)
      return it->gear;

  return 0;
}

float lastRun(std::span<const Segment> segments)
{
  const int gear = lastGear(segments);
  float run = 0.0f;

  for (auto it = segments.rbegin(); it != segments.rend(); ++it)
  {
    if (it->length <= 0.0f)
      continue;

    if (it->gear != gear)
      break;

    run += it->length;
  }

  return run;
}

PlanResult planNow(const PlanRequest& asked,
                   const std::function<void(const PlanResult&)>& onPartial)
{
  SFS_PROFILE_SCOPE("nav/plan (workers)");
  // While plans are dumped, it's planned with its goal test and cost layer
  // recording what they're asked, for its dump to replay.
  PlanRequest recording;
  const std::shared_ptr<RouteReads> reads = captureReads(asked, recording);
  const PlanRequest* q = reads ? &recording : &asked;
  // This thread's times and checks before, so the plan's own are told apart.
  takeProfTimes();
  const CheckStats checks0 = checkStats();
  // Asked again after it ended out of budget, it plans with twice the cap.
  std::optional<Grown> grown = takeGrown(*q);
  PlanRequest bigger;

  if (grown)
  {
    bigger = *q;
    bigger.budgetCap = grown->q.budgetCap;
    q = &bigger;
  }

  PlanResult r = planLayered(*q, onPartial);
  const ProfTimes times = takeProfTimes();
  r.stats.growMs = times.grow;
  r.stats.heuristicMs = times.heur;
  r.stats.lookupMs = times.lookups;
  r.stats.shotMs = times.shot;
  r.stats.tableMs = times.tables;
  // Getting the free-space tables is off the plan's own clock: one is read
  // from the cache, or made once for every plan after it.
  r.stats.heuristicMs = std::max(r.stats.heuristicMs - r.stats.tableMs, 0.0);
  r.stats.ms = std::max(r.stats.ms - r.stats.tableMs, 0.0);
  r.doublings = grown ? grown->doublings : 0;
  PlanMemory* memory = memoryOf(*q);

  if (r.state == PlanState::Partial && memory && q->resumeKey != 0 &&
      r.doublings < q->mostDoublings &&
      !(q->cancel && q->cancel->load(std::memory_order_relaxed)))
  {
    r.mayGrow = true;
    memory->keep(Grown{.doublings = r.doublings, .q = *q});
  }

  const CheckStats spent = checkStats().since(checks0);
  r.stats.checks = spent.exact;
  r.stats.broadChecks = spent.broad;
  r.stats.checkMs = spent.ms;
  r.stats.costCalls = spent.costs;
  r.stats.costMs = spent.costMs;
  r.stats.roomReads = spent.rooms;
  r.stats.roomMs = spent.roomMs;
  SFS_PROFILE_COUNT("nav/plan nodes", r.stats.nodes);
  SFS_PROFILE_COUNT("nav/plan windows", static_cast<uint64_t>(r.stats.windows));
  SFS_PROFILE_COUNT("nav/plan exact checks", r.stats.checks);
  SFS_PROFILE_COUNT("nav/plan broad checks", r.stats.broadChecks);
  SFS_PROFILE_COUNT("nav/plan cost reads", r.stats.costCalls);
  dumpRoute(asked, r, reads.get());
  return r;
}

float priceOf(const PlanRequest& request,
              Pose2 from,
              float hitch,
              const std::vector<Segment>& segments,
              bool check)
{
  const Motions rig(request, false);
  // Only a walk that checks gets out of a touch, so only it asks.
  Motions::Walk w;
  w.hitch = hitch;

  if (check)
    w = rig.startWalk(from, hitch);

  if (!rig.walk(from, segments, request.tunables.checkStep, check, w))
    return INF;

  return w.cost;
}

PlanScheduler::JobId submitPlan(PlanScheduler& scheduler,
                                uint64_t owner,
                                std::string label,
                                PlanScheduler::Clock::time_point deadline,
                                PlanRequest request,
                                bool lookAhead)
{
  return scheduler.submitOne(
      owner,
      std::move(label),
      deadline,
      [request = std::move(request)](const std::atomic<bool>& cancel) mutable
      {
        request.cancel = &cancel;
        return std::any(planNow(request));
      },
      lookAhead);
}

std::optional<Space::Hit> touches(const PlanRequest& request,
                                  Pose2 pose,
                                  std::optional<float> hitch,
                                  std::span<const uint64_t> ignore)
{
  if (!request.space)
    return std::nullopt;

  return Motions(request, false).touches(pose, hitch, ignore);
}

std::optional<float> touchesAlong(const PlanRequest& request,
                                  Pose2 from,
                                  float hitch,
                                  std::span<const Segment> segments,
                                  std::span<const uint64_t> endAgainst)
{
  if (!request.space || segments.empty())
    return std::nullopt;

  // Either gear is allowed: the way's the game's, and the check only says
  // what it touches. A game's look-ahead may ask every frame, so the request
  // isn't copied to say so.
  Motions rig(request, false);
  rig.forwardOnly = false;
  return touchesAlong(rig, from, hitch, segments, endAgainst);
}

std::optional<float> touchesAlong(const Motions& rig,
                                  Pose2 from,
                                  float hitch,
                                  std::span<const Segment> segments,
                                  std::span<const uint64_t> endAgainst)
{
  if (segments.empty())
    return std::nullopt;

  const float step = std::max(rig.request.tunables.checkStep, 0.01f);
  // Its last ESCAPE_REACH metres come to what its end is meant to meet, as
  // backing onto what it's to hitch: touches with that are let off there, and
  // with nothing else. The way is walked in pieces, the segment the let-off
  // starts in cut in two, so not a step of it is checked with the wrong
  // let-off.
  const float letOffFrom =
      endAgainst.empty() ? INF
                         : std::max(lengthOf(segments) - ESCAPE_REACH, 0.0f);
  float before = 0.0f;
  std::size_t cut = 0;

  for (; cut < segments.size(); ++cut)
  {
    if (before + segments[cut].length > letOffFrom)
      break;

    before += segments[cut].length;
  }

  std::array<Segment, 2> halves{};
  std::size_t cuts = 0;

  if (cut < segments.size())
  {
    const Segment& c = segments[cut];
    const float left = letOffFrom - before;
    const float k = c.k0 + (c.k1 - c.k0) * left / std::max(c.length, 1e-6f);
    halves = {Segment{c.gear, left, c.k0, k},
              Segment{c.gear, c.length - left, k, c.k1}};
    cuts = 1;
  }

  const std::array<std::span<const Segment>, 4> pieces{
      segments.first(cut),
      std::span<const Segment>(halves).first(cuts),
      std::span<const Segment>(halves).subspan(1, cuts),
      segments.subspan(std::min(cut + 1, segments.size()))};
  const auto ignoreIn = [&](std::size_t piece)
  { return piece >= 2 ? endAgainst : std::span<const uint64_t>(); };
  Motions::Walk w = rig.finalCheck(from, hitch);

  {
    Motions::Walk all = w;
    Pose2 at = from;
    bool clear = true;

    for (std::size_t p = 0; p < pieces.size() && clear; ++p)
    {
      all.ignore = ignoreIn(p);
      clear = rig.walk(at, pieces[p], step, true, all);
      at = all.end;
    }

    if (clear)
      return std::nullopt;
  }

  // Where it touches is found a step at a time, the walk carried on from one
  // to the next.
  float s = 0.0f;
  Pose2 at = from;

  for (std::size_t p = 0; p < pieces.size(); ++p)
  {
    w.ignore = ignoreIn(p);

    for (const Segment& seg : pieces[p])
    {
      if (seg.length <= 0.0f)
        continue;

      const int n =
          std::max(1, static_cast<int>(std::ceil(seg.length / step - 1e-4f)));
      const float ds = seg.length / static_cast<float>(n);

      for (int i = 0; i < n; ++i)
      {
        const float k0 = seg.k0 + (seg.k1 - seg.k0) * ds *
                                      static_cast<float>(i) / seg.length;
        const Segment part{
            seg.gear, ds, k0, k0 + (seg.k1 - seg.k0) * ds / seg.length};
        const Motions::Walk before = w;

        if (!rig.walk(at, std::span<const Segment>(&part, 1), step, true, w))
          return s + touchWithin(rig, at, part, before);

        at = w.end;
        s += ds;
      }
    }
  }

  // The whole walk failed where the steps didn't: at its end.
  return s;
}

std::unique_ptr<VehicleSearch> makeSearch(const PlanRequest& q,
                                          const SearchContext& context)
{
  if (q.search == DEFAULT_SEARCH)
    return std::make_unique<HybridAStar>(context);

  PlanMemory* memory = memoryOf(q);
  const SearchFactory make =
      memory ? memory->searches().find(q.search) : SearchFactory();
  return make ? make(context) : nullptr;
}

Rect windowRound(std::span<const glm::vec2> points, float margin)
{
  if (points.empty())
    return {};

  Rect area{points.front(), points.front()};

  for (const glm::vec2 p : points)
  {
    area.lo = glm::min(area.lo, p);
    area.hi = glm::max(area.hi, p);
  }

  area.lo -= margin;
  area.hi += margin;
  return area;
}

Searches& searches(PlanningState& state)
{
  return state.part<PlanMemory>().searches();
}

} // namespace sfs::nav::vehicle
