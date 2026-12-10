#pragma once

#include "engine/runtime/navigation/agentKind.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planScheduler.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/navigation/traffic.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace sfs::nav
{

/** The speed in m/s below which an agent counts as standing, one value for the
 * engine and its games alike. */
constexpr float STILL = 0.01f;

/**
 * Every agent of a scene, planning and moving together: the part of
 * NavigationSystem that knows nothing of entities, so tools and tests drive it
 * directly. Each agent is planned by its kind from AgentKinds on the planning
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
 * and one that ends short of its goal is searched again with a bigger budget.
 * "Blocked" is only reported when proven. A moving agent's next way can be
 * planned ahead with planAhead() from where its path ends, needed by when it
 * gets there.
 */
class Fleet
{
public:
  /** An agent's id, the game's own: NavigationSystem uses the entity's id. */
  using AgentId = uint64_t;

  /** What an agent is doing. */
  enum class State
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

  /** Something that happened to an agent, taken by its game with takeEvents().
   */
  struct Event
  {
    /** What happened. */
    enum class Kind
    {
      /** It came to its goal. */
      Arrived,
      /** It was proven to have no way to its goal; `blockers` names what blocks
         it. */
      Blocked,
      /**
       * It began standing for `other`'s reservation or zone, or giving way to
       * it: sent to a wait spot off its way, then held by its body.
       */
      Yielding,
      /** It went on, no longer standing for `other`. */
      Resumed,
      /**
       * Its path was the game's, given with setPath(), and can't go on as it
       * was, because it went to a wait spot or a static obstacle is on it: the
       * game plans it again from where it stands.
       */
      NeedsPlan,
    };

    /** The agent it happened to. */
    AgentId agent = 0;
    /** For Blocked, what blocks it. */
    std::vector<Space::Hit> blockers;
    /** What happened. */
    Kind kind = Kind::Arrived;
    /** For Yielding, Resumed and NeedsPlan, the agent it stands or gave way
     * for; 0 for none. */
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
    uint32_t budgetCap = 1u << 20;
    /** Metres between the samples of an agent's claim. */
    float claimEvery = 1.0f;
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
     * A search out of its cap is tried again with twice the cap, up to this
     * many times the first.
     */
    float mostCapScale = 8.0f;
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

  /** What an agent did, for diagnostics and tests. */
  struct Counters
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

  /** A fleet with the default settings, planning in update(). */
  Fleet();

  /**
   * A fleet.
   * @param settings how it plans and claims
   * @param scheduler where its plans run; null plans them in update(),
   * deterministically
   */
  explicit Fleet(Settings settings,
                 std::shared_ptr<PlanScheduler> scheduler = nullptr);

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
   * How far along its path it is.
   * @param id the agent
   * @return metres from the path's start; 0 with no path
   */
  float along(AgentId id) const;

  /**
   * What blocks a Blocked agent.
   * @param id the agent
   * @return what its last proof found in the way
   */
  std::vector<Space::Hit> blockers(AgentId id) const;

  /**
   * Stops it and forgets its goal.
   * @param id the agent
   */
  void cancel(AgentId id);

  /**
   * Has a pair keep their own spacing, such as a vehicle loading another
   * alongside it, or stop doing so.
   * @param a one agent
   * @param b the other
   * @param on whether they cooperate
   */
  void cooperate(AgentId a, AgentId b, bool on);

  /**
   * What it did.
   * @param id the agent
   * @return its counters; all zero for an id that isn't an agent
   */
  Counters counters(AgentId id) const;

  /**
   * The curvature it's driving.
   * @param id the agent
   * @return 1/m, left positive; 0 when it isn't moving
   */
  float curvature(AgentId id) const;

  /**
   * Deadlocks found and broken so far.
   * @return the stats
   */
  inline DeadlockStats deadlockStats() const { return m_deadlockStats; }

  /**
   * Its boxes where it is now, its trailer's included.
   * @param id the agent
   * @return the boxes; none for an id that isn't an agent
   */
  std::vector<Footprint> footprint(AgentId id) const;

  /**
   * The goals it was last sent to.
   * @param id the agent
   * @return the goals; none for an id that isn't an agent
   */
  std::vector<AgentGoal> goals(AgentId id) const;

  /**
   * Takes the wheel back from a driver given it with takeWheel(): it stands
   * where it is, with nothing to do.
   * @param id the agent
   */
  void handBack(AgentId id);

  /**
   * Whether a driver has the wheel, given it with takeWheel().
   * @param id the agent
   * @return whether it's driven by hand
   */
  bool handDriven(AgentId id) const;

  /**
   * Whether it's an agent of the fleet.
   * @param id the id
   * @return whether it was added and not removed
   */
  inline bool has(AgentId id) const { return m_agents.contains(id); }

  /**
   * Its trailer's angle now.
   * @param id the agent
   * @return radians; 0 for an id that isn't an agent
   */
  float hitch(AgentId id) const;

  /**
   * Every agent.
   * @return their ids, in order
   */
  std::vector<AgentId> ids() const;

  /**
   * What its log lines call it: its namer's name (setNamer()), else
   * "agent <id>".
   * @param id the agent, in the fleet or not
   * @return its name
   */
  std::string nameOf(AgentId id) const;

  /**
   * The path it drives.
   * @param id the agent
   * @return the path, or null with none
   */
  const AgentPath* path(AgentId id) const;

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
   * Whether a look-ahead plan is on its way, or in and not yet taken.
   * @param id the agent
   * @return whether one is
   */
  bool planningAhead(AgentId id) const;

  /**
   * Plans right now on this thread, for a game's own checks.
   * @param id the agent
   * @param ask the plan; an empty world is the fleet's, with every solid agent
   * but this one as solids
   * @return the plan
   */
  AgentPlan planNow(AgentId id, PlanAsk ask) const;

  /**
   * Where it is now.
   * @param id the agent
   * @return its pose; the origin for an id that isn't an agent
   */
  Pose2 pose(AgentId id) const;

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
   * How agents are named in its log lines.
   * @param namer the name for an id (an empty name, or no namer: "agent
   *        <id>")
   */
  void setNamer(std::function<std::string(AgentId)> namer);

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
   * Its rank in traffic: a higher priority goes first.
   * @param id the agent
   * @param priority its priority
   */
  void setPriority(AgentId id, int priority);

  /**
   * Changes what it is, keeping where it stands; ignored when there's no agent
   * kind of the spec's name.
   * @param id the agent
   * @param spec what it is now
   */
  void setSpec(AgentId id, AgentSpec spec);

  /**
   * Has it drive no faster than this, a game's live limit such as a careful
   * pace through a crowd or a held pace.
   * @param id the agent
   * @param cap m/s; 0 stands it where it is, braking, and infinity is no limit
   */
  void setSpeedCap(AgentId id, float cap);

  /**
   * How the fleet plans and claims.
   * @return the settings it was made with
   */
  inline const Settings& settings() const { return m_settings; }

  /**
   * Sets what plans from now on plan in, when the statics change.
   * @param world the new world
   */
  void setWorld(World world);

  /**
   * Whether it's a static obstacle in others' plans: it has nothing to do, has
   * stood parkedAfter not for traffic, or is stuck with no wait spot. It's the
   * one test every planner world takes, the fleet's own and a game's.
   * @param id the agent
   * @return whether it's a static obstacle
   */
  bool solid(AgentId id) const;

  /**
   * solid(), as if its speed cap were `speedCap`, the one its game wrote since
   * the fleet last took it, changing nothing.
   * @param id the agent
   * @param speedCap the cap to judge it by
   * @return whether it's a static obstacle
   */
  bool solid(AgentId id, float speedCap) const;

  /**
   * What it is.
   * @param id the agent
   * @return its spec, or null for an id that isn't an agent
   */
  const AgentSpec* spec(AgentId id) const;

  /**
   * How fast it's going.
   * @param id the agent
   * @return m/s along its heading, less than 0 backing
   */
  float speed(AgentId id) const;

  /**
   * The speed cap it drives by, as setSpeedCap() last gave it.
   * @param id the agent
   * @return m/s; infinity for no cap, or an id that isn't an agent
   */
  float speedCap(AgentId id) const;

  /**
   * What it's doing.
   * @param id the agent
   * @return its state; Idle for an id that isn't an agent
   */
  State state(AgentId id) const;

  /**
   * Takes the events since the last call.
   * @return the events, in the order they happened
   */
  std::vector<Event> takeEvents();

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
   * Where the thing it tows is now.
   * @param id the agent
   * @return its pose, or none when it tows nothing or isn't an agent
   */
  std::optional<Pose2> towedPose(AgentId id) const;

  /**
   * The traffic of every agent: claims, reservations and zones.
   * @return the traffic
   */
  inline const Traffic& traffic() const { return m_traffic; }

  /**
   * Takes the plans that are in, claims every agent's way, gives right of way
   * and moves every agent on.
   * @param deltaTime seconds since the last update
   */
  void update(double deltaTime);

  /**
   * What plans plan in.
   * @return the world last set
   */
  inline const World& world() const { return m_world; }

private:
  struct Agent;
  struct Job;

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

  /** What it's planned for. */
  enum class Want
  {
    None,
    /** Its goal, from where it stands. */
    Trip,
    /** Off the reservations ranked above it. */
    WaitSpot,
  };

  void ask(AgentId id, Agent& a, Want want);
  void breakDeadlocks(float dt, const Traffic::WaitGraph& waits);
  void claim(AgentId id, Agent& a, float dt);
  std::string describe(AgentId id) const;
  void drive(AgentId id, Agent& a, float dt);
  void event(Event::Kind kind,
             AgentId id,
             uint64_t request,
             AgentId other = 0,
             std::vector<Space::Hit> blockers = {});
  static std::optional<AgentPlan> finished(PlanScheduler* scheduler, Job& job);
  /**
   * Whether it's a static obstacle, as solid() says, judged by `speedCap` in
   * place of its own.
   */
  bool obstacle(const Agent& a, float speedCap) const;
  /**
   * Whether it has stood still parkedAfter with no plan on the way, not for
   * traffic or held by its game with a speed cap of 0, whatever traffic says.
   * One standing for traffic moves on once the one above has passed: never a
   * solid for that.
   * @param a The agent.
   * @param speedCap The cap to judge it by, in place of its own.
   * @return Whether it's parked.
   */
  bool parked(const Agent& a, float speedCap) const;
  Round planRound(AgentId id, Agent& a, const AgentPlan& plan);
  World planWorld(AgentId except, const std::vector<Footprint>& more) const;
  void poll(AgentId id, Agent& a);
  /**
   * Empties a claim to be filled again, its samples' and zones' box buffers
   * kept among the spare ones.
   * @param c The claim.
   */
  void recycle(Traffic::Claim& c);
  void resolveChain(Deadlock& d,
                    AgentId waiter,
                    AgentId end,
                    const std::vector<AgentId>& group);
  void resolveCycle(Deadlock& d,
                    const std::vector<AgentId>& cycle,
                    const std::vector<AgentId>& group);
  bool standing(const Agent& a) const;
  std::shared_ptr<Job> start(AgentId id,
                             const Agent& a,
                             PlanAsk ask,
                             const char* what,
                             PlanScheduler::Deadline deadline,
                             bool lookAhead);
  bool still(const Agent& a) const;
  void submit(AgentId id, Agent& a);
  void take(AgentId id, Agent& a, const AgentPlan& plan);
  /**
   * A box buffer to fill, a spare one when there is one.
   * @return An empty buffer.
   */
  std::vector<Footprint> takeSpare();
  bool yieldFor(AgentId id, Agent& a, const std::vector<AgentId>& members);
  /**
   * Adds its narrow stretches from `s` on to wayReach to `out`, each with the
   * ground its body covers along it.
   * @param a The agent.
   * @param s Metres along its path it is.
   * @param from Its path's sample it's on.
   * @param out The claim's zones, empty.
   */
  void
  zones(Agent& a, float s, std::size_t from, std::vector<Traffic::Zone>& out);

  std::map<AgentId, std::unique_ptr<Agent>> m_agents;
  /** Simulated seconds updated. */
  double m_clock = 0.0;
  std::vector<Deadlock> m_deadlocks;
  DeadlockStats m_deadlockStats;
  std::vector<Event> m_events;
  /**
   * Deadlocks nobody in them could get out of, each its members sorted, and
   * when that was logged: logged once, not each time the same one forms again.
   */
  std::vector<std::pair<std::vector<AgentId>, double>> m_hopeless;
  std::function<std::string(AgentId)> m_namer;
  uint64_t m_nextRequest = 1;
  std::shared_ptr<PlanScheduler> m_scheduler;
  Settings m_settings;
  /**
   * Box buffers off the claims of earlier frames, to fill again: claims
   * allocate nothing once these have grown.
   */
  std::vector<std::vector<Footprint>> m_spareBoxes;
  Traffic m_traffic;
  /** update()'s scratch: the wait-for graph, sorted by waiter. */
  Traffic::WaitGraph m_waits;
  World m_world;
};

/**
 * An agent state as the debug views word it.
 * @param state the state
 * @return its words, such as "giving way"
 */
const char* toString(Fleet::State state);

} // namespace sfs::nav
