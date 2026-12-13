#include "engine/runtime/navigation/vehicle/planner.h"

#include "engine/core/util/profiling.h"
#include "engine/core/util/stopwatch.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planScheduler.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/navigation/vehicle/motions.h"
#include "engine/runtime/navigation/vehicle/routeDump.h"
#include "engine/runtime/navigation/vehicle/smoother.h"
#include "engine/runtime/navigation/vehicle/speedProfile.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicle/vehicleSearch.h"
#include "hybridAStar.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <any>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

/**
 * The most poses the search from the start reached near a goal that the
 * goal-side proof shoots at, the nearest to the goal, on top of its ring.
 */
constexpr std::size_t NEAR_GOAL_SHOTS = 64;

/**
 * The most searches left at their budget caps that are kept to go on with,
 * the latest; each may hold hundreds of thousands of poses.
 */
constexpr std::size_t KEPT_RUNS = 2;

/** Seconds a search left at its budget cap is kept to go on with. */
constexpr double KEPT_SECONDS = 60.0;

/**
 * One plan's search as it stands, kept whole on the heap so a search left at
 * its budget cap can go on where it left off when the plan is asked again
 * with a larger cap. Its motions refer to its own copy of the request.
 */
struct Run
{
  /** The area the search now in hand covers. */
  Rect area;
  /** The node budget the search grows to before its next round. */
  uint32_t budget = 0;
  /** The corridor the search keeps to; empty for none. */
  std::vector<glm::vec2> corridor;
  /** Whether the goal-side proof has been tried, or can't be. */
  bool goalSideTried = false;
  /** What its searches build that another of them may use again. */
  std::any kept;
  /** When it was left at its budget cap. */
  std::chrono::steady_clock::time_point left;
  /** Metres round the start and goals the area covers. */
  float margin = 0.0f;
  /** Milliseconds it searched before this call. */
  double ms = 0.0;
  /** Whether it was left at its budget cap, its search in hand. */
  bool paused = false;
  /** Its own copy of the request, which `rig` refers to. */
  PlanRequest q;
  /** The result so far: its stats, added to across calls. */
  PlanResult r;
  /** The plan's vehicle. */
  std::optional<Motions> rig;
  /** The coarse graph's way from the start to the first goal. */
  std::vector<glm::vec2> route;
  /** The search in hand; null between areas. */
  std::unique_ptr<ISearch> search;
  /** Nodes grown by the searches finished before the one in hand. */
  uint32_t spent = 0;
  /** The tight gaps on the coarse graph's way. */
  std::vector<Pose2> vias;
  /** The whole area there is to search. */
  Rect world;
};

/**
 * Lays a way as it'll be driven: sampled, checked exactly, its speed profile
 * laid.
 * @param rig the plan's vehicle
 * @param q the plan
 * @param segs the way
 * @param r the result its path, seconds and the exact check's stats go in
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
  sample(r.path, 0.05f, q.vehicle.trailer ? &*q.vehicle.trailer : nullptr);
  Motions::Walk w;
  w.hitch = q.hitch;
  w.escape = rig.standsClear(q.from, q.hitch) ? 0.0f : ESCAPE_REACH;
  // The trailer's angle is integrated finer than the search did.
  w.slack = 0.06f;
  w.priceRoom = false;
  // It's checked as it's driven: its samples' steps (drivenSteps()), the very
  // steps a game checks the points it's handed by, its look-ahead, and a lane
  // trip checks a stretch by. Its segments walked a step apart put the poses,
  // and a trailer's angle integrated over other steps, a little elsewhere: a
  // way backing a trailer past a tree by a hair was clear by its segments and
  // touching by its points, planned and refused again for ever.
  const std::vector<Segment> driven = drivenSteps(r.path);
  const Stopwatch checkStart;
  const bool clear =
      rig.walk(q.from, driven, q.tunables.exactStep, true, w, true);
  r.stats.exactMs = checkStart.milliseconds();
  r.startIn = w.startIn;

  if (!clear)
  {
    r.stats.exactMiss = true;

    if (w.hit)
      r.why = "the exact check touches " + std::to_string(w.hit->id) + " at (" +
              std::to_string(w.hit->point.x) + ", " +
              std::to_string(w.hit->point.y) + ")";
    else
      r.why = "the exact check fails at (" + std::to_string(w.end.position.x) +
              ", " + std::to_string(w.end.position.y) +
              ") (swept, or the trailer's angle)";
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
 * The poses round a goal the goal-side proof's search shoots at from it
 * (SearchContext::rootShots): two and four tightest turns off, every 30
 * degrees round, facing the goal or away from it and 45 degrees either side
 * of those, the ways a vehicle comes in to it with a last shot from there.
 * @param goal the goal
 * @param minRadius the vehicle's tightest turn radius
 * @return the poses
 */
