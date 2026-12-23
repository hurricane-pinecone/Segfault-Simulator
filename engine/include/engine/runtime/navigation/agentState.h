#pragma once

#include "engine/runtime/navigation/agentId.h"
#include "engine/runtime/navigation/agentKind.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planScheduler.h"
#include "engine/runtime/navigation/trafficState.h"

#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace sfs::nav
{

/** What an agent is doing, as its game reads it. */
enum class AgentStatus
{
  /** Nothing asked of it. */
  Idle,
  /** Standing while its plan is on the way. */
  Planning,
  /** Driving its path. */
  Moving,
  /**
   * Standing for a higher reservation or a zone, or giving way: sent to a
   * wait spot, or held there by the body of the one it gives way to.
   */
  Yielding,
  /** At its goal. */
  Arrived,
  /** Proven to have no way to its goal. */
  Blocked,
};

/**
 * An agent status as the debug views word it.
 * @param status the status
 * @return its words, such as "giving way"
 */
const char* toString(AgentStatus status);

/** What an agent did, for diagnostics and tests. */
struct AgentCounters
{
  /** Times it yielded to break a deadlock. */
  int deadlockYields = 0;
  /** The fastest it was stood from in a hard stop, in m/s. */
  float hardestStop = 0.0f;
  /**
   * Stops it couldn't brake for, being told too late, as
   * AgentMotion::Step::hardStopFrom counts them.
   */
  int hardStops = 0;
  /** Seconds it stood for traffic, for any reason. */
  float heldSeconds = 0.0f;
  /** Plans asked for. */
  int plans = 0;
  /** Of its plans, those asked for traffic: wait spots and ways round solids.
   */
  int replans = 0;
  /** Plans round a static obstacle on its way. */
  int roundSolid = 0;
  /** Times it was sent to a wait spot, standing in a higher one's way. */
  int waitSpots = 0;
};

/** What an agent's fleet plans it for. */
enum class AgentWant
{
  /** Nothing. */
  None,
  /** Its goal, from where it stands. */
  Trip,
  /** Off the reservations ranked above it. */
  WaitSpot,
};

/**
 * One plan on its way for an agent: its scheduler job, or the finished plan
 * once it's collected or was planned at once.
 */
struct PlanJob
{
  /** Its job on the planning scheduler; 0 for one planned at once. */
  PlanScheduler::JobId id = 0;
  /** The finished plan; none while it's on the way. */
  std::optional<AgentPlan> plan;
};

} // namespace sfs::nav

namespace sfs
{

/**
 * An agent's state as its fleet (nav::Fleet) drives it: its spec and motion,
 * what it's asked and its part in traffic's ranks. Hidden runtime state on
 * the agent's entity, added and written only by its fleet; anything may read
 * it, through the read-only helpers for what its motion holds.
 */
struct NavAgentState
{
  /**
   * How far along its path it is.
   * @return metres from the path's start; 0 with no path
   */
  inline float along() const { return hasPath() ? motion->s() : 0.0f; }

  /**
   * The curvature it's driving.
   * @return 1/m, left positive; 0 when it isn't moving
   */
  inline float curvature() const
  {
    return moved() ? motion->curvature() : 0.0f;
  }

  /**
   * Its boxes where it is now, its towed body's included.
   * @return the boxes
   */
  std::vector<nav::Footprint> footprint() const;

  /**
   * Driving a path its game made, with no goal of its own to plan.
   * @return true when it has no goals or goal test
   */
  inline bool gameLed() const { return goals.empty() && !goalTest; }

  /**
   * Whether a driver has the wheel, given it with Fleet::takeWheel().
   * @return true when it's driven by hand
   */
  inline bool handDriven() const { return motion->handDriven(); }

  /**
   * Whether it has a path to drive: two samples or more.
   * @return true when it has
   */
  inline bool hasPath() const
  {
    return motion->path() && motion->path()->samples.size() >= 2;
  }

