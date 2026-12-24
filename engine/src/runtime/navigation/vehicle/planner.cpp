#include "engine/runtime/navigation/vehicle/planner.h"

#include "backIn.h"
#include "engine/core/logger/logger.h"
#include "engine/core/util/profiling.h"
#include "engine/core/util/stopwatch.h"
#include "engine/runtime/navigation/agentKind.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planningState.h"
#include "engine/runtime/navigation/planScheduler.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/vehicle/fold.h"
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
#include "searchScratch.h"
#include "shots.h"
#include "turningGuide.h"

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

/** What a search driving ahead came to (searchAhead()). */
struct Ahead
{
  /** What hems it in, when Exhausted. */
  std::vector<Hit> blockers;
  /** How it ended. */
  SearchEnd end = SearchEnd::Exhausted;
  /** The goal it reaches, an index into its request's; -1 for none. */
  int goal = -1;
  /** The guide made for the rig at full lock (RoutedSearch::lockGuide()). */
  std::shared_ptr<const TurningGuide> lockGuide;
  /** The way, smoothed; the clear way so far out of budget. */
  std::vector<Segment> segs;
};

/**
 * The part of a plan's budget cap its first tries may take, one over this, as
 * what follows them has the rest.
 */
constexpr uint32_t FIRST_SHARE = 8;

/** Line-ups tried before a kind of way in is given up. */
constexpr int LINE_UP_TRIES = 4;

/** A way that backs a trailer in, and what it costs. */
struct Backed
{
  /** Its search cost. */
  float cost = std::numeric_limits<float>::infinity();
  /** Whether a search for one ran out of budget. */
  bool outOfBudget = false;
  /** The goal it backs into, an index into the request's. */
  int goal = -1;
  /** The way; empty for none. */
  std::vector<Segment> segs;
};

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
 * Searches a plan in two tiers (RoutedSearch) and smooths its way once.
 * @param rig the plan's rig
 * @param guiding how it goes by a turning guide
 * @param partial called with each clear way so far; may be empty
 * @param stats the plan's stats, added to
 * @return what it came to
 */
Ahead searchOnce(const RigCheck& rig,
                 const Guiding& guiding,
                 const std::function<void(const Way&)>& partial,
                 PlanStats& stats)
{
  const PlanRequest& q = rig.request;
  Ahead out;
  Way found;

  // The search's scratch and the agent's kept field are let go before the
  // way is smoothed.
  {
    RoutedSearch search(rig, guiding, partial, stats);
    out.end = search.run(found, out.blockers);
    out.lockGuide = search.lockGuide();
  }

  if (out.end == SearchEnd::NoSearch || out.end == SearchEnd::Exhausted)
    return out;

  const Stopwatch smoothStart;
  out.goal = found.goal;
  const Goal* goal = found.goal >= 0
                         ? &q.goals[static_cast<std::size_t>(found.goal)]
                         : nullptr;
  out.segs = out.end == SearchEnd::Found && q.smooth ? smooth(rig, found, goal)
                                                     : asSearched(found);
  stats.smoothMs += smoothStart.milliseconds();
  return out;
}

/**
 * The nodes a plan's first tries are given before the whole of its budget: a
 * yard manoeuvre's, or a share of its cap where that's more.
 * @param q the plan
 * @return the nodes
 */
uint32_t firstBudget(const PlanRequest& q)
{
  return std::max(
      q.budgetCap / FIRST_SHARE, std::min(q.budgetCap, q.tunables.areaBudget));
}

/**
 * A plan with its nodes capped.
 * @param q the plan
 * @param cap the most nodes
 * @return the plan
 */
PlanRequest capped(const PlanRequest& q, uint32_t cap)
{
  PlanRequest out = q;
  out.budgetCap = glm::min(out.budgetCap, cap);
  out.nodeBudget = glm::min(out.nodeBudget, out.budgetCap);
  return out;
}

/**
 * A plan's first try, turning no tighter than a radius.
 * @param q the plan
 * @param radius the radius
 * @return the plan
 */
PlanRequest turningAt(const PlanRequest& q, float radius)
{
  PlanRequest out = capped(q, firstBudget(q));
  out.vehicle.minRadius = glm::max(out.vehicle.minRadius, radius);

  for (VehicleMode& mode : out.vehicle.modes)
    mode.minRadius = glm::max(mode.minRadius, radius);

  return out;
}