std::vector<Pose2> ringAround(Pose2 goal, float minRadius)
{
  std::vector<Pose2> ring;
  ring.reserve(2 * 12 * 6 + NEAR_GOAL_SHOTS);

  for (const float radii : {2.0f, 4.0f})
    for (int b = 0; b < 12; ++b)
    {
      const float bearing = static_cast<float>(b) * PI / 6.0f;
      const glm::vec2 at =
          goal.position + radii * minRadius * math::directionOf(bearing);

      for (const float facing : {0.0f, PI})
        for (const float off : {0.0f, 0.25f * PI, -0.25f * PI})
          ring.push_back({at, math::wrapAngle(bearing + facing + off)});
    }

  return ring;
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
 * Whether two requests ask for the same search but for their budgets and
 * their cancel flags. The space, cost and coarse graph aren't compared: the
 * request's resumeKey vouches for them. A request with a goal test is never
 * the same as another, as a test can't be compared.
 * @param a one request
 * @param b the other
 * @return true if they're the same
 */
bool sameSearch(const PlanRequest& a, const PlanRequest& b)
{
  return !a.goalTest && !b.goalTest && a.corridor == b.corridor &&
         a.corridorFrom == b.corridorFrom &&
         a.corridorWidth == b.corridorWidth && a.from == b.from &&
         a.goals == b.goals && a.hitch == b.hitch && a.margin == b.margin &&
         a.mode == b.mode && a.resumeKey == b.resumeKey &&
         a.search == b.search && a.smooth == b.smooth &&
         a.speedCap == b.speedCap && sameShapes(a.startIn, b.startIn) &&
         a.startSpeed == b.startSpeed && a.tunables == b.tunables &&
         a.vehicle == b.vehicle;
}

/**
 * The searches left at their budget caps, kept to go on with, shared by
 * every thread.
 * @param lock set to hold the list's lock while it's used
 * @return the list
 */
std::vector<std::unique_ptr<Run>>& keptRuns(std::unique_lock<std::mutex>& lock)
{
  static std::mutex mutex;
  static std::vector<std::unique_ptr<Run>> runs;
  lock = std::unique_lock<std::mutex>(mutex);
  const auto now = std::chrono::steady_clock::now();
  std::erase_if(
      runs,
      [&](const std::unique_ptr<Run>& run)
      {
        return std::chrono::duration<double>(now - run->left).count() >
               KEPT_SECONDS;
      });
  return runs;
}

/**
 * A search left at its budget cap for a request asked again with a larger
 * one, taken out of the kept ones, with the request's budgets and cancel flag.
 * @param q the request
 * @return the search; null for none to go on with
 */
std::unique_ptr<Run> takeRun(const PlanRequest& q)
{
  if (q.resumeKey == 0)
    return nullptr;

  std::unique_lock<std::mutex> lock;
  std::vector<std::unique_ptr<Run>>& runs = keptRuns(lock);
  const auto it = std::find_if(runs.begin(),
                               runs.end(),
                               [&](const std::unique_ptr<Run>& run)
                               { return run->q.resumeKey == q.resumeKey; });

  if (it == runs.end())
    return nullptr;

  std::unique_ptr<Run> run = std::move(*it);
  runs.erase(it);

  if (q.budgetCap <= run->q.budgetCap || !sameSearch(run->q, q))
    return nullptr;

  run->q.budgetCap = q.budgetCap;
  run->q.cancel = q.cancel;
  run->q.nodeBudget = q.nodeBudget;
  return run;
}

/**
 * Keeps a search left at its budget cap to go on with, in place of any kept
 * for the same key, the oldest let go past KEPT_RUNS.
 * @param run the search
 */
void keepRun(std::unique_ptr<Run> run)
{
  run->q.cancel = nullptr;
  run->left = std::chrono::steady_clock::now();
  std::unique_lock<std::mutex> lock;
  std::vector<std::unique_ptr<Run>>& runs = keptRuns(lock);
  std::erase_if(runs,
                [&](const std::unique_ptr<Run>& kept)
                { return kept->q.resumeKey == run->q.resumeKey; });

  if (runs.size() >= KEPT_RUNS)
    runs.erase(runs.begin());

  runs.push_back(std::move(run));
}

/**
 * Starts one plan of planNow(), looking as finely as its tunables say: what
 * it's proven at once, or the search set up.
 * @param q the plan
 * @param kept the searches' data kept from an earlier search of the plan
 * @param early the result when it's proven at once
 * @return the search; null when `early` holds the answer
 */
std::unique_ptr<Run>
startRun(const PlanRequest& q, std::any kept, PlanResult& early)
{
  const Stopwatch start;
  auto run = std::make_unique<Run>();
  run->q = q;
  run->kept = std::move(kept);
  const PlanRequest& rq = run->q;
  PlanResult& r = run->r;

  if (!rq.space || (rq.goals.empty() && !rq.goalTest))
  {
    early.state = PlanState::Blocked;
    early.why = "no space or no goal";
    return nullptr;
  }

  const Motions& rig = run->rig.emplace(rq);
  r.stats.setupMs = start.milliseconds();

  // A goal nothing can stand at, something standing on it or the cost layer
  // barring the ground under it, is never reached: that's proof at once, not
  // after growing every pose it could reach, as Nav2 Smac refuses a goal of
  // lethal cost. A parked vehicle's corner on another's parking spot would
  // otherwise grow millions of poses across a town. It isn't proof when the
  // plan starts touching something and the goal is within getting out of
  // that, as the way out is let off its touch.
  if (!rq.goals.empty() && !rq.goalTest)
  {
    const bool startClear = rig.standsClear(rq.from, rq.hitch);
    std::vector<Space::Hit> onGoals;
    std::optional<Pose2> barred;
    bool reachable = false;

    for (const Goal& g : rq.goals)
    {
      if (rq.cost && !std::isfinite(groundAt(*rq.cost, g.pose, rq.mode)))
      {
        barred = barred.value_or(g.pose);
        continue;
      }

      if (!startClear &&
          glm::length(g.pose.position - rq.from.position) <= ESCAPE_REACH)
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
      early = r;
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
      return nullptr;
    }
  }

  // The area searched is round the start and goals, and the coarse graph's
  // way with the corridor's width either side of it, so a gate far off the
  // start and goals, the only way out of where it stands, is in it from the
  // start. It's widened when the search was hemmed in only by it, which is no
  // proof, up to everything there is.
  run->world = searchBounds(rq);
  run->margin = rq.margin;
  run->corridor = rq.corridor;

  // The coarse graph: its way, the tight gaps on it (shots aimed through
  // them), and for a trip long by that way the corridor the search keeps to.
  if (rq.graph && !rq.goals.empty())
  {
    const float half =
        std::max(rig.reachY, rq.vehicle.trailer ? rig.towY : 0.0f);
    const Stopwatch graphStart;
    run->route = rq.graph->route(
        rq.from.position, rq.goals[0].pose.position, half, &run->vias);
    r.stats.graphMs = graphStart.milliseconds();
    float length = 0.0f;

    for (std::size_t i = 1; i < run->route.size(); ++i)
      length += glm::length(run->route[i] - run->route[i - 1]);

    if (run->corridor.empty() && length > rq.corridorFrom)
      run->corridor = run->route;
  }

  run->budget = std::max<uint32_t>(rq.nodeBudget, 1);
  run->goalSideTried = static_cast<bool>(rq.goalTest) ||
                       rq.vehicle.trailer.has_value() || rig.forwardOnly ||
                       !rig.standsClear(rq.from, rq.hitch);
  run->ms = start.milliseconds();
  return run;
}

/**
 * Whether a goal hemmed in where it stands, in a pocket the rig can't drive
 * out of, is proven from its side. The rig's motions are the same driven
 * either way, as it may reverse and tows nothing, so a goal is reachable from
 * the start only if the start is from the goal: a search from each goal to
 * the start that grows every pose it can reach within the first budget, never
 * meeting its area's edge, proves there's no way, where the search from the
 * start would grow every pose of the whole map to prove it. The search from
 * the start comes in to a goal with shots no motion of the search from the
 * goal follows, a gentler curve or a shorter straight, so that search first
 * shoots at the poses round its goal those shots come from: a ring of them,
 * ringAround(), and the poses the search from the start reached near the
 * goal, from any of which it may yet shoot in. It's tried once, when the
 * first search hasn't found a way in its first budget, and the nodes it grows
 * count against the plan's budget whatever it proves.
 * @param run the plan's search
 * @param forward the search from the start
 * @return true if every goal is proven out of reach
 */
bool goalSideBlocked(Run& run, const ISearch& forward)
{
  const PlanRequest& q = run.q;
  run.goalSideTried = true;

  for (const Goal& g : q.goals)
  {
    PlanRequest back = q;
    back.from = g.pose;
    back.hitch = 0.0f;
    back.startSpeed = 0.0f;
    back.goals = {Goal{.pose = q.from}};
    back.corridor.clear();
    const Motions backRig(back);
    std::vector<Pose2> shots = ringAround(g.pose, backRig.minRadius);
    const std::vector<Pose2> near = forward.reachedNear(
        g.pose.position, 4.0f * backRig.minRadius, NEAR_GOAL_SHOTS);
    shots.insert(shots.end(), near.begin(), near.end());
    const std::unique_ptr<ISearch> search =
        searches().make(q.search,
                        SearchContext{.area = run.area,
                                      .kept = &run.kept,
                                      .motions = backRig,
                                      .rootShots = std::move(shots)});

    if (!search)
      return false;

    const ISearch::Status st = search->run(std::max<uint32_t>(q.nodeBudget, 1));
    run.spent += search->grown();

    // A goal no motion or shot of the search gets out of is no proof: the
    // last stretch into a tight stand may be one neither follows.
    if (st != ISearch::Status::Exhausted || search->leftArea() ||
        search->grown() <= 1)
      return false;
  }

  return true;
}

/**
 * Searches on with a plan's search, from where it was set up or left at its
 * budget cap: each round out of budget hands on the clear way so far and goes
 * on with twice the budget, up to the cap, the area widened when the search
 * was hemmed in only by it.
 * @param run the plan's search
 * @param onPartial called with each clear way so far; may be empty
 * @return the plan's result; `run.paused` is set when it was left at the cap
 *   with its search in hand
 */
PlanResult searchOn(Run& run,
                    const std::function<void(const PlanResult&)>& onPartial)
{
  const Stopwatch start;
  const PlanRequest& q = run.q;
  const Motions& rig = *run.rig;
  PlanResult& r = run.r;
  const uint32_t first = std::max<uint32_t>(q.nodeBudget, 1);
  bool resumed = run.paused;
  run.paused = false;
  const auto done = [&](PlanResult out)
  {
    out.stats.ms = run.ms + start.milliseconds();
    return out;
  };
  // Twice the budget, up to the cap. Kept to the corridor a while without
  // getting there, the corridor's no help, such as a gap the coarse grid let
  // through that the rig can't thread: then it goes on without it.
  const auto corridorDone = [&]
  { return !run.corridor.empty() && run.budget > 4 * first; };
  const auto grow = [&]
  {
    run.budget = std::min(run.budget * 2, q.budgetCap);
    return corridorDone();
  };

  for (;;)
  {
    if (!run.search)
    {
      const Rect wanted = searchArea(q, run.route, run.margin);
      run.area = {
          glm::max(wanted.lo, run.world.lo), glm::min(wanted.hi, run.world.hi)};
      run.search = searches().make(q.search,
                                   SearchContext{.area = run.area,
                                                 .corridor = run.corridor,
                                                 .kept = &run.kept,
                                                 .motions = rig,
                                                 .vias = run.vias});
    }

    if (!run.search)
    {
      r.state = PlanState::Partial;
      r.why = "no search named '" + q.search + "'";
      return done(r);
    }

    ISearch& s = *run.search;

    for (;;)
    {
      if (resumed)
      {
        resumed = false;

        if (grow())
          break;
      }

      const ISearch::Status st =
          s.run(run.budget > run.spent ? run.budget - run.spent : 0);
      r.stats.nodes = run.spent + s.grown();
      r.stats.shots = s.shots();

      if (st == ISearch::Status::Found)
      {
        const Way c = s.found();
        s.describe(r.stats);
        r.stats.plain = c.links.size() <= 1;
        r.goal = c.goal;
        const Stopwatch finishStart;
        std::vector<Segment> segs;
        const Goal* goal =
            c.goal >= 0 ? &q.goals[static_cast<std::size_t>(c.goal)] : nullptr;

        if (q.smooth)
          segs = smooth(rig, c, goal);
        else
          for (const auto& l : c.links)
            segs.insert(segs.end(), l.begin(), l.end());

        r.stats.smoothMs = finishStart.milliseconds();
        finish(rig, q, std::move(segs), r);
        r.stats.finishMs = finishStart.milliseconds();
        r.state = PlanState::Found;
        return done(r);
      }

      if (!run.goalSideTried &&
          (st == ISearch::Status::Budget ||
           (st == ISearch::Status::Exhausted && s.leftArea())) &&
          goalSideBlocked(run, s))
      {
        r.state = PlanState::Blocked;
        r.stats.nodes = run.spent + s.grown();
        r.why = "no way: every pose the goal can be reached from searched";
        return done(r);
      }

      if (st == ISearch::Status::Exhausted)
        break;

      if (st == ISearch::Status::Unknown)
      {
        // A search that can't prove never says "no way".
        r.state = PlanState::Partial;
        r.why = "the search gave up without proof";
        return done(r);
      }

      if (q.cancel && q.cancel->load(std::memory_order_relaxed))
      {
        r.state = PlanState::Partial;
        r.why = "cancelled";
        return done(r);
      }

      ++r.stats.rounds;
      const Way c = s.bestSoFar();
      std::vector<Segment> segs;

      for (const auto& l : c.links)
        segs.insert(segs.end(), l.begin(), l.end());

      PlanResult partial = r;
      finish(rig, q, std::move(segs), partial);
      partial.state = PlanState::Partial;
      partial.why = "out of budget: searching on";

      if (run.budget >= q.budgetCap)
      {
        run.paused = true;
        run.ms += start.milliseconds();
        partial.stats.ms = run.ms;
        return partial;
      }

      if (onPartial)
        onPartial(done(partial));

      if (grow())
        break;
    }

    run.spent += s.grown();

    if (corridorDone())
    {
      ++r.stats.widened;
      run.corridor.clear();
      run.search.reset();
      continue;
    }

    const bool everything =
        run.area.lo.x <= run.world.lo.x && run.area.lo.y <= run.world.lo.y &&
        run.area.hi.x >= run.world.hi.x && run.area.hi.y >= run.world.hi.y;

    if (s.leftArea() && (!run.corridor.empty() || !everything))
    {
      ++r.stats.widened;
      run.search.reset();

      if (!run.corridor.empty())
        run.corridor.clear();
      else
        run.margin = run.margin * 2.5f + 10.0f;

      continue;
    }

    // Every pose it could reach grown and nothing gets there: proven.
    r.state = PlanState::Blocked;
    r.stats.nodes = run.spent;
    r.why = "no way: every reachable pose searched";
    r.blockers = s.blockers();
    return done(r);
  }
}

/**
 * One plan of planNow(), looking as finely as its tunables say, going on
 * with the search left at its budget cap for the same request when it's
 * asked again with a larger cap, and leaving its own to go on with when it's
 * left at the cap.
 * @param q the plan
 * @param onPartial called with each clear way so far; may be empty
 * @param kept the searches' data kept across the plan's searches, moved in
 *   and handed back
 * @return the plan's result
 */
PlanResult planOnce(const PlanRequest& q,
                    const std::function<void(const PlanResult&)>& onPartial,
                    std::any& kept)
{
  std::unique_ptr<Run> run = takeRun(q);

  if (!run)
  {
    PlanResult early;
    run = startRun(q, std::move(kept), early);

    if (!run)
      return early;
  }

  PlanResult r = searchOn(*run, onPartial);

  if (run->paused && q.resumeKey != 0)
  {
    keepRun(std::move(run));
    return r;
  }

  kept = std::move(run->kept);
  return r;
}

} // namespace

