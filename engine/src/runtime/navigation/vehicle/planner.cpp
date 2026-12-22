#include "engine/runtime/navigation/vehicle/planner.h"

#include "engine/core/logger/logger.h"
#include "engine/core/util/profiling.h"
#include "engine/core/util/stopwatch.h"
#include "engine/runtime/navigation/agentKind.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planningState.h"
#include "engine/runtime/navigation/planScheduler.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/vehicle/rig.h"
#include "engine/runtime/navigation/vehicle/routeDump.h"
#include "engine/runtime/navigation/vehicle/smoother.h"
#include "engine/runtime/navigation/vehicle/speedProfile.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicle/vehicleSearch.h"
#include "hybridAStar.h"
#include "planMemory.h"
#include "routedSearch.h"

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

/**
 * Lays a way's speed profile, THE one every way is timed by: rolling the way
 * it sets off, from the request's start speed; rolling the other way, it
 * stops and shuttles first.
 * @param q the plan: its vehicle, speed cap and start speed
 * @param path the way, sampled; its speeds and times laid
 * @return its seconds
 */
float profiled(const PlanRequest& q, VehiclePath& path)
{
  const auto first =
      std::find_if(path.segments.begin(),
                   path.segments.end(),
                   [](const Segment& s) { return s.length > 0.0f; });
  const bool moving = first != path.segments.end() && q.startSpeed != 0.0f;
  const bool sameWay = moving && (q.startSpeed > 0.0f) == (first->gear > 0);
  profile(path, q.vehicle, q.speedCap, sameWay ? std::abs(q.startSpeed) : 0.0f);

  if (moving && !sameWay)
  {
    const float stopping =
        q.vehicle.reverseSeconds(std::abs(q.startSpeed), 0.0f);

    for (PathPoint& p : path.points)
      p.time += stopping;
  }

  return path.duration();
}

/**
 * Lays a way as it'll be driven: sampled, checked by THE check, the one the
 * search checked every motion by, priced, and its speed profile laid.
 * @param rig the plan's rig
 * @param q the plan
 * @param segs the way
 * @param r the result its path, cost, seconds and the check's stats go in
 */
void finish(const RigCheck& rig,
            const PlanRequest& q,
            std::vector<Segment> segs,
            PlanResult& r)
{
  r.path = {};
  r.path.start = q.from;
  r.path.startHitch = q.hitch;
  r.path.segments = std::move(segs);
  sample(r.path, q.tunables.sampleStep, rig.towed());
  RigCheck::Walk w = rig.startWalk(q.from, q.hitch);
  // It's checked along its own segments by THE check the search used, so a
  // touch here is a bug: told, never searched again.
  const Stopwatch checkStart;
  const bool clear = rig.walk(q.from, r.path.segments, true, w, true);
  r.stats.exactMs = checkStart.milliseconds();
  r.startIn = w.startIn;
  r.cost = w.cost;

  if (!clear && r.state != PlanState::Partial)
  {
    const glm::vec2 at = w.hit ? w.hit->point : w.end.position;
    LOG_WARN("Navigation: a planned way fails its final check at (" +
             std::to_string(at.x) + ", " + std::to_string(at.y) + ")");
  }

  const Stopwatch profileStart;
  r.seconds = profiled(q, r.path);
  r.stats.profileMs = profileStart.milliseconds();
}

/**
 * Why a plan can't end where it's asked to, known before any search, as Nav2
 * Smac refuses a goal of lethal cost: every goal is ground the cost layer
 * bars or has something standing on it. Not when the plan starts touching
 * something and the goal is within getting out of that, as the way out is let
 * off its touch.
 * @param rig the plan's rig
 * @param q the plan
 * @param r given the state, why and blockers when it's refused
 * @return true when it's refused
 */