/**
 * Searches a plan as searchOnce() does. A towing rig that can turn tighter
 * than its trailer's limit lets it hold is searched for turning only as tight
 * as it can hold first, and at full lock when that finds nothing or goes much
 * further round: at full lock it's for ever up against the limit, which is
 * slow to search and leaves a way no room to be smoothed.
 * @param rig the plan's rig
 * @param cap the most nodes at full lock
 * @param partial called with each clear way so far; may be empty
 * @param stats the plan's stats, added to
 * @return what it came to
 */
Ahead searchAhead(const RigCheck& rig,
                  uint32_t cap,
                  const std::function<void(const Way&)>& partial,
                  PlanStats& stats)
{
  const PlanRequest& q = rig.request;
  const float held = heldRadius(q.vehicle);

  if (held <= rig.minRadius)
    return searchOnce(rig, {}, partial, stats);

  const PlanRequest gentle = turningAt(q, held);
  Ahead found = searchOnce(RigCheck(gentle), {.lock = &rig}, {}, stats);

  if (found.end == SearchEnd::Found || found.end == SearchEnd::NoSearch ||
      (q.cancel && q.cancel->load(std::memory_order_relaxed)))
    return found;

  const PlanRequest tight = capped(q, cap);
  return searchOnce(RigCheck(tight), {.made = found.lockGuide}, partial, stats);
}

/**
 * The cheapest way found that drives ahead to one of some ways' line-ups and
 * backs in along it, kept when it's cheaper than the one there is.
 * @param rig the plan's rig
 * @param back backing in for it
 * @param goals which of the request's goals each way backs into
 * @param ways the ways in, cheapest first
 * @param budget the most nodes the search to the line-ups grows
 * @param stats the plan's stats, added to
 * @param best the way kept
 */
void lineUpAndBack(const RigCheck& rig,
                   const BackIn& back,
                   std::span<const int> goals,
                   std::span<const InWay> ways,
                   uint32_t budget,
                   PlanStats& stats,
                   Backed& best)
{
  if (ways.empty())
    return;

  PlanRequest ahead = capped(rig.request, budget);
  ahead.goals.clear();
  ahead.heuristicKeep.reset();
  ahead.vehicle.mayReverse = false;
  // Which way each goal is the line-up of.
  std::vector<std::size_t> left;

  for (std::size_t i = 0; i < ways.size(); ++i)
  {
    ahead.goals.push_back(ways[i].lineUp());
    left.push_back(i);
  }

  const Pose2 from = rig.request.from;
  std::vector<Segment> in;

  // A line-up it comes to a hair too far off to back in from is left out, and
  // the rest searched again.
  for (int tries = 0; tries < LINE_UP_TRIES && !left.empty(); ++tries)
  {
    Ahead found = searchAhead(RigCheck(ahead), budget, {}, stats);

    if (found.end != SearchEnd::Found)
    {
      best.outOfBudget |= found.end == SearchEnd::Budget;
      return;
    }

    const std::size_t way = left[static_cast<std::size_t>(found.goal)];
    RigCheck::Walk lined = rig.startWalk(from, rig.request.hitch);
    RigCheck::Walk end;

    if (rig.walk(from, found.segs, true, lined) &&
        back.lay(ways[way], lined, in, end))
    {
      if (end.cost >= best.cost)
        return;

      found.segs.insert(found.segs.end(), in.begin(), in.end());
      best.cost = end.cost;
      best.goal = goals[way];
      best.segs = std::move(found.segs);
      return;
    }

    ahead.goals.erase(ahead.goals.begin() + found.goal);
    left.erase(left.begin() + found.goal);
  }
}

/**
 * Backs a trailer into the cheapest of some goals it can: straight back from
 * where it stands, or driving ahead to a pose it's lined up at and backing in
 * from there, straight where there's a straight way in and round a corner
 * where there isn't.
 * @param rig the plan's rig, which may back
 * @param goals the goals, indices into the request's
 * @param stats the plan's stats, added to
 * @return the way
 */