  /**
   * Its towed body's angle on its hitch now.
   * @return radians, 0 for none
   */
  inline float hitchNow() const { return moved() ? motion->hitch() : hitch; }

  /**
   * Whether its motion has it: on a path, or driven by hand with none.
   * @return true when its motion says where it is
   */
  inline bool moved() const { return hasPath() || motion->handDriven(); }

  /**
   * The path it drives.
   * @return the path, or null with none
   */
  inline const nav::AgentPath* path() const
  {
    return hasPath() ? motion->path() : nullptr;
  }

  /**
   * Its speed now, in m/s along its heading; less than 0 backing.
   * @return its speed, 0 standing
   */
  inline float speed() const { return moved() ? motion->speed() : 0.0f; }

  /**
   * Whether it stands: no path to drive, or at its end.
   * @return true standing
   */
  inline bool standing() const { return !hasPath() || done; }

  /**
   * Whether it has nothing to do: standing, with no plan on the way of its
   * own or its game's, and not stood for its game to plan it again.
   * @return true still
   */
  inline bool still() const
  {
    return standing() && want == nav::AgentWant::None && !job && !replanning &&
           !toWaitSpot && !gamePlanning;
  }

  /**
   * Where the body it tows is now.
   * @return its pose, or none when it tows nothing
   */
  std::optional<nav::Pose2> towedPose() const;

  /**
   * Where it is now.
   * @return its reference point's pose
   */
  inline nav::Pose2 where() const { return moved() ? motion->pose() : pose; }

