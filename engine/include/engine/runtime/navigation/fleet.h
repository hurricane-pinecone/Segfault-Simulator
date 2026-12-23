#pragma once

#include "engine/core/ecs/registry.h"
#include "engine/runtime/navigation/agentEvent.h"
#include "engine/runtime/navigation/agentId.h"
#include "engine/runtime/navigation/agentKind.h"
#include "engine/runtime/navigation/agentState.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planningState.h"
#include "engine/runtime/navigation/planScheduler.h"
#include "engine/runtime/navigation/traffic.h"
#include "engine/runtime/navigation/trafficState.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace sfs::nav
{

/**
 * Every agent of a scene, planning and moving together: the part of
 * NavigationSystem that drives its agents' components, so tools and tests
 * drive it over a registry of their own. Each agent is an entity with a
 * NavAgentComponent, whose priority and speed cap the fleet reads live, and
 * a NavAgentState, which add() puts on it and the fleet alone writes. Each
 * agent is planned by its kind, from its PlanningState's kinds, on the planning
 * scheduler it's given, or in update() when it's given none, the same every
 * run, and drives its path with its kind's follower.
 *
 * Traffic is textbook prioritised planning, done by Traffic. Each frame every
 * agent claims its way, then in rank order, priority first and id next,
 * reserves it in space and time. A lower agent stands where it's clear of the
 * higher reservations and waits for the narrow places, the zones, another
 * holds. One standing in a higher one's way with nowhere clear on its path is
 * planned to a wait spot clear of them, then planned on or handed back to its
 * game. An agent that is solid() is a static obstacle: it's in every plan, and
 * any path into it is planned again round it. An agent is solid when it has
 * nothing to do, when it has stood for parkedAfter seconds not for traffic but
 * for a stop its game made, or when it's stuck with no wait spot.
 *
 * Deadlocks: who stands waiting for whom is a wait-for graph, its edges from
 * Traffic::waitsOn(). A cycle in it, each member held still by the next for
 * deadlockAfter seconds, is a deadlock, as is a chain ending in an agent that
 * stands with no path and isn't moving off for parkedAfter seconds. The lowest
 * ranked member yields: it's planned to a wait spot clear of every other
 * member's claimed ground, their bodies solids on the way there. When it has no
 * wait spot, or is held on its way to it, the next lowest yields instead, one
 * at a time and never two at once. When nobody can, the lowest is stuck, a
 * solid the others plan round. Each deadlock is logged with who, where, why and
 * how long they stood, and with how and when it broke.
 *
 * Only a finished plan is driven, never the clear way so far that a search
 * hands over out of budget: the agent stands, Planning, till its plan is in,
 * and a search that ends short of its goal at its budget cap is grown, asked
 * again with its resume key (PlanAsk::resumeKey) while it may grow.
 * "Blocked" is only reported when proven. A moving agent's next way can be
 * planned ahead with planAhead() from where its path ends, needed by when it
 * gets there.
 */
class Fleet
{
public:
  /** Something that happened to an agent, taken with takeEvents(). */
  struct Event
  {
    /** The agent it happened to. */
    AgentId agent = 0;
    /** For Blocked, what blocks it. */
    std::vector<Hit> blockers;
    /** What happened. */
    AgentEvent::Kind kind = AgentEvent::Kind::Arrived;
    /**
     * For Yielding, Resumed and NeedsPlan, the agent it stands or gave way
     * for; 0 for none.
     */
    AgentId other = 0;
    /** The goal request it happened under, as requestGoal() returned it. */
    uint64_t request = 0;
  };

  /** How the fleet plans and claims, the same for every agent. */
  struct Settings
  {
    /**
     * Times a way an agent plans on its own is planned again round a higher
     * one's way it would be held standing in, before it drives its first way.
     */
    int avoidTries = 2;
    /** The most search nodes a plan is ever given, however often it's searched
     * again. */
    uint32_t budgetCap = 1u << 18;
    /** Metres between the samples of an agent's claim. */
    float claimEvery = 1.0f;
    /**
     * Metres between them where the stretch it's about to drive, its stopping
     * stretch and claimEvery on, bends: between two samples on a curve its
     * corners swing out by about this squared over eight times the radius,
     * and that has to stay under CONTACT_TOLERANCE.
     */
    float claimEveryNear = 0.2f;
    /** Seconds ahead an agent claims its way, and at least through its stopping
     * stretch. */
    float claimSeconds = 8.0f;
    /** Seconds either side of when a claimed sample is passed: the window it's
     * claimed for. */
    float claimWindow = 0.5f;
    /** Seconds every member of a wait-for cycle has stood held before it's a
     * deadlock and is broken. */
    float deadlockAfter = 1.0f;
    /** The most seconds one that gave way in a deadlock ranks below those it
     * gave way to. */
    float deferAtMost = 60.0f;
    /**
     * Seconds a deadlock nobody could get out of is logged once for, while the
     * same ones form it.
     */
    double hopelessFor = 120.0;
    /**
     * Times a trip's search, out of its budget cap short of its goal, is grown
     * by asking again, its cap doubling each time (PlanAsk::mostDoublings).
     * Then it gives up (AgentEvent::Kind::GaveUp).
     */
    uint32_t mostDoublings = 0;
    /** Search nodes a plan is first given. */
    uint32_t nodeBudget = 20000;
    /** Seconds an agent stands still, not for traffic but for a stop its game
     * made, before it's a solid. */
    float parkedAfter = 2.0f;
    /**
     * A waiter and the one it waits on have both stood this many times
     * parkedAfter before the one waited on counts as parked for good.
     */
    float parkedForGood = 2.0f;
    /**
     * Metres between the poses of a moving agent's way checked again where
     * the costmap changed under it since it was planned.
     */
    float recheckEvery = 0.25f;
    /**
     * Seconds the hold an agent waits for must have been gone before it
     * counts as resumed (Resumed): the hysteresis that keeps a reservation
     * flickering at its edge, as the one it waits for leaves, from sending
     * Yielding and Resumed again and again.
     */
    float resumeAfter = 1.0f;
    /**
     * How near a way handed back must end to the last one handed back, in
     * metres, to count as the same way.
     */
    float sameEndDistance = 0.1f;
    /** The same in heading, in radians. */
    float sameEndHeading = 0.05f;
    /** The same in length, in metres. */
    float sameLength = 0.25f;
    /** The shortest path, in metres, a plan's way counts as one. */
    float shortestWay = 0.05f;
    /**
     * Metres a wait spot keeps beyond Traffic's margin: it waits clear, not on
     * the edge of the other's way.
     */
    float waitRoom = 0.25f;
    /** Search nodes a wait spot's plan is first given. */
    uint32_t waitSpotBudget = 20000;
    /** The most search nodes a wait spot's plan is ever given. */
    uint32_t waitSpotCap = 200000;
    /**
     * Metres of its way an agent claims past its next claimSeconds: a lower
     * agent that meets it waits clear of that much, and its zones are found
     * that far ahead.
     */
    float wayReach = 80.0f;
  };

  /** Deadlocks found and broken, for diagnostics and tests. */
  struct DeadlockStats
  {
    /** Deadlocks broken. */
    int broken = 0;
    /** Deadlocks found. */
    int found = 0;
    /** The longest from a deadlock's members beginning to stand to it being
     * broken, in seconds. */
    float longest = 0.0f;
  };

  /**
   * A fleet with the default settings, planning in update().
   * @param registry the registry its agents' entities are in
   */
  explicit Fleet(Registry& registry);

  /**
   * A fleet.
   * @param registry the registry its agents' entities are in
   * @param settings how it plans and claims
   * @param scheduler where its plans run; null plans them in update(),
   * deterministically
   * @param state the scene's planning state, its agent kinds among it, which
   *   every World it plans in carries; null for one of its own with the
   *   vehicle kind
   */
  Fleet(Registry& registry,
        Settings settings,
        std::shared_ptr<PlanScheduler> scheduler = nullptr,
        std::shared_ptr<PlanningState> state = nullptr);

  Fleet(const Fleet&) = delete;

  ~Fleet();

  Fleet& operator=(const Fleet&) = delete;

  /**
   * Adds an agent, standing.
   * @param id its id
   * @param spec what it is
   * @param pose where it stands
   * @param hitch its trailer's angle
   * @return false if there's no agent kind of the spec's name
   */
  bool add(AgentId id, AgentSpec spec, Pose2 pose, float hitch = 0.0f);

  /**
   * Its look-ahead plan once it's finished, taken once.
   * @param id the agent
   * @return the plan, or none while it's on its way or when none was asked
   */
  std::optional<AgentPlan> ahead(AgentId id);

  /**
   * Has an agent's plans wait for a costmap build, as one that has just hitched
   * a trailer, still a solid in the costmap there is, does.
   * @param id the agent
   * @param build the build, as worldBuilt() will number it
   */
  void awaitWorld(AgentId id, uint64_t build);

  /**
   * Stops it and forgets its goal.
   * @param id the agent
   */
  void cancel(AgentId id);

  /**
   * Deadlocks found and broken so far.
   * @return the stats
   */
  inline DeadlockStats deadlockStats() const { return m_deadlockStats; }

  /**
   * Takes the wheel back from a driver given it with takeWheel(): it stands
   * where it is, with nothing to do.
   * @param id the agent
   */
  void handBack(AgentId id);

  /**
   * Whether it's an agent of the fleet.
   * @param id the id
   * @return whether it was added and not removed
   */
  inline bool has(AgentId id) const { return stateOf(id) != nullptr; }

  /**
   * What its log lines call it: its entity's NameComponent name, else
   * "agent <id>".
   * @param id the agent, in the fleet or not
   * @return its name
   */
  std::string nameOf(AgentId id) const;

  /**
   * Puts it somewhere, standing; its plan, if any, is dropped.
   * @param id the agent
   * @param pose where it stands
   * @param hitch its trailer's angle
   */
  void place(AgentId id, Pose2 pose, float hitch = 0.0f);

  /**
   * Plans its next way ahead, from where its current path ends, needed by when
   * it gets there: its speed profile's game seconds left, which the scheduler
   * turns into real time at the game's pace. It's a look-ahead job, shed first
   * under load, one at a time per agent: a new one replaces the last. With no
   * path it's planned from where it stands, needed now.
   * @param id the agent
   * @param ask the plan; its from and hitch are set to the path's last sample,
   * and an empty world is the fleet's, as planNow() takes it
   * @return false if there's no such agent
   */
  bool planAhead(AgentId id, PlanAsk ask);

  /**
   * Plans right now on this thread, for a game's own checks.
   * @param id the agent
   * @param ask the plan; an empty world is the fleet's, with every solid agent
   * but this one as solids
   * @return the plan
   */
  AgentPlan planNow(AgentId id, PlanAsk ask) const;

  /**
   * Removes an agent, cancelling its plans.
   * @param id the agent
   */
  void remove(AgentId id);

  /**
   * Sends it to a goal; the last request counts.
   * @param id the agent
   * @param goal where to
   * @return the request's number, as its events carry it
   */
  uint64_t requestGoal(AgentId id, AgentGoal goal);

  /**
   * Sends it to the nearest of several goals, or anywhere `goalTest` accepts.
   * @param id the agent
   * @param goals where to
   * @param goalTest any pose it accepts as a goal too; empty for none
   * @return the request's number, as its events carry it
   */
  uint64_t requestGoals(AgentId id,
                        std::vector<AgentGoal> goals,
                        std::function<bool(Pose2)> goalTest = {});

  /**
   * The controls a driver last gave it, while driven by hand after
   * takeWheel().
   * @param id the agent
   * @param controls the controls
   */
  void setControls(AgentId id, const Controls& controls);

  /**
   * Its trailer's angle while nothing here moves it, with no path and not
   * driven by hand: as whoever swung the towed thing left it, hitched or put
   * down. Its footprint, a plan or a hand drive from where it stands start from
   * it.
   * @param id the agent
   * @param hitch the angle, in radians
   */
  void setHitch(AgentId id, float hitch);

  /**
   * Drives a path made elsewhere, such as a patrol route, claimed as any other.
   * Handed over on the move, a path going on in the gear it moves in is driven
   * on at its speed, never stopping for the hand-over; one setting off the
   * other way starts from a stand.
   * @param id the agent
   * @param path the path, starting where the agent is
   */
  void setPath(AgentId id, std::shared_ptr<const AgentPath> path);

  /**
   * Its game is planning its next path, a setPath() to come: it's about to
   * move, so it's never a static obstacle meanwhile, not solid() whatever it
   * stood for. Otherwise two agents standing side by side, each planning its
   * way off, would each be a solid in the other's plan and be searched on for
   * ever.
   * @param id the agent
   * @param planning whether its game is planning
   */
  void setPlanning(AgentId id, bool planning);

  /**
   * Changes what it is, keeping where it stands; ignored when there's no agent
   * kind of the spec's name.
   * @param id the agent
   * @param spec what it is now
   */
  void setSpec(AgentId id, AgentSpec spec);

  /**
   * How the fleet plans and claims.
   * @return the settings it was made with
   */
  inline const Settings& settings() const { return m_settings; }

  /**
   * Sets what plans from now on plan in, when the costmap changes.
   * @param world the new world; its state is the fleet's own, whatever it's
   *   given
   */
  void setWorld(World world);

  /**
   * Whether it's a static obstacle in others' plans: it has nothing to do, has
   * stood parkedAfter not for traffic, or is stuck with no wait spot, judged
   * by its NavAgentComponent's speed cap as it is now. It's the one test every
   * planner world takes, the fleet's own and a game's.
   * @param id the agent
   * @return whether it's a static obstacle
   */
  bool solid(AgentId id) const;

  /**
   * THE stand-here check of an agent over the world as it stands now, to ask
   * on any thread: the scene's solids and, with StandAsk::others, every
   * other agent that won't move, as its plans see them, checked by its
   * kind's own check (AgentKind::standHit()).
   * @param id the agent
   * @param ask its trailer's angle, mode, spec and what's left out
   * @return the check; for no such agent, one that finds every pose clear
   */
  StandCheck standCheck(AgentId id, StandAsk ask) const;

  /**
   * What an agent touches standing at a pose, as standCheck() would find now.
   * @param id the agent
   * @param pose where it would stand
   * @param ask its trailer's angle, mode, spec and what's left out
   * @return what it touches; nothing when it stands clear, or there's no
   *   such agent
   */
  std::optional<Hit>
  standHit(AgentId id, Pose2 pose, const StandAsk& ask) const;

  /**
   * Takes the events since the last call, swapping buffers with `out`, so
   * taking them every frame allocates nothing once the buffers have grown.
   * @param out filled with the events, in the order they happened; what it
   *   held is dropped
   */
  void takeEvents(std::vector<Event>& out);

  /**
   * A driver, such as a player, takes the wheel: its goal and path are dropped,
   * and each update it's moved by the controls setControls() last gave, by
   * its kind's own motion from its spec and no faster than its speed cap, till
   * handBack() stands it where it is. Meanwhile it's solid to every other
   * agent's plans, since where it goes next is anyone's guess.
   * @param id the agent
   * @return false if its kind can't be driven by hand
   */
  bool takeWheel(AgentId id);

  /**
   * The traffic of every agent: claims, reservations and zones.
   * @return the traffic
   */
  inline const Traffic& traffic() const { return m_traffic; }

  /**
   * Takes the plans that are in, claims every agent's way, gives right of way
   * and moves every agent on.
   * @param deltaTime seconds since the last update
   * @param step the engine's step count (`time().step()`), which the searches
   *   it leaves at their budget caps are kept from (PlanAsk::step)
   */
  void update(double deltaTime, uint64_t step = 0);

  /**
   * What plans plan in.
   * @return the world last set
   */
  inline const World& world() const { return m_world; }

  /**
   * Lets the plans go that waited for a costmap build, once setWorld() has
   * given it.
   * @param build the last build given
   */
  void worldBuilt(uint64_t build);

  /**
   * The world an agent's plans and checks see: the scene's, with the other
   * agents that won't move in its overlay when `ask` wants them, but those
   * it leaves out. Colliders it leaves out are NavigationSystem's to leave
   * out of the costmap, which it owns.
   * @param id the agent
   * @param ask whether the other agents count, and the agents left out
   * @return the world
   */
  World worldFor(AgentId id, const WorldAsk& ask) const;

private:
  /** A cycle in waiting order, or a chain, standing deadlocked. */
  struct Deadlock
  {
    /** Its members, and those queued behind them. */
    std::vector<AgentId> members;
    /** When its members began standing. */
    double since = 0.0;
    /** The one that gave way to break it; 0 for none yet. */
    AgentId yielder = 0;
  };

  /**
   * Whether a way it planned on its own, a wait spot's or a trip's, would hold
   * it standing in the way of one ranked above it, as Traffic::crossing()
   * finds: if so it's planned again round that one's way, Again, up to
   * Settings::avoidTries times, and after that it's Held and drives its first
   * way.
   */
  enum class Round
  {
    Clear,
    Again,
    Held,
  };

  /**
   * Its rows: every agent's entity and state, in id order.
   * @return the shared query list
   */
  inline auto agents() const { return m_registry.query<NavAgentState>(); }

  /**
   * Asks for a plan of `want`'s kind, dropping any on the way.
   * @param id the agent
   * @param a its state
   * @param want what it's to plan
   */
  void ask(AgentId id, NavAgentState& a, AgentWant want);

  /** Drops the ground its way was last planned round. */
  static void avoidNone(NavAgentState& a);

  /**
   * Whether a path bends enough at a sample for a corner to swing out by more
   * than CONTACT_TOLERANCE between two samples claimEvery apart.
   * @param p the path's samples
   * @param k the sample
   * @return whether it does; false at the first
   */
  bool bends(std::span<const AgentPath::Sample> p, std::size_t k) const;

  /**
   * Brakes it to a stand by `stopAt` at its own rate.
   * @param a the agent
   * @param dt seconds this frame
   * @param stopAt metres along its path it must stand by
   */
  static void brake(NavAgentState& a, float dt, float stopAt);

  /**
   * Finds the deadlocks in the wait-for graph and breaks those stood long
   * enough, one member giving way.
   * @param dt seconds this frame
   * @param waits who stands held by whom, sorted by waiter
   */
  void breakDeadlocks(float dt, const Traffic::WaitGraph& waits);

  /**
   * Whether it can move off to a wait spot when in another's way: it isn't
   * stuck, its last wait-spot search didn't fail, and it may move.
   */
  bool canMoveOff(AgentId id, const NavAgentState& a) const;

  /**
   * Fills its traffic claim for this frame: its body, the stretch it needs to
   * stand, and the ground its way covers ahead with when.
   * @param id the agent
   * @param a its state
   * @param dt seconds this frame
   */
  void claim(AgentId id, NavAgentState& a, float dt);

  /**
   * An agent's name and where it is, for logs.
   * @param id the agent
   * @return the description
   */
  std::string describe(AgentId id) const;

  /**
   * Moves it on for this frame as its schedule allows, and writes its status.
   * @param id the agent
   * @param a its state
   * @param dt seconds this frame
   */
  void drive(AgentId id, NavAgentState& a, float dt);

  /**
   * Drives it along its way for this frame at its caps, to its stop, and
   * handles reaching the way's end.
   */
  void
  driveOn(AgentId id, NavAgentState& a, const TrafficSchedule& sched, float dt);

  /**
   * Queues an event for takeEvents().
   * @param kind what happened
   * @param id the agent it happened to
   * @param request the order it was on
   * @param other the other agent it's about; 0 for none
   * @param blockers what blocks it, for Blocked
   */
  void event(AgentEvent::Kind kind,
             AgentId id,
             uint64_t request,
             AgentId other = 0,
             std::vector<Hit> blockers = {});

  /**
   * A plan job's plan once it's done.
   * @param scheduler the scheduler it runs on; null when it ran in place
   * @param job the job
   * @return its plan; none while it runs
   */
  static std::optional<AgentPlan> finished(PlanScheduler* scheduler,
                                           PlanJob& job);

  /**
   * Has it follow `path` from its start, at `speed` m/s already.
   * @param a the agent
   * @param path the path
   * @param speed its speed at the path's start
   */
  static void
  follow(NavAgentState& a, std::shared_ptr<const AgentPath> path, float speed);

  /**
   * The heights an agent's boxes take up, its towed body's included.
   * @param a the agent
   * @return its height band
   */
  static HeightBand heightsOf(const NavAgentState& a);

  /**
   * Its way touches a solid the costmap gained since it was planned
   * (recheck()): brakes to a stand, then is planned again, by its game for a
   * path its game gave (NeedsPlan).
   * @param id the agent
   * @param a its state
   * @param sched its schedule, where traffic has it stop
   * @param dt seconds this step
   */
  void meetChange(AgentId id,
                  NavAgentState& a,
                  const TrafficSchedule& sched,
                  float dt);

  /**
   * Meets a static obstacle on its way: brakes to a stand short of it, then
   * plans round it or hands it back to its game.
   */
  void meetSolid(AgentId id,
                 NavAgentState& a,
                 const TrafficSchedule& sched,
                 float dt);

  /** In a higher one's way with nowhere clear on its path: off to a wait spot.
   */
  void
  moveOff(AgentId id, NavAgentState& a, const TrafficSchedule& sched, float dt);

  /**
   * Adds the ground an agent on its way covers over its next claimSeconds.
   * @param a the agent, with a path to drive
   * @param out where its footprints are added
   */
  void nextInto(const NavAgentState& a, std::vector<Footprint>& out) const;

  /**
   * Keeps its record of who holds it up current: who it waits for, with the
   * news of it, a wait ending once its hold has stayed gone for
   * Settings::resumeAfter, and the meetings and deferrals that have ended.
   * @return whether it could move off to a wait spot, as its claim told
   * traffic this frame
   */
  bool noteHolds(AgentId id,
                 NavAgentState& a,
                 const TrafficSchedule& sched,
                 float dt);

  /**
   * Whether it's a static obstacle, as solid() says, judged by `speedCap` in
   * place of its own.
   */
  bool obstacle(const NavAgentState& a, float speedCap) const;

  /**
   * Whether a path's sample is on its claims' fixed grid: the first of its
   * `every` cell along the path, or the path's last, the same samples
   * whichever frame it's claimed in.
   * @param p the path's samples
   * @param k the sample
   * @param every metres each cell is long
   * @param last metres along to the sample last taken, below 0 before the
   *   first; set to k's when it's taken
   * @return whether k is taken
   */
  static bool onClaimGrid(std::span<const AgentPath::Sample> p,
                          std::size_t k,
                          float every,
                          float& last);

  /**
   * Whether it has stood still parkedAfter with no plan on the way, not for
   * traffic or held by its game with a speed cap of 0, whatever traffic says.
   * One standing for traffic moves on once the one above has passed: never a
   * solid for that.
   * @param a The agent.
   * @param speedCap The cap to judge it by, in place of its own.
   * @return Whether it's parked.
   */
  bool parked(const NavAgentState& a, float speedCap) const;

  /**
   * Whether a way it planned on its own would hold it standing in the way of
   * one ranked above it, and if so the ground to plan round.
   * @param id the agent
   * @param a its state
   * @param plan the way
   * @return whether to drive it, plan again or drive it held
   */
  Round planRound(AgentId id, NavAgentState& a, const AgentPlan& plan);

  /**
   * The world an agent plans in: the scene's, with the others that stand in
   * its way in its overlay (standsInWay()), each footprint a box at the
   * heights the agent takes up (heightsOf()), stood on the costmap's ground.
   * @param except the agent planning
   * @param more ground to keep off too, at the planning agent's own heights
   * @param ignore the agents left out besides it
   * @param moving whether the others on the move are in it too, where they are
   *   and over their next claimSeconds
   * @return the world
   */
  World planWorld(AgentId except,
                  const std::vector<Footprint>& more,
                  std::span<const uint64_t> ignore = {},
                  bool moving = false) const;

  /**
   * Takes its finished plans and asks for those it wants.
   * @param id the agent
   * @param a its state
   */
  void poll(AgentId id, NavAgentState& a);

  /**
   * Its rank's first key, from its NavAgentComponent: higher goes first.
   * @param id the agent
   * @return its priority; 0 with no component
   */
  int priorityOf(AgentId id) const;

  /** Reached its way's end: on from a wait spot, blocked or arrived. */
  void reachEnd(AgentId id, NavAgentState& a);

  /**
   * Checks a moving agent's way again where the costmap changed under it
   * since it was known clear: every Settings::recheckEvery metres of what's
   * left of it whose footprint a change met, by its kind's stand-here check
   * over the scene's solids. Touching, it's planned again: by the fleet from
   * a stand, or, its path being its game's, by its game (NeedsPlan), once.
   * @param a the agent's state
   */
  void recheck(NavAgentState& a);

  /**
   * Empties a claim to be filled again, its samples' and zones' box buffers
   * kept among the spare ones.
   * @param c The claim.
   */
  void recycle(TrafficClaim& c);

  /**
   * Breaks a chain deadlock: `waiter` waits on `end`, which stands for good.
   * @param d the deadlock
   * @param waiter the last one waiting
   * @param end the one it waits on
   * @param group the chain's members
   */
  void resolveChain(Deadlock& d,
                    AgentId waiter,
                    AgentId end,
                    const std::vector<AgentId>& group);

  /**
   * Breaks a cycle deadlock: its lowest ranked member that can gives way.
   * @param d the deadlock
   * @param cycle the cycle, in waiting order
   * @param group its members and those queued behind them
   */
  void resolveCycle(Deadlock& d,
                    const std::vector<AgentId>& cycle,
                    const std::vector<AgentId>& group);

  /**
   * The cap on its speed, from its NavAgentComponent.
   * @param id the agent
   * @return m/s, never below 0; infinity with no component
   */
  float speedCapOf(AgentId id) const;

  /** Stands it where it is, its path dropped. */
  static void stand(NavAgentState& a);

  /**
   * Whether another agent's plans keep off it, as a solid: an obstacle(), or
   * one that has stood parkedAfter while its game plans its way, which
   * nothing moves off till that plan is in.
   * @param a the agent
   * @param speedCap the cap to judge it by, in place of its own
   * @return whether it stands in the way of plans
   */
  bool standsInWay(const NavAgentState& a, float speedCap) const;

  /** Wanting a plan: stands first, then plans from there. */
  void standToPlan(AgentId id,
                   NavAgentState& a,
                   const TrafficSchedule& sched,
                   float dt);

  /**
   * Starts planning for it: on the scheduler, or in place with none.
   * @param id the agent
   * @param a its state
   * @param ask what to plan
   * @param what what it's for, for the scheduler's logs
   * @param deadline when it's wanted by
   * @param lookAhead whether it's a look-ahead plan
   * @return the job
   */
  std::shared_ptr<PlanJob> start(AgentId id,
                                 const NavAgentState& a,
                                 PlanAsk ask,
                                 const char* what,
                                 PlanScheduler::Deadline deadline,
                                 bool lookAhead);

  /**
   * Its state.
   * @param id the agent
   * @return its state, or null for an id that isn't an agent
   */
  NavAgentState* stateOf(AgentId id);

  /** stateOf(), read-only. */
  const NavAgentState* stateOf(AgentId id) const;

  /**
   * What it's doing, from its state.
   * @param a the agent
   * @return its status
   */
  static AgentStatus statusOf(const NavAgentState& a);

  /**
   * Starts the plan it wants, from where it stands.
   * @param id the agent
   * @param a its state
   */
  void submit(AgentId id, NavAgentState& a);

  /**
   * Takes a finished plan: drives it, plans again round a higher one's way,
   * or reports it blocked.
   * @param id the agent
   * @param a its state
   * @param plan the plan
   */
  void take(AgentId id, NavAgentState& a, const AgentPlan& plan);

  /**
   * A box buffer to fill, a spare one when there is one.
   * @return An empty buffer.
   */
  std::vector<Footprint> takeSpare();

  /**
   * Has it give way to a deadlock's other members, to a wait spot clear of
   * their ways.
   * @param id the agent
   * @param a its state
   * @param members the others
   * @return whether it can
   */
  bool
  yieldFor(AgentId id, NavAgentState& a, const std::vector<AgentId>& members);

  /**
   * Adds its narrow stretches from `s` on to wayReach to `out`, each with the
   * ground its body covers along it.
   * @param a The agent.
   * @param s Metres along its path it is.
   * @param from Its path's sample it's on.
   * @param out The claim's zones, empty.
   */
  void zones(NavAgentState& a,
             float s,
             std::size_t from,
             std::vector<TrafficZone>& out);

  /** Simulated seconds updated. */
  double m_clock = 0.0;
  /**
   * The deadlocks standing now. A deadlock is several agents' together, so
   * the fleet keeps them, not any one agent.
   */
  std::vector<Deadlock> m_deadlocks;
  /** Counts of the deadlocks found and how they were broken. */
  DeadlockStats m_deadlockStats;
  /** Events since the last takeEvents(). */
  std::vector<Event> m_events;
  /**
   * Deadlocks nobody in them could get out of, each its members sorted, and
   * when that was logged: logged once, not each time the same one forms again.
   */
  std::vector<std::pair<std::vector<AgentId>, double>> m_hopeless;
  /** The next order's request number. */
  uint64_t m_nextRequest = 1;
  /** The next resume key a trip's search is asked with. */
  uint64_t m_nextSearch = 1;
  /** recheck()'s scratch: an agent's boxes at one pose of its way. */
  std::vector<Footprint> m_recheckFeet;
  /** The agents' registry. */
  Registry& m_registry;
  /** Where plans run; null to plan in update(). */
  std::shared_ptr<PlanScheduler> m_scheduler;
  /** How it plans, claims and breaks deadlocks. */
  Settings m_settings;
  /** The engine's step count, as update() was last given it. */
  uint64_t m_step = 0;
  /** The scene's planning state, its agent kinds among it. */
  std::shared_ptr<PlanningState> m_state;
  /**
   * Box buffers off the claims of earlier frames, to fill again: claims
   * allocate nothing once these have grown.
   */
  std::vector<std::vector<Footprint>> m_spareBoxes;
  /** Who goes first where ways meet. */
  Traffic m_traffic;
  /** update()'s scratch: the wait-for graph, sorted by waiter. */
  Traffic::WaitGraph m_waits;
  /** The scene's world its agents plan in. */
  World m_world;
};

} // namespace sfs::nav