Backed
backedInto(const RigCheck& rig, std::span<const int> goals, PlanStats& stats)
{
  const PlanRequest& q = rig.request;
  const BackIn back(rig);
  Backed best;
  std::vector<InWay> ways;
  std::vector<int> into;

  for (const int g : goals)
  {
    const Goal& goal = q.goals[static_cast<std::size_t>(g)];
    std::vector<Segment> segs;
    RigCheck::Walk end;

    if (const std::optional<InWay> way = back.straightFrom(goal, q.from);
        way && back.lay(*way, rig.startWalk(q.from, q.hitch), segs, end) &&
        end.cost < best.cost)
    {
      best.cost = end.cost;
      best.goal = g;
      best.segs = segs;
    }

    back.straights(goal, ways);
    into.resize(ways.size(), g);
  }

  if (!best.segs.empty())
    return best;

  // Each kind of way in is given a yard manoeuvre's budget first, as a line-up
  // there's no room to come to could take all of the plan's to find out.
  const uint32_t yard = std::max(q.tunables.areaBudget, 1u);
  lineUpAndBack(rig, back, into, ways, yard, stats, best);

  if (!best.segs.empty())
    return best;

  const std::size_t straight = ways.size();

  for (const int g : goals)
  {
    back.corners(q.goals[static_cast<std::size_t>(g)], ways);
    into.resize(ways.size(), g);
  }

  lineUpAndBack(rig,
                back,
                std::span(into).subspan(straight),
                std::span(ways).subspan(straight),
                yard,
                stats,
                best);

  if (!best.segs.empty() || !best.outOfBudget)
    return best;

  best.outOfBudget = false;
  lineUpAndBack(rig, back, into, ways, firstBudget(q), stats, best);
  return best;
}

/**
 * Backs a trailer to where it can set off ahead from, no further than that
 * takes, and drives on from there: for a rig with no way ahead found from
 * where it stands. Turning gently first, as searchAhead() does.
 * @param rig the plan's rig, which may back
 * @param forward the plan, driving ahead only
 * @param stats the plan's stats, added to
 * @return the way, its goal an index into `forward`'s
 */
Backed
backedOff(const RigCheck& rig, const PlanRequest& forward, PlanStats& stats)
{
  const PlanRequest& q = rig.request;
  const BackIn back(rig);
  const RigCheck::Walk from = rig.startWalk(q.from, q.hitch);
  const float held = heldRadius(q.vehicle);
  Backed best;
  std::vector<Segment> segs;
  std::vector<InWay> ways;

  for (const float radius : {held, rig.minRadius})
  {
    // A trailer that holds the tightest turn has only that to try.
    if (radius < rig.minRadius)
      continue;

    PlanRequest ahead = turningAt(forward, radius);
    ahead.heuristicKeep.reset();
    ahead.startIn.reset();
    ahead.startSpeed = 0.0f;
    const RigCheck aheadRig(ahead);
    const auto guide = std::make_shared<const TurningGuide>(
        aheadRig, RoutedSearch::boundsOf(aheadRig), ahead.goals, q.from);
    stats.guidePoses += guide->grown();
    ways.clear();
    back.setOffs(from, *guide, ways);

    for (const InWay& way : ways)
    {
      RigCheck::Walk end;

      if (!back.lay(way, from, segs, end))
        continue;

      ahead.from = end.end;
      ahead.hitch = end.hitch;
      const Ahead on = searchOnce(RigCheck(ahead), {.made = guide}, {}, stats);

      if (on.end != SearchEnd::Found)
        continue;

      segs.insert(segs.end(), on.segs.begin(), on.segs.end());
      RigCheck::Walk whole = from;

      if (!rig.walk(q.from, segs, true, whole))
        continue;

      best.cost = whole.cost;
      best.goal = on.goal;
      best.segs = std::move(segs);
      return best;
    }
  }

  return best;
}

/**
 * Whether a towing rig's goal has a clear straight run in, driving forward.
 * @param rig a forward-only check of the plan's rig
 * @param goal the goal
 * @return true when it has
 */
bool runsStraightIn(const RigCheck& rig, const Goal& goal)
{
  SearchScratch* scratch = SearchScratch::take();
  std::array<int8_t, 2> linedIn{};
  const bool runs =
      Shots(rig, *scratch).approach(goal, linedIn.data()).has_value();
  SearchScratch::give(scratch);
  return runs;
}

