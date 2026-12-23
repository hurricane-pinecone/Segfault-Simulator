#include "engine/core/logger/logger.h"
#include "engine/runtime/navigation/agentEvent.h"
#include "engine/runtime/navigation/agentId.h"
#include "engine/runtime/navigation/agentKind.h"
#include "engine/runtime/navigation/agentState.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/fleet.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/ground.h"
#include "engine/runtime/navigation/planScheduler.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/shape.h"
#include "engine/runtime/navigation/traffic.h"
#include "engine/runtime/navigation/trafficState.h"

#include <glm/glm/ext/quaternion_trigonometric.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <algorithm>
#include <any>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace sfs::nav
{

std::optional<AgentPlan> Fleet::ahead(AgentId id)
{
  auto* const it = stateOf(id);

  if (!it || !it->aheadJob)
    return std::nullopt;

  NavAgentState& a = *it;
  std::optional<AgentPlan> plan = finished(m_scheduler.get(), *a.aheadJob);

  if (plan)
    a.aheadJob = nullptr;

  return plan;
}

bool Fleet::planAhead(AgentId id, PlanAsk ask)
{
  auto* const it = stateOf(id);

  if (!it)
    return false;

  NavAgentState& a = *it;

  if (a.aheadJob && a.aheadJob->id && m_scheduler)
    m_scheduler->cancel(a.aheadJob->id);

  a.aheadJob = nullptr;
  // From where its path ends, needed by when it gets there: its speed
  // profile's game seconds left.
  double left = 0.0;

  if (a.hasPath() && !a.done)
  {
    const AgentPath& path = *a.motion->path();
    const AgentPath::Sample& end = path.samples.back();
    ask.from = end.pose;
    ask.hitch = end.hitch;
    const std::size_t i = std::min(a.motion->index(), path.samples.size() - 1);
    left = std::max(0.0f, end.time - path.samples[i].time);
  }
  else
  {
    ask.from = a.where();
    ask.hitch = a.hitchNow();
  }

  if (!ask.world.map)
    ask.world = planWorld(id, {});

  a.aheadJob = start(id,
                     a,
                     std::move(ask),
                     "next way",
                     PlanScheduler::Deadline::in(left),
                     true);
  return true;
}

AgentPlan Fleet::planNow(AgentId id, PlanAsk ask) const
{
  auto* const it = stateOf(id);

  if (!it)
    return {};

  const NavAgentState& a = *it;

  if (!ask.world.map)
    ask.world = planWorld(id, {});

  AgentPlan plan = a.kind->plan(a.spec, ask, {});
  plan.map = ask.world.map;
  return plan;
}

uint64_t Fleet::requestGoal(AgentId id, AgentGoal goal)
{
  return requestGoals(id, {goal});
}

uint64_t Fleet::requestGoals(AgentId id,
                             std::vector<AgentGoal> goals,
                             std::function<bool(Pose2)> goalTest)
{
  auto* const it = stateOf(id);

  if (!it)
    return 0;

  // Sent somewhere: the driver's let go.
  handBack(id);
  NavAgentState& a = *it;
  a.goals = std::move(goals);
  a.goalTest = std::move(goalTest);
  a.request = m_nextRequest++;
  a.replanning = false;
  a.arrived = a.blocked = a.blockedAtEnd = false;
  a.onTrip = a.toWaitSpot = a.stuck = false;
  a.yieldTo.clear();
  a.blockers.clear();
  avoidNone(a);
  a.growSearch = false;
  ask(id, a, AgentWant::Trip);
  return a.request;
}

StandCheck Fleet::standCheck(AgentId id, StandAsk ask) const
{
  const NavAgentState* a = stateOf(id);

  if (!a || !a->kind)
    return [](Pose2) { return true; };

  return [kind = a->kind,
          spec = a->spec,
          world = worldFor(id, {.others = ask.others, .moving = ask.moving}),
          ask = std::move(ask)](Pose2 pose)
  { return !kind->standHit(spec, world, pose, ask); };
}

std::optional<Hit>
Fleet::standHit(AgentId id, Pose2 pose, const StandAsk& ask) const
{
  const NavAgentState* a = stateOf(id);

  if (!a || !a->kind)
    return std::nullopt;

  return a->kind->standHit(
      a->spec,
      worldFor(id, {.others = ask.others, .moving = ask.moving}),
      pose,
      ask);
}

World Fleet::worldFor(AgentId id, const WorldAsk& ask) const
{
  if (ask.others)
    return planWorld(id, {}, ask.ignore, ask.moving);

  return m_world;
}

void Fleet::ask(AgentId, NavAgentState& a, AgentWant want)
{
  if (a.job && a.job->id && m_scheduler)
    m_scheduler->cancel(a.job->id);

  a.job = nullptr;
  a.want = want;
}

std::optional<AgentPlan> Fleet::finished(PlanScheduler* scheduler, PlanJob& job)
{
  if (job.plan || !scheduler)
    return job.plan;

  PlanScheduler::Collected c = scheduler->collect(job.id);

  for (std::any& leg : c.legs)
    if (AgentPlan* p = std::any_cast<AgentPlan>(&leg))
      job.plan = std::move(*p);

  if (!job.plan && (c.state == PlanScheduler::State::Failed ||
                    c.state == PlanScheduler::State::Unknown ||
                    c.state == PlanScheduler::State::Done))
  {
    // Failed, logged: nothing clear, as a search that found nothing.
    AgentPlan none;
    none.state = PlanState::Partial;
    none.why = "its plan failed";
    job.plan = std::move(none);
  }

  return job.plan;
}

HeightBand Fleet::heightsOf(const NavAgentState& a)
{
  HeightBand band = bandOf(a.spec.boxes);

  if (a.spec.trailer)
  {
    const HeightBand towed = bandOf(a.spec.trailer->boxes);
    band.bottom = std::min(band.bottom, towed.bottom);
    band.top = std::max(band.top, towed.top);
  }

  return band;
}

Fleet::Round
Fleet::planRound(AgentId id, NavAgentState& a, const AgentPlan& plan)
{
  // Its way as it will claim it, all of it, times from now as it stands.
  TrafficClaim way;
  way.priority = priorityOf(id);
  way.escapeReach = a.kind->escapeReach();
  way.body = a.kind->footprint(a.spec, a.where(), a.hitchNow());
  way.here = way.body.size();
  way.still = true;
  way.leaving = a.toWaitSpot ? a.waitFrom : 0;
  way.leavingAll = a.toWaitSpot && !a.yieldTo.empty();
  const std::vector<AgentPath::Sample>& p = plan.path->samples;
  float last = -1.0f;

  for (std::size_t k = 0; k < p.size(); ++k)
  {
    if (!onClaimGrid(p, k, m_settings.claimEvery, last))
      continue;

    way.ahead.push_back(
        {.boxes = a.kind->footprint(a.spec, p[k].pose, p[k].hitch),
         .enter = p[k].time - m_settings.claimWindow,
         .exit = p[k].time + m_settings.claimWindow,
         .s = p[k].s});
  }

  // A trip may wait anywhere clear short of a meeting; one going to a wait
  // spot only where it stands now: it's off to wait clear of them.
  const Traffic::Crossing x =
      m_traffic.crossing(id, way, a.jobFor == AgentWant::Trip);

  if (x.at < 0)
    return Round::Clear;

  const Pose2 at = p[std::min<std::size_t>(
                         std::lower_bound(p.begin(),
                                          p.end(),
                                          way.ahead[x.at].s,
                                          [](const AgentPath::Sample& q,
                                             float s) { return q.s < s; }) -
                             p.begin(),
                         p.size() - 1)]
                       .pose;
  char where[96];
  std::snprintf(
      where, sizeof(where), " at (%.1f, %.1f)", at.position.x, at.position.y);
  const char* what = a.jobFor == AgentWant::WaitSpot ? "wait spot" : "trip";

  if (a.avoided >= m_settings.avoidTries)
  {
    LOG_INFO("Navigation: " + nameOf(id) + "'s way to its " + what +
             " would still hold it in " + nameOf(x.by) + "'s way" + where);
    return Round::Held;
  }

  ++a.avoided;

  // That one's way a solid on the next one, the traffic margin kept off
  // it, but for the ground it's in now: it goes out through that.
  for (Footprint f : m_traffic.claimed(x.by))
  {
    f.half += glm::vec2(m_traffic.margin());

    if (!footprintsMeet(std::span<const Footprint>(&f, 1), way.body))
      a.avoid.push_back(f);
  }

  if (!a.firstTry)
    a.firstTry = plan;

  LOG_INFO("Navigation: " + nameOf(id) + "'s way to its " + what +
           " would hold it standing in " + nameOf(x.by) + "'s way" + where +
           ": planned again round that one's way");
  ++a.counters.replans;
  ask(id, a, a.jobFor);
  return Round::Again;
}

World Fleet::planWorld(AgentId except,
                       const std::vector<Footprint>& more,
                       std::span<const uint64_t> ignore,
                       bool moving) const
{
  const Ground* ground = m_world.map ? m_world.map->ground() : nullptr;
  std::vector<Shape> shapes;
  // Each footprint an upright box from the band's bottom to its top, stood
  // on the ground at its middle as the costmap's shapes are.
  const auto put = [&](const Footprint& f,
                       uint64_t id,
                       uint32_t part,
                       const HeightBand& band)
  {
    const float level = ground ? ground->heightAt(f.centre) : 0.0f;
    const float half = 0.5f * std::max(band.top - band.bottom, 0.0f);
    shapes.push_back(
        {.bottom = band.bottom,
         .centre = glm::vec3(f.centre, level + band.bottom + half),
         .entity = id,
         .half = glm::vec3(f.half, half),
         .kind = ShapeKind::Box,
         .part = part,
         .rotation = glm::angleAxis(f.heading, glm::vec3(0.0f, 0.0f, 1.0f)),
         .top = band.top});
  };

  std::vector<Footprint> feet;

  for (const auto [entity, a] : agents())
  {
    const AgentId id = entity.getId();

    if (id == except || (!moving && !standsInWay(a, speedCapOf(id))) ||
        std::find(ignore.begin(), ignore.end(), id) != ignore.end())
      continue;

    feet.clear();
    a.kind->footprintInto(a.spec, a.where(), a.hitchNow(), feet);

    if (moving && !a.standing())
      nextInto(a, feet);

    const HeightBand band = heightsOf(a);

    for (std::size_t k = 0; k < feet.size(); ++k)
      put(feet[k], id, static_cast<uint32_t>(k), band);
  }

  // Ground it keeps off, at the heights it takes up itself.
  const NavAgentState* self = stateOf(except);
  const HeightBand own = self ? heightsOf(*self) : HeightBand{};

  for (std::size_t k = 0; k < more.size(); ++k)
    put(more[k], 0, static_cast<uint32_t>(k), own);

  World w = m_world;

  if (!shapes.empty())
    w.overlay = std::make_shared<const Overlay>(std::move(shapes));

  return w;
}

void Fleet::poll(AgentId id, NavAgentState& a)
{
  if (!a.job)
    return;

  std::optional<AgentPlan> plan = finished(m_scheduler.get(), *a.job);

  if (!plan)
    return;

  a.job = nullptr;
  take(id, a, *plan);
}

std::shared_ptr<PlanJob> Fleet::start(AgentId id,
                                      const NavAgentState& a,
                                      PlanAsk ask,
                                      const char* what,
                                      PlanScheduler::Deadline deadline,
                                      bool lookAhead)
{
  auto job = std::make_shared<PlanJob>();

  if (!m_scheduler)
  {
    job->plan = a.kind->plan(a.spec, ask, {});
    job->plan->map = ask.world.map;
    return job;
  }

  // Only the finished plan: the clear way so far is never driven.
  job->id = m_scheduler->submitOne(
      id,
      nameOf(id) + ": " + what,
      deadline,
      [kind = a.kind, spec = a.spec, ask = std::move(ask)](
          const std::atomic<bool>& cancel) mutable
      {
        ask.cancel = &cancel;
        AgentPlan plan = kind->plan(spec, ask, {});
        plan.map = ask.world.map;
        return std::any(std::move(plan));
      },
      lookAhead);
  return job;
}

void Fleet::submit(AgentId id, NavAgentState& a)
{
  PlanAsk ask;
  ask.from = a.where();
  ask.hitch = a.hitchNow();
  // Set off again from a stand, as after giving way, it's held to how deep
  // its last plan's way out started, so its restarts never creep in.
  ask.startIn = a.startIn;
  const bool grow = a.growSearch;
  a.growSearch = false;

  if (a.want == AgentWant::WaitSpot)
  {
    // Anywhere its body is clear of every reservation ranked above it and may
    // wait; the body of the one it's in the way of and the narrow ground
    // others hold are solids on the way there.
    // Not ground it's in already: it goes out through that.
    const std::vector<Footprint> here =
        a.kind->footprint(a.spec, a.where(), a.hitchNow());
    // Each held stretch it's in left out whole, not just the part under
    // it: backing out along a lane another holds, all of it behind it was
    // a solid.
    std::vector<Footprint> solids = m_traffic.heldBesides(id, here);
    // Breaking a deadlock: every other member's body a solid on the way, and
    // all the ground each claims to be clear of, whatever their ranks.
    std::vector<AgentId> others = a.yieldTo;

    if (std::find(others.begin(), others.end(), a.waitFrom) == others.end())
      others.push_back(a.waitFrom);

    // Each one's claimed body: where it is and, moving, its stopping
    // stretch, so its way passes where one still rolling to its stop will
    // stand. Those it yields to in a deadlock kept the traffic margin off,
    // not just clear of touching: going by them it's never in their way, so
    // none of them goes off to a wait spot too.
    for (const AgentId oid : others)
    {
      const bool yieldingTo =
          std::find(a.yieldTo.begin(), a.yieldTo.end(), oid) != a.yieldTo.end();

      for (Footprint f : m_traffic.bodyOf(oid))
      {
        if (yieldingTo)
          f.half += glm::vec2(m_traffic.margin());

        solids.push_back(f);
      }
    }

    solids.insert(solids.end(), a.avoid.begin(), a.avoid.end());
    ask.world = planWorld(id, solids);
    std::vector<Footprint> reserved = m_traffic.reservedAbove(id);

    for (const AgentId oid : a.yieldTo)
      for (const Footprint& f : m_traffic.claimed(oid))
        reserved.push_back(f);

    // In the way out of narrow ground one ranked below it holds: clear of
    // all that one claims too.
    if (a.waitFrom && !m_traffic.ranksAbove(a.waitFrom, id) &&
        m_traffic.holdsZone(a.waitFrom))
      for (const Footprint& f : m_traffic.claimed(a.waitFrom))
        reserved.push_back(f);

    const float margin = m_traffic.margin() + m_settings.waitRoom;
    // Shared, as the test is copied with its ask.
    ask.goalTest = [reserved = std::make_shared<const std::vector<Footprint>>(
                        std::move(reserved)),
                    margin,
                    kind = a.kind,
                    spec = std::make_shared<const AgentSpec>(a.spec),
                    noWait = m_traffic.noWait()](Pose2 p)
    {
      // Asked for every pose a search grows, on its worker: the boxes go in
      // a list each worker keeps.
      thread_local std::vector<Footprint> feet;
      feet.clear();
      kind->footprintInto(*spec, p, 0.0f, feet);
      return !inNoWait(feet, noWait) &&
             !footprintsMeet(feet, *reserved, margin);
    };
    ask.nodeBudget = m_settings.waitSpotBudget;
    ask.budgetCap = m_settings.waitSpotCap;
  }
  else
  {
    // A search left at its budget cap grows on in the world it began in;
    // anything else starts over in the world as it is now, under a new key.
    // A goal test can't be compared, so a search with one is never kept.
    if (!grow)
    {
      a.searchKey = a.goalTest ? 0 : m_nextSearch++;
      a.searchWorld = planWorld(id, a.avoid);
    }

    ask.world = a.searchWorld;
    ask.goals = a.goals;
    ask.goalTest = a.goalTest;
    ask.mode = a.goals.empty() ? 0 : a.goals.front().mode;
    ask.nodeBudget = m_settings.nodeBudget;
    ask.budgetCap = m_settings.budgetCap;
    ask.mostDoublings = m_settings.mostDoublings;
    ask.keep = a.keep;
    ask.requester = id;
    ask.resumeKey = a.searchKey;
    ask.step = m_step;
  }

  a.jobFor = a.want;
  a.want = AgentWant::None;
  ++a.counters.plans;

  if (a.forTraffic)
    ++a.counters.replans;

  a.forTraffic = false;
  // Asked standing: needed now.
  a.job = start(id,
                a,
                std::move(ask),
                a.jobFor == AgentWant::WaitSpot ? "wait spot" : "trip",
                PlanScheduler::Deadline(),
                false);
}

void Fleet::take(AgentId id, NavAgentState& a, const AgentPlan& plan)
{
  if (plan.path)
    a.startIn = plan.startIn;

  const bool usable = plan.path && plan.path->length() > m_settings.shortestWay;
  const bool found = usable && (a.jobFor == AgentWant::WaitSpot ||
                                plan.state == PlanState::Found);
  // No way round that one's way: the first way after all. It waits where
  // it's held, clear of them, or it's in the way and goes to a wait spot.
  const auto takeFirst = [&]
  {
    const AgentPlan first = std::move(*a.firstTry);
    a.firstTry.reset();
    // Checked: not again.
    a.avoided = m_settings.avoidTries + 1;
    take(id, a, first);
  };

  if (a.firstTry && !found)
  {
    takeFirst();
    return;
  }

  if (found && a.avoided <= m_settings.avoidTries)
    switch (planRound(id, a, plan))
    {
    case Round::Clear:
      break;
    case Round::Again:
      return;
    case Round::Held:
      if (a.firstTry)
      {
        takeFirst();
        return;
      }

      break;
    }

  if (a.jobFor == AgentWant::WaitSpot)
  {
    // No wait spot, or it's as clear as it gets where it stands: it can't
    // get out of the way; a static obstacle the others plan round.
    if (!usable)
    {
      // It stands where it is: if the other then stands for it, a deadlock
      // the next one in it breaks; nobody able to, it's stuck then.
      a.toWaitSpot = false;

      if (!a.yieldTo.empty())
        LOG_INFO("Navigation: " + nameOf(id) +
                 " found no wait spot clear of the others' ways (" + plan.why +
                 "): the next one yields");

      a.yieldTo.clear();
      a.deferTo.clear();
      a.yieldFailed = true;
      return;
    }

    if (!a.yieldTo.empty())
    {
      const Pose2 to = plan.path->samples.back().pose;
      char text[160];
      std::snprintf(text,
                    sizeof(text),
                    " to a wait spot at (%.1f, %.1f), %.1f m",
                    to.position.x,
                    to.position.y,
                    plan.path->length());
      LOG_INFO("Navigation: " + nameOf(id) + text +
               ", clear of the others' ways (breaking a deadlock)");
    }

    follow(a, plan.path, std::abs(a.speed()));
    a.pathMap = plan.map;
    a.toWaitSpot = true;
    avoidNone(a);
    return;
  }

  if (plan.state == PlanState::Blocked)
  {
    a.blockers = plan.blockers;
    a.onTrip = false;

    if (a.standing())
    {
      a.blocked = true;
      event(AgentEvent::Kind::Blocked, id, a.request, 0, a.blockers);
    }
    else
      a.blockedAtEnd = true;

    return;
  }

  if (plan.state == PlanState::Found && !usable)
  {
    // There already.
    a.arrived = true;
    event(AgentEvent::Kind::Arrived, id, a.request);
    return;
  }

  if (plan.state != PlanState::Found)
  {
    // Out of its cap short of its goal: the clear way so far, a partial leg,
    // is never driven; its search is grown on, standing, while it may grow.
    if (plan.mayGrow)
    {
      a.growSearch = true;
      ask(id, a, AgentWant::Trip);
      return;
    }

    LOG_WARN("Navigation: " + nameOf(id) +
             " found no way to its goal within its search budget (" + plan.why +
             "): standing");
    event(AgentEvent::Kind::GaveUp, id, a.request);
    return;
  }

  if (plan.stats.laneMetres > 0.0f)
    LOG_INFO("Navigation: " + nameOf(id) + " goes by the lanes for " +
             std::to_string(std::lround(plan.stats.laneMetres)) + " of its " +
             std::to_string(std::lround(plan.path->length())) + " m");
  else if (plan.stats.lanesFailed)
    LOG_INFO("Navigation: " + nameOf(id) +
             " goes off the lanes, though they're quicker: no way found onto, "
             "between or off them");

  follow(a, plan.path, std::abs(a.speed()));
  a.pathMap = plan.map;
  a.onTrip = true;
  avoidNone(a);
}

} // namespace sfs::nav