bool refused(const RigCheck& rig, const PlanRequest& q, PlanResult& r)
{
  if (q.goals.empty() || q.goalTest)
    return false;

  const bool startClear = !rig.touches(q.from, q.hitch);
  std::vector<Hit> onGoals;
  std::optional<Pose2> barred;

  for (const Goal& g : q.goals)
  {
    if (!std::isfinite(rig.groundAt(g.pose, g.hitch)))
    {
      barred = barred.value_or(g.pose);
      continue;
    }

    if (!startClear &&
        glm::length(g.pose.position - q.from.position) <= ESCAPE_REACH)
      return false;

    const std::optional<Hit> hit = rig.touches(g.pose, g.hitch);

    if (!hit)
      return false;

    onGoals.push_back(*hit);
  }

  const glm::vec2 at =
      onGoals.empty() ? barred->position : onGoals.front().point;
  const std::string where =
      "(at (" + std::to_string(at.x) + ", " + std::to_string(at.y) + "))";
  r.state = PlanState::Blocked;
  r.why = onGoals.empty()
              ? "no way: where it's to stop is ground it's kept off " + where
              : "no way: something stands where it's to stop " + where;
  r.blockers = std::move(onGoals);
  return true;
}

/**
 * One plan of planNow(): refused where it can't end, else searched in two
 * tiers (RoutedSearch), smoothed once over the whole way and laid.
 * @param asked the plan
 * @param onPartial called with each clear way so far; may be empty
 * @return the plan's result
 */
PlanResult planSearched(const PlanRequest& asked,
                        const std::function<void(const PlanResult&)>& onPartial)
{
  const Stopwatch start;
  PlanResult r;

  if (asked.goals.empty() && !asked.goalTest)
  {
    r.state = PlanState::Blocked;
    r.why = "no goal";
    return r;
  }

  // Towed reversing is out: a towing rig is planned forward only, and a goal
  // it must back into isn't one it can reach.
  std::optional<PlanRequest> forward;
  std::vector<int> goalIndex;

  if (asked.vehicle.trailer)
  {
    forward = asked;
    forward->vehicle.mayReverse = false;
    forward->goals.clear();

    for (std::size_t i = 0; i < asked.goals.size(); ++i)
    {
      if (asked.goals[i].arriveGear < 0)
        continue;

      forward->goals.push_back(asked.goals[i]);
      goalIndex.push_back(static_cast<int>(i));
    }

    if (forward->goals.empty() && !asked.goalTest)
    {
      r.state = PlanState::Blocked;
      r.why = std::string(NEEDS_TOWED_REVERSING);
      return r;
    }
  }

  const PlanRequest& q = forward ? *forward : asked;
  const RigCheck rig(q);
  r.stats.setupMs = start.milliseconds();

  if (refused(rig, q, r))
  {
    r.stats.ms = start.milliseconds();
    return r;
  }

  // Each clear way so far, laid as it would be driven, told as the budget
  // is doubled.
  std::function<void(const Way&)> partial;

  if (onPartial)
    partial = [&](const Way& soFar)
    {
      PlanResult told{
          .goal = -1, .state = PlanState::Partial, .stats = r.stats};
      finish(rig, q, asSearched(soFar), told);
      told.why = "out of budget: searching on";
      onPartial(told);
    };

  Way found;
  std::vector<Hit> blockers;
  SearchEnd end = SearchEnd::Found;

  // The search's scratch and the agent's kept field are let go before the
  // way is smoothed.
  {
    RoutedSearch search(rig, partial, r.stats);
    end = search.run(found, blockers);
  }

  if (end == SearchEnd::NoSearch || end == SearchEnd::Exhausted)
  {
    r.state =
        end == SearchEnd::NoSearch ? PlanState::Partial : PlanState::Blocked;
    r.why = end == SearchEnd::NoSearch
                ? "no search named '" + q.search + "'"
                : "no way: every pose it can reach searched";
    r.blockers = std::move(blockers);
    r.stats.ms = start.milliseconds();
    return r;
  }

  const Stopwatch smoothStart;
  std::vector<Segment> segs;

  if (end == SearchEnd::Budget)
  {
    const bool cancelled =
        q.cancel && q.cancel->load(std::memory_order_relaxed);
    r.state = PlanState::Partial;
    r.why = cancelled ? "cancelled" : "out of budget";
    segs = asSearched(found);
  }
  else
  {
    const Goal* goal = found.goal >= 0
                           ? &q.goals[static_cast<std::size_t>(found.goal)]
                           : nullptr;
    const bool mapped = forward && found.goal >= 0;
    r.state = PlanState::Found;
    r.goal =
        mapped ? goalIndex[static_cast<std::size_t>(found.goal)] : found.goal;
    segs = q.smooth ? smooth(rig, found, goal) : asSearched(found);
  }

  r.stats.smoothMs = smoothStart.milliseconds();
  finish(rig, q, std::move(segs), r);
  r.stats.ms = start.milliseconds();
  return r;
}