/**
 * One plan of planNow(): refused where it can't end, else searched and laid.
 * A towing rig drives ahead and backs its trailer only as its last move into a
 * goal: one it's asked to back into, at once where none of its goals has a
 * clear straight run in, else where no way ahead is soon found. Where neither
 * is, it backs to where it can set off from, and only then is a way ahead
 * searched for with the whole budget, so it isn't kept waiting for one.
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

  const RigCheck rig(asked);
  r.stats.setupMs = start.milliseconds();

  if (refused(rig, asked, r))
  {
    r.stats.ms = start.milliseconds();
    return r;
  }

  // A towing rig's search drives ahead, to the goals it needn't back into.
  std::optional<PlanRequest> forward;
  std::optional<RigCheck> forwardRig;
  std::vector<int> goalIndex;
  std::vector<int> backable;
  bool runsIn = false;
  const bool towing = asked.vehicle.trailer.has_value();
  const bool mayBack = towing && asked.vehicle.mayReverse && !asked.goalTest;

  if (towing)
  {
    forward = asked;
    forward->vehicle.mayReverse = false;
    std::erase_if(
        forward->goals, [](const Goal& g) { return g.arriveGear < 0; });
    forwardRig.emplace(*forward);

    for (std::size_t i = 0; i < asked.goals.size(); ++i)
    {
      const Goal& goal = asked.goals[i];
      const int index = static_cast<int>(i);

      if (goal.arriveGear >= 0)
        goalIndex.push_back(index);

      if (!mayBack || goal.arriveGear > 0)
      {
        runsIn |= goal.arriveGear > 0;
        continue;
      }

      backable.push_back(index);
      runsIn |= goal.arriveGear == 0 && runsStraightIn(*forwardRig, goal);
    }
  }

  const RigCheck& ahead = forwardRig ? *forwardRig : rig;
  bool outOfBudget = false;
  const auto backed = [&](std::span<const int> goals)
  {
    if (goals.empty())
      return false;

    Backed way = backedInto(rig, goals, r.stats);
    outOfBudget |= way.outOfBudget;

    if (way.segs.empty())
      return false;

    r.state = PlanState::Found;
    r.goal = way.goal;
    finish(rig, asked, std::move(way.segs), r);
    r.stats.ms = start.milliseconds();
    return true;
  };

  // With no goal it could run straight into, it's backed in at once.
  if (!runsIn && backed(backable))
    return r;

  // Each clear way so far, laid as it would be driven, told as the budget
  // is doubled.
  std::function<void(const Way&)> partial;

  if (onPartial)
    partial = [&](const Way& soFar)
    {
      PlanResult told{
          .goal = -1, .state = PlanState::Partial, .stats = r.stats};
      finish(rig, asked, asSearched(soFar), told);
      told.why = "out of budget: searching on";
      onPartial(told);
    };

  Ahead found;

  const bool drivesAhead = !towing || !goalIndex.empty() || asked.goalTest;
  const uint32_t before = r.stats.nodes;

  // A way ahead that isn't soon found waits till backing has been tried.
  const bool backsFirst = towing && !asked.goalTest;

  if (drivesAhead)
    found =
        searchAhead(ahead,
                    backsFirst ? firstBudget(asked) : asked.budgetCap,
                    backsFirst ? std::function<void(const Way&)>() : partial,
                    r.stats);

  const auto isCancelled = [&]
  { return asked.cancel && asked.cancel->load(std::memory_order_relaxed); };

  if (found.end != SearchEnd::Found && !isCancelled() && runsIn &&
      backed(backable))
    return r;

  // With nothing grown it's shut in, and backing gets it no further.
  if (mayBack && rig.mayDrive(-1) && drivesAhead &&
      found.end != SearchEnd::Found && found.end != SearchEnd::NoSearch &&
      r.stats.nodes > before && !isCancelled())
  {
    if (Backed way = backedOff(rig, *forward, r.stats); !way.segs.empty())
    {
      r.state = PlanState::Found;
      r.goal = goalIndex[static_cast<std::size_t>(way.goal)];
      finish(rig, asked, std::move(way.segs), r);
      r.stats.ms = start.milliseconds();
      return r;
    }
  }

  if (backsFirst && drivesAhead && found.end == SearchEnd::Budget &&
      !isCancelled())
    found = searchOnce(ahead, {.make = false}, partial, r.stats);

  const bool cancelled = isCancelled();

  if (found.end == SearchEnd::NoSearch ||
      (found.end == SearchEnd::Exhausted && !outOfBudget))
  {
    r.state = found.end == SearchEnd::NoSearch ? PlanState::Partial
                                               : PlanState::Blocked;
    r.why = found.end == SearchEnd::NoSearch
                ? "no search named '" + asked.search + "'"
                : "no way: every pose it can reach searched";
    r.blockers = std::move(found.blockers);
    r.stats.ms = start.milliseconds();
    return r;
  }

  if (found.end == SearchEnd::Found)
  {
    const bool mapped = towing && found.goal >= 0;
    r.state = PlanState::Found;
    r.goal =
        mapped ? goalIndex[static_cast<std::size_t>(found.goal)] : found.goal;
  }
  else
  {
    r.state = PlanState::Partial;
    r.why = cancelled ? "cancelled" : "out of budget";
  }

  finish(rig, asked, std::move(found.segs), r);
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