  /** Its look-ahead plan, from planAhead(). */
  std::shared_ptr<nav::PlanJob> aheadJob;
  /** Its trip reached its goal. */
  bool arrived = false;
  /**
   * Its way is planned again round these: the ground of those ranked above
   * it that its last plan would have held it standing in, by planRound().
   */
  std::vector<nav::Footprint> avoid;
  /** How often its way has been planned again round others' ground. */
  int avoided = 0;
  /** Proven unable to reach its goal. */
  bool blocked = false;
  /** Proven blocked while still driving: it is blocked once it stands. */
  bool blockedAtEnd = false;
  /** What it was last found blocked by. */
  std::vector<nav::Hit> blockers;
  /** What it has done, counted for diagnostics. */
  nav::AgentCounters counters;
  /**
   * Gave way in a deadlock: ranked below these till it's on its way free of
   * them, so they go through first and never stand for it again at once.
   */
  std::vector<nav::AgentId> deferTo;
  /** Seconds it has ranked below those it gave way to. */
  float deferredFor = 0.0f;
  /** At its path's end, or with none. */
  bool done = true;
  /** A trip's first plan, kept in case planning it round others fails. */
  std::optional<nav::AgentPlan> firstTry;
  /** Whether the plan it wants is for traffic. */
  bool forTraffic = false;
  /** Its game is planning its next path, by setPlanning(). */
  bool gamePlanning = false;
  /** A goal region, besides `goals`. */
  std::function<bool(nav::Pose2)> goalTest;
  /** The goals it plans to; empty when its game leads it. */
  std::vector<nav::AgentGoal> goals;
  /**
   * Its next trip plan grows the last one's search, left at its budget cap,
   * instead of starting over.
   */
  bool growSearch = false;
  /** Its trailer's angle while it stands with no path. */
  float hitch = 0.0f;
  /**
   * Seconds the hold of the one it waits for (`waitingFor`) has been gone:
   * it has resumed once that's Fleet::Settings::resumeAfter.
   */
  float holdGoneFor = 0.0f;
  /** Its plan on the way. */
  std::shared_ptr<nav::PlanJob> job;
  /** What its plan on the way is for. */
  nav::AgentWant jobFor = nav::AgentWant::None;
  /**
   * What its kind keeps between its plans for the next to reuse
   * (nav::AgentKind::makeKeep()), handed to its trip plans; null for none.
   */
  std::shared_ptr<nav::PlanKeep> keep;
  /** Its agent kind. */
  std::shared_ptr<const nav::AgentKind> kind;
  /** What drives it along its path. */
  std::unique_ptr<nav::AgentMotion> motion;
  /**
   * Its narrow stretches, in metres along its path, for the path `narrowsOf`.
   */
  std::vector<std::pair<float, float>> narrows;
  /** The pathId `narrows` were found for. */
  uint64_t narrowsOf = 0;
  /** Its path ends at its goal. */
  bool onTrip = false;
  /**
   * Counts the paths it's been handed, so that what's kept about one path is
   * known stale on the next.
   */
  uint64_t pathId = 0;
  /**
   * The costmap its path is known clear over: the one it was planned over,
   * then each later one whose changes left what's left of its way clear
   * (Fleet::recheck()). Null for none known.
   */
  std::shared_ptr<const nav::CostmapSnapshot> pathMap;
  /** Where it stands with no path. */
  nav::Pose2 pose;
  /** Stood for its game to plan it again. */
  bool replanning = false;
  /** The game's request it's working on, named in its events. */
  uint64_t request = 0;
  /**
   * Its last trip plan's resume key (PlanAsk::resumeKey): the search it left
   * at its budget cap is grown when it's asked again with it.
   */
  uint64_t searchKey = 0;
  /** The world its last trip was planned in, planned in again as it grows. */
  nav::World searchWorld;
  /**
   * The way last handed back for running into a static obstacle: whose, and
   * where that way went. The same way back from its game for the same one
   * isn't handed back again, as planned again it would come back the same.
   */
  nav::AgentId solidBy = 0;
  /** Where that way ended. */
  nav::Pose2 solidEnd;
  /** Standing short of that obstacle, logged once. */
  bool solidHeld = false;
  /** That way's length in metres; below 0 for none. */
  float solidLength = -1.0f;
  /** Its spec, as planned and driven. */
  nav::AgentSpec spec;
  /** Seconds it has stood still. */
  float standingFor = 0.0f;
  /**
   * The shapes, with their depths, its last plan's way out of a touch was
   * held to where it started, handed on to its next plan from where it
   * stands; null when that plan started clear.
   */
  std::shared_ptr<const std::vector<nav::Overlap>> startIn;
  /** What it is doing, as its game reads it. */
  nav::AgentStatus status = nav::AgentStatus::Idle;
  /** Where it was last told to stand, in metres along its path. */
  float stopAt = std::numeric_limits<float>::infinity();
  /** In a higher one's way with no wait spot: a solid. */
  bool stuck = false;
  /** Driving to a wait spot, or planning it. */
  bool toWaitSpot = false;
  /**
   * A plan of its found its goal needs its towed body backed, which the
   * planner doesn't do yet: logged once.
   */
  bool towedReversingLogged = false;
  /** Whose way it went to a wait spot off. */
  nav::AgentId waitFrom = 0;
  /**
   * The costmap build its next plan waits for, by Fleet::awaitWorld(): what it
   * has just taken on is still a solid in the one there is. 0 for none.
   */
  uint64_t worldAwaited = 0;
  /** Seconds it has stood held by another, by Traffic::waitsOn(). */
  float waitedFor = 0.0f;
  /** Whose reservation or zone it stands for. */
  nav::AgentId waitingFor = 0;
  /** A plan it wants once it stands. */
  nav::AgentWant want = nav::AgentWant::None;
  /**
   * Its way was found touching a solid the costmap gained after it was
   * planned (Fleet::recheck()): it brakes to a stand, then it's planned
   * again, by its game for a path its game gave.
   */
  bool wayTouched = false;
  /** What it last stood for. */
  nav::TrafficSchedule::Why why = nav::TrafficSchedule::Why::None;
  /**
   * No wait spot was found, or it was held on its way to one: the next one
   * is tried.
   */
  bool yieldFailed = false;
  /**
   * Yielding to break a deadlock: the others whose claimed ground its wait
   * spot is clear of.
   */
  std::vector<nav::AgentId> yieldTo;
};

} // namespace sfs