bool arrivesAsAsked(const Goal& goal,
                    std::span<const Segment> segments,
                    float run)
{
  return goal.arriveGear == 0 || (lastGear(segments) == goal.arriveGear &&
                                  lastRun(segments) >= run - 1e-3f);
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

PlanResult planNow(const PlanRequest& q,
                   const std::function<void(const PlanResult&)>& onPartial)
{
  SFS_PROFILE_SCOPE("nav/plan (workers)");
  // This thread's times and checks before, so the plan's own are told apart.
  double heur = 0.0;
  double shot = 0.0;
  double heading = 0.0;
  double words = 0.0;
  double near = 0.0;
  takeProfTimes(heur, shot, heading, words, near);
  const CheckStats checks0 = checkStats();
  const auto checked = [&](PlanResult& out)
  {
    const CheckStats& now = checkStats();
    out.stats.checks = now.exact - checks0.exact;
    out.stats.broadChecks = now.broad - checks0.broad;
    out.stats.checkMs = now.ms - checks0.ms;
    out.stats.costCalls = now.costs - checks0.costs;
    out.stats.costMs = now.costMs - checks0.costMs;
    out.stats.roomReads = now.rooms - checks0.rooms;
    out.stats.roomMs = now.roomMs - checks0.roomMs;
  };
  // What its searches build that another of them may use again.
  std::any kept;
  PlanResult r = planOnce(q, onPartial, kept);
  takeProfTimes(r.stats.heuristicMs,
                r.stats.shotMs,
                r.stats.headingMs,
                r.stats.wordsMs,
                r.stats.nearMs);

  // When the final check, finer than the search's, found a touch the
  // search's looks missed, which is rare, it's searched again looking as
  // finely.
  if (r.state == PlanState::Found && r.stats.exactMiss &&
      q.tunables.checkStep > q.tunables.exactStep)
  {
    PlanRequest fine = q;
    fine.tunables.checkStep = q.tunables.exactStep;
    PlanResult again = planOnce(fine, onPartial, kept);
    takeProfTimes(again.stats.heuristicMs,
                  again.stats.shotMs,
                  again.stats.headingMs,
                  again.stats.wordsMs,
                  again.stats.nearMs);
    again.stats.ms += r.stats.ms;
    again.stats.nodes += r.stats.nodes;
    again.stats.heuristicMs += r.stats.heuristicMs;
    again.stats.shotMs += r.stats.shotMs;
    again.stats.headingMs += r.stats.headingMs;
    again.stats.wordsMs += r.stats.wordsMs;
    again.stats.nearMs += r.stats.nearMs;
    checked(again);
    dumpRoute(q, again);
    return again;
  }

  checked(r);
  dumpRoute(q, r);
  return r;
}

float priceOf(const PlanRequest& request,
              Pose2 from,
              float hitch,
              const std::vector<Segment>& segments,
              bool check)
{
  const Motions rig(request, false);
  Motions::Walk w;
  w.hitch = hitch;
  w.escape = check && !rig.standsClear(from, hitch) ? ESCAPE_REACH : 0.0f;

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

std::optional<Space::Hit>
touches(const PlanRequest& request, Pose2 pose, std::optional<float> hitch)
{
  if (!request.space)
    return std::nullopt;

  return Motions(request, false).touches(pose, hitch);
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
  // what it touches.
  PlanRequest q = request;
  q.vehicle.mayReverse = true;

  for (VehicleModel::Mode& m : q.vehicle.modes)
    m.forwardOnly = false;

  const Motions rig(q, false);
  return touchesAlong(
      rig, from, hitch, segments, endAgainst, q.tunables.exactStep);
}

std::optional<float> touchesAlong(const Motions& rig,
                                  Pose2 from,
                                  float hitch,
                                  std::span<const Segment> segments,
                                  std::span<const uint64_t> endAgainst,
                                  float step)
{
  if (segments.empty())
    return std::nullopt;

  step = std::max(step, 0.01f);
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
  Motions::Walk w;
  w.hitch = hitch;
  w.escape = rig.standsClear(from, hitch) ? 0.0f : ESCAPE_REACH;
  // As the final check, finer than the search's.
  w.slack = 0.06f;
  w.priceRoom = false;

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

        if (!rig.walk(at, std::span<const Segment>(&part, 1), step, true, w))
          return s + ds;

        at = w.end;
        s += ds;
      }
    }
  }

  // The whole walk failed where the steps didn't: at its end.
  return s;
}

Rect searchArea(const PlanRequest& request,
                std::span<const glm::vec2> route,
                float margin)
{
  Rect area{request.from.position, request.from.position};

  for (const Goal& g : request.goals)
  {
    area.lo = glm::min(area.lo, g.pose.position);
    area.hi = glm::max(area.hi, g.pose.position);
  }

  area.lo -= margin;
  area.hi += margin;
  const float width = request.corridorWidth;

  for (const std::span<const glm::vec2> way :
       {std::span<const glm::vec2>(request.corridor), route})
    for (const glm::vec2 p : way)
    {
      area.lo = glm::min(area.lo, p - width);
      area.hi = glm::max(area.hi, p + width);
    }

  return area;
}

Rect searchBounds(const PlanRequest& request)
{
  const Rect ends = searchArea(request, {}, 0.0f);
  Rect world = request.space ? request.space->bounds() : ends;
  world.lo = glm::min(world.lo, ends.lo) - 30.0f;
  world.hi = glm::max(world.hi, ends.hi) + 30.0f;
  return world;
}

Searches& searches()
{
  static Searches* s = []
  {
    auto* list = new Searches;
    addHybridAStar(*list);
    return list;
  }();
  return *s;
}

} // namespace sfs::nav::vehicle