/**
 * Whether two lists of shapes a way out is held to are the same.
 * @param a one list; null for none
 * @param b the other
 * @return true if they're the same
 */
bool sameShapes(const std::shared_ptr<const std::vector<Overlap>>& a,
                const std::shared_ptr<const std::vector<Overlap>>& b)
{
  return a == b || (a && b && *a == *b);
}

/**
 * Whether two requests ask for the same plan but for their budgets and
 * their cancel flags. The costmap, overlay and cost aren't compared: the
 * request's resumeKey vouches for them. A request with a goal test is never
 * the same as another, as a test can't be compared.
 * @param a one request
 * @param b the other
 * @return true if they're the same
 */
bool samePlan(const PlanRequest& a, const PlanRequest& b)
{
  return !a.goalTest && !b.goalTest && a.from == b.from && a.goals == b.goals &&
         a.hitch == b.hitch && a.mode == b.mode && a.overhangs == b.overhangs &&
         a.resumeKey == b.resumeKey && a.search == b.search &&
         a.smooth == b.smooth && a.speedCap == b.speedCap &&
         sameShapes(a.startIn, b.startIn) && a.startSpeed == b.startSpeed &&
         a.tunables == b.tunables && a.vehicle == b.vehicle &&
         a.within.has_value() == b.within.has_value() &&
         (!a.within ||
          (a.within->lo == b.within->lo && a.within->hi == b.within->hi));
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
 * Metres along a segment THE check found touching, walked on from `w`,
 * before its first touch, to a centimetre: its first part walked again,
 * halving between the longest clear and the shortest touching. A part found
 * clear is clear all along, as the check steps conservatively.
 * @param rig the check's rig
 * @param from where the segment starts
 * @param seg the segment
 * @param w the walk as it was where the segment starts
 * @return the metres to the touch, at most the segment's length
 */
float touchWithin(const RigCheck& rig,
                  Pose2 from,
                  const Segment& seg,
                  const RigCheck::Walk& w)
{
  float clear = 0.0f;
  float touching = seg.length;

  while (touching - clear > 0.01f)
  {
    const float mid = 0.5f * (clear + touching);
    const Segment part{
        seg.gear, mid, seg.k0, seg.k0 + (seg.k1 - seg.k0) * mid / seg.length};
    RigCheck::Walk again = w;

    if (rig.walk(from, std::span<const Segment>(&part, 1), true, again))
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

float costOf(const PlanRequest& request,
             Pose2 from,
             float hitch,
             std::span<const Segment> segments,
             bool check)
{
  const RigCheck rig(request);
  // Only a walk that checks gets out of a touch, so only it asks.
  RigCheck::Walk w;
  w.hitch = hitch;

  if (check)
    w = rig.startWalk(from, hitch);

  if (!rig.walk(from, segments, check, w))
    return FOREVER;

  return w.cost;
}

float groundAt(const PlanRequest& request,
               Pose2 pose,
               std::optional<float> hitch)
{
  return RigCheck(request).groundAt(pose, hitch);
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
  std::optional<PlanRequest> bigger;

  if (grown)
  {
    bigger = *q;
    bigger->budgetCap = grown->q.budgetCap;
    q = &*bigger;
  }

  PlanResult r = planSearched(*q, onPartial);
  const ProfTimes times = takeProfTimes();
  r.stats.growMs = times.grow;
  r.stats.heuristicMs = times.heur;
  r.stats.shotMs = times.shot;
  r.stats.tableMs = times.tables;
  // Getting the distance tables is off the plan's own clock: one is read from
  // the cache, or made once for every plan after it.
  r.stats.heuristicMs = std::max(r.stats.heuristicMs - r.stats.tableMs, 0.0);
  r.stats.ms = std::max(r.stats.ms - r.stats.tableMs, 0.0);
  r.doublings = grown ? grown->doublings : 0;
  PlanMemory* memory = memoryOf(*q);
  const bool cancelled =
      q->cancel && q->cancel->load(std::memory_order_relaxed);

  if (r.state == PlanState::Partial && memory && q->resumeKey != 0 &&
      r.doublings < q->mostDoublings && !cancelled)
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
  SFS_PROFILE_COUNT("nav/plan nodes", r.stats.nodes);
  SFS_PROFILE_COUNT("nav/plan exact checks", r.stats.checks);
  SFS_PROFILE_COUNT("nav/plan broad checks", r.stats.broadChecks);
  SFS_PROFILE_COUNT("nav/plan cost reads", r.stats.costCalls);
  dumpRoute(asked, r, reads.get());
  return r;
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

float timeOf(const PlanRequest& request,
             Pose2 from,
             float hitch,
             std::span<const Segment> segments)
{
  if (lengthOf(segments) <= 0.0f)
    return 0.0f;

  VehiclePath path;
  path.start = from;
  path.startHitch = hitch;
  path.segments.assign(segments.begin(), segments.end());
  sample(path,
         request.tunables.sampleStep,
         request.vehicle.trailer ? &*request.vehicle.trailer : nullptr);
  return profiled(request, path);
}

std::optional<Hit> touches(const PlanRequest& request,
                           Pose2 pose,
                           std::optional<float> hitch,
                           std::span<const uint64_t> ignore)
{
  return RigCheck(request).touches(pose, hitch, ignore);
}

std::optional<float> touchesAlong(const PlanRequest& request,
                                  Pose2 from,
                                  float hitch,
                                  std::span<const Segment> segments,
                                  std::span<const uint64_t> endAgainst)
{
  if (segments.empty())
    return std::nullopt;

  // Either gear is allowed: the way's the game's, and the check only says
  // what it touches. A game's look-ahead may ask every frame, so the request
  // isn't copied to say so.
  RigCheck rig(request);
  rig.forwardOnly = false;
  return touchesAlong(rig, from, hitch, segments, endAgainst);
}

std::optional<float> touchesAlong(const RigCheck& rig,
                                  Pose2 from,
                                  float hitch,
                                  std::span<const Segment> segments,
                                  std::span<const uint64_t> endAgainst)
{
  if (segments.empty())
    return std::nullopt;

  // Its last ESCAPE_REACH metres come to what its end is meant to meet, as
  // backing onto what it's to hitch: touches with that are let off there, and
  // with nothing else. The way is walked in pieces, the segment the let-off
  // starts in cut in two, so not a metre of it is checked with the wrong
  // let-off.
  const float letOffFrom =
      endAgainst.empty() ? FOREVER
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
  const RigCheck::Walk start = rig.startWalk(from, hitch);

  {
    RigCheck::Walk all = start;
    Pose2 at = from;
    bool clear = true;

    for (std::size_t p = 0; p < pieces.size() && clear; ++p)
    {
      all.ignore = ignoreIn(p);
      clear = rig.walk(at, pieces[p], true, all);
      at = all.end;
    }

    if (clear)
      return std::nullopt;
  }

  // Where it touches is found a segment at a time, the walk carried on from
  // one to the next, then within the segment that touches.
  RigCheck::Walk w = start;
  float s = 0.0f;
  Pose2 at = from;

  for (std::size_t p = 0; p < pieces.size(); ++p)
  {
    w.ignore = ignoreIn(p);

    for (const Segment& seg : pieces[p])
    {
      if (seg.length <= 0.0f)
        continue;

      const RigCheck::Walk was = w;

      if (!rig.walk(at, std::span<const Segment>(&seg, 1), true, w))
        return s + touchWithin(rig, at, seg, was);

      at = w.end;
      s += seg.length;
    }
  }

  // The whole walk failed where the segments didn't: at its end.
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

Searches& searches(PlanningState& state)
{
  return state.part<PlanMemory>().searches();
}

} // namespace sfs::nav::vehicle
