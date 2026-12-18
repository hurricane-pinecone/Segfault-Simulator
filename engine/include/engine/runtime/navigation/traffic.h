#pragma once

#include "engine/core/ecs/registry.h"
#include "engine/runtime/navigation/agentId.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/trafficState.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <cstddef>
#include <functional>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace sfs::nav
{

/**
 * Whether the middle or a corner of any of `boxes` is in a place where
 * nothing may stop and wait.
 * @param boxes the body
 * @param noWait where nothing may wait; empty for nowhere
 * @return true when the body would wait somewhere it mustn't
 */
bool inNoWait(std::span<const Footprint> boxes,
              const std::function<bool(glm::vec2)>& noWait);

/**
 * Multi-agent traffic for any kind of agent, the textbook way: prioritised
 * planning with a space-time reservation table, as AGV and mining fleets run
 * it after Erdmann & Lozano-Perez 1987 and Silver 2005.
 *
 * - **Fixed priorities.** Agents are ranked by their priority, which their
 *   game sets on NavAgentComponent, then by id: one total order, never
 *   negotiated per meeting, so a pair never swap who goes first.
 * - **Reservations.** In that order, each agent reserves the ground its body
 *   sweeps along its path, per time window of its speed profile, from where
 *   it is to where it will stand; its body includes its stopping stretch.
 *   A lower agent keeps out of every higher reservation: where its way meets
 *   one in space and time it stands at the last point of its path where its
 *   body is clear of the higher agents' reservations, each one's whole way on
 *   included, and that isn't a no-wait place by CostLayer::noWait. With
 *   nowhere clear on its path, or standing in the way of a higher agent
 *   that stands for its body, it is `inTheWay`: its fleet plans it to a
 *   wait spot clear of reservedAbove().
 * - **Zones.** Narrow places, where two agents can't pass, are mutexes:
 *   TrafficClaim::zones, found from the statics, contended once an agent's
 * claim comes into their ground. They go by the same ranks as reservations: an
 *   agent's narrow stretch is granted, all of it at once, unless another
 *   holds ground it overlaps and either ranks above it or is committed to
 *   that ground, being in it or unable to stop short of it; one ranked below
 *   that holds it uncommitted gives it up. Nobody enters ground another
 *   holds until it has left it. One waiting for it stands at the last point
 *   short of it clear of all the holder's ground, its way out included, and
 *   of no-wait places; already in the holder's way with nowhere clear, it is
 *   `inTheWay`. Never hold-and-wait: a stretch it isn't in yet is given up
 *   while it stands short of it for another's reservation, body or zone.
 *   One in a narrow place a higher agent waits for goes first: that one's
 *   reservation doesn't hold it, only its body does, and then it is
 *   `inTheWay` itself unless that one is moving off already, being in the
 *   way and able to go with TrafficClaim::cantMoveOff unset.
 * - **Permanent reservations.** An agent marked solid, with nothing to do,
 *   parked or stuck, is a static obstacle: a path into it is planned again
 *   round it with Why::Solid, never waited on. It holds no narrow ground,
 *   even where it stands in a narrow place: a yield must have a way out, and
 *   one standing for good never leaves, so only its body holds the others.
 *
 * Each sample of a claim carries its bounds, so two claims' samples are
 * tested box by box only where their bounds come close: a sample-level broad
 * phase, as in any collision pipeline.
 *
 * Nobody drives on into another's body, whatever its rank: Why::Body. An
 * agent standing short of another's body reserves only up to there, so one
 * already in front of it, crossing its way, carries on through. Another's
 * stopping stretch holds those coming into it; one already in it whose way
 * leads on away from the one behind is held only by where that one is now,
 * and the one behind stands short of its body.
 *
 * - **Getting out of the way.** A lower agent already in a higher one's
 *   way, its body in the ground that one claims as planned, that is on its
 *   way out of it, moving or leaving it for a wait spot, is never held there
 *   by that one's reservation: standing there it would only be in its way.
 *   It goes on out, and the higher one stands short of its way out where
 *   they'd meet in time, by wayOut(), as it stands for a body.
 * - **Easing off.** A lower agent whose stop is short of a crossing that
 *   the higher one will have cleared in time, its reservation there ending
 *   with nothing standing in it, slows to arrive just as it clears by
 *   TrafficSchedule::easeTo instead of braking to a stand at its stop; it still
 *   never passes the stop while the crossing is reserved.
 * - **Deadlocks.** Who stands waiting for whom is a wait-for graph in which
 *   each agent waits on at most one, by waitsOn(); a cycle in it, by
 *   cycles(), is a deadlock nobody leaves by waiting. Fleet breaks it.
 */
class Traffic
{
public:
  /** How traffic gives way, the same for every agent. */
  struct Settings
  {
    /**
     * Metres short of its stop an agent stands there for traffic, rather than
     * just slowing.
     */
    float atStop = 0.5f;
    /**
     * m/s: easing off slower than this, a walking pace, an agent just stands
     * at its stop and waits.
     */
    float easeLeast = 1.0f;
    /** Metres agents on the move keep from each other. */
    float margin = 0.3f;
    /** Seconds either side of a meeting that still count. */
    float timeSlack = 1.0f;
  };

  /**
   * A wait-for graph: whom each agent waits on, as (waiter, waited on) pairs
   * sorted by waiter, each waiter once.
   */
  using WaitGraph = std::vector<std::pair<AgentId, AgentId>>;

  /**
   * Where crossing() finds a way planned for an agent would first be held
   * standing in another's way: its sample, and whose way.
   */
  struct Crossing
  {
    /** The sample it's held at; -1 for nowhere. */
    int at = -1;
    /** Whose way holds it there. */
    AgentId by = 0;
  };

  /**
   * Traffic over a registry's agents with the default settings.
   * @param registry the registry the agents' entities are in
   */
  explicit Traffic(Registry& registry);

  /**
   * Traffic over a registry's agents: each one's claim, schedule and held
   * ground are its NavTrafficState, on its entity.
   * @param registry the registry the agents' entities are in
   * @param settings how it gives way
   */
  Traffic(Registry& registry, Settings settings);
  /**
   * The body `id` claims this frame: where it is and, moving, its stopping
   * stretch to where it will have come to a stand braking now.
   * @param id The agent.
   * @return Its claimed body; empty for an agent with no claim.
   */
  std::span<const Footprint> bodyOf(AgentId id) const;
  /**
   * The claim `id` gives this frame, to be filled in place before schedule():
   * where it is and what it claims. Its buffers are kept from frame to frame,
   * so filling it again allocates nothing once they've grown. A new id joins,
   * its NavTrafficState put on its entity, which must be alive.
   * @param id The agent.
   * @return Its claim, as it was last filled.
   */
  TrafficClaim& claim(AgentId id);
  /**
   * All the ground it claims: its body, its next seconds and its way on to
   * wayReach; one yielding to it in a deadlock waits clear of it.
   * @param id The agent.
   * @return Its claimed ground; empty for an agent with no claim.
   */
  std::vector<Footprint> claimed(AgentId id) const;
  /**
   * A way planned for `id`, checked as schedule() will check it against every
   * agent ranked above it, each one's reservation as planned: its body, all
   * its next seconds and its way on, not cut short where it stands for now,
   * or up to its stop for one standing for another's body, zone or
   * reservation. It finds the first sample that meets one with no place
   * before it clear of them all to stand and wait in, where it would be held
   * in their way. Ground it's on its way out of by wayOut() doesn't hold it.
   * One with a clear place to wait short of the meeting isn't crossing: it
   * waits there. That place may be anywhere on its way short of the meeting
   * for a trip, with `onTheWay` set, or only where it starts for a way to a
   * wait spot, as it's off to wait clear of them.
   * @param id The agent.
   * @param way The way planned for it, as it will claim it: its body where
   *   it starts, its samples along all of it with their times from now, and
   *   leaving and leavingAll as it will claim them. Its samples' bounds are
   *   written.
   * @param onTheWay Whether it may wait anywhere short of a meeting.
   * @return Where it's first held in another's way; `at` is -1 for nowhere.
   */
  Crossing crossing(AgentId id, TrafficClaim& way, bool onTheWay = true);
  /**
   * The cycles of a wait-for graph in which each agent waits on at most one,
   * each once, its members in waiting order from the lowest id: deadlocks.
   * It allocates only for the cycles it finds.
   * @param waitsOn Whom each agent waits on, sorted by waiter; 0 for nobody.
   * @return The cycles, in the order of their lowest ids.
   */
  static std::vector<std::vector<AgentId>> cycles(const WaitGraph& waitsOn);
  /**
   * Whether `id` is an agent here.
   * @param id The agent.
   * @return True once claim() has made its claim, till remove().
   */
  inline bool has(AgentId id) const { return stateOf(id) != nullptr; }
  /**
   * The narrow ground every agent but `id` holds, never to be entered,
   * leaving out each held stretch its body `in` is in already, as it goes
   * out through that.
   * @param id The agent.
   * @param in Its body.
   * @return The held ground it must keep out of.
   */
  std::vector<Footprint>
  heldBesides(AgentId id, const std::vector<Footprint>& in = {}) const;
  /**
   * Whether `id` holds a narrow place.
   * @param id The agent.
   * @return True while it's granted narrow ground or still in it.
   */
  bool holdsZone(AgentId id) const;
  /**
   * The gap agents on the move keep from each other.
   * @return Metres.
   */
  inline float margin() const { return m_settings.margin; }
  /**
   * Where nothing may stop and wait, as setNoWait() gave it. Planner workers
   * call copies of it, several at once.
   * @return Whether a point is such a place; empty: nowhere.
   */
  const std::function<bool(glm::vec2)>& noWait() const { return m_noWait; }
  /**
   * Whether `a` ranks above `b`, going first: by priority, then by id.
   * @param a One agent.
   * @param b The other.
   * @return True when `a` goes first; an agent ranks above one not here.
   */
  bool ranksAbove(AgentId a, AgentId b) const;
  /**
   * Forgets an agent: its claim, schedule and the ground it holds.
   * @param id The agent.
   */
  void remove(AgentId id);
  /**
   * Everything an agent must stand clear of while it waits at a wait spot:
   * the body and all the way on of every agent ranked above it, its next
   * seconds and on to wayReach past where it stands for now, and the narrow
   * ground others hold.
   * @param id The agent.
   * @return The ground its wait spot keeps clear of.
   */
  std::vector<Footprint> reservedAbove(AgentId id) const;
  /**
   * Works out every agent's schedule from the claims made with claim(), in
   * rank order, granting the narrow places as it goes. Called once a frame,
   * after every agent's claim is filled. Its scratch is kept, so it allocates
   * nothing once that has grown.
   */
  void schedule();
  /**
   * What `id` is to do this frame, from the last schedule().
   * @param id The agent.
   * @return Its schedule; on its way for an agent not here.
   */
  TrafficSchedule scheduleOf(AgentId id) const;
  /**
   * Sets where nothing may stop and wait, as CostLayer::noWait says. Wait
   * spots are judged by it on the planner's worker threads, several at once,
   * so it must be safe to call from any thread at the same time and must
   * answer the same while it's set.
   * @param noWait Whether a point is such a place; empty: nowhere.
   */
  void setNoWait(std::function<bool(glm::vec2)> noWait)
  {
    m_noWait = std::move(noWait);
  }
  /**
   * Whom it stands waiting for, held still short of their reservation, the
   * narrow place they hold or their body: its edge in the wait-for graph.
   * @param id The agent.
   * @return The one it waits on; 0 for nobody, when it's on its way or only
   *   slowing.
   */
  AgentId waitsOn(AgentId id) const;

private:
  /** One ranked above, as crossing() checks a way against it. */
  struct Above
  {
    /** Its traffic state. */
    const NavTrafficState* agent = nullptr;
    /** Whether only where it is now holds the way, by inStretchAhead(). */
    bool hereOnly = false;
    /** The agent. */
    AgentId id = 0;
    /** How many of the way's samples take it out of its way, by wayOut(). */
    std::size_t out = 0;
  };

  /** Where a lower agent's way first meets a higher reservation. */
  struct Meeting
  {
    /** Whose; 0 for nobody's. */
    AgentId by = 0;
    /** The first of its samples that meets it. */
    std::size_t first = 0;
  };

  /** A lower agent on its way out of a higher one's way, this schedule(). */
  struct WayOut
  {
    /**
     * Whether it comes before `o`, by lower then higher.
     * @param o The other.
     * @return True when it sorts first.
     */
    bool operator<(const WayOut& o) const
    {
      return lower != o.lower ? lower < o.lower : higher < o.higher;
    }

    /** The higher one. */
    AgentId higher = 0;
    /** The lower one. */
    AgentId lower = 0;
    /** How many of the lower one's samples take it out, by wayOut(). */
    std::size_t samples = 0;
  };

  /**
   * Its rows: every agent's entity and traffic state, in id order.
   * @return the shared query list
   */
  inline auto agents() const { return m_registry.query<NavTrafficState>(); }

  /**
   * The margin others keep off an agent's body: one standing still, or a
   * static obstacle, is passed as close as its exact boxes allow, as
   * planners keep clear of it already.
   * @param c its claim
   * @return metres
   */
  float bodyMargin(const TrafficClaim& c) const;

  /**
   * Seconds till every higher reservation its way meets from `first` on is
   * clear.
   * @param id the agent
   * @param c its claim
   * @param first its first sample that meets one
   * @param above those ranked above it
   * @return seconds; infinity when one will stand there, or meets it past
   *   its next seconds
   */
  float clearIn(AgentId id,
                const TrafficClaim& c,
                std::size_t first,
                const std::vector<AgentId>& above) const;

  /**
   * Whether boxes are clear of every higher reservation and of narrow ground
   * others hold, `meeting`'s way on included.
   * @param id the agent
   * @param boxes where it would stand
   * @param meeting the one whose reservation it stands for
   * @return true when it may stand there
   */
  bool clearOfAbove(AgentId id,
                    const std::vector<Footprint>& boxes,
                    AgentId meeting) const;

  /**
   * Whether two agents are paired by NavPairedWith, either way round.
   * @param a one agent
   * @param b the other
   * @return true when paired
   */
  bool cooperating(AgentId a, AgentId b) const;

  /**
   * Whether `c`, standing still touching `o`'s body, its way started in that
   * touch, is let off that body for its escape reach from its start.
   * @param c the one getting out
   * @param o the one it touches
   * @return true when it's let off
   */
  bool escaping(const TrafficClaim& c, const TrafficClaim& o) const;

  /**
   * Where `c`'s way first meets the reservation of one ranked above it.
   * @param id the agent
   * @param c its claim
   * @param above those ranked above it
   * @return the meeting; `by` 0 for none
   */
  Meeting firstMeeting(AgentId id,
                       const TrafficClaim& c,
                       const std::vector<AgentId>& above) const;

  /**
   * Holds an area of narrow ground, after those held already.
   * @param held the ground held
   * @param area the area's boxes
   * @param from its start in metres along the agent's path
   */
  static void
  hold(HeldGround& held, std::span<const Footprint> area, float from);

  /**
   * Grants an agent the narrow stretches it comes to that nobody keeps, and
   * keeps those it's still in.
   * @param id the agent
   * @param a its traffic state
   */
  void holdZones(AgentId id, NavTrafficState& a);

  /**
   * Whether `boxes` come into the ground `h` claims as planned, its body,
   * all its next seconds and its way on, within the traffic margin.
   * @param boxes the body
   * @param h the claim
   * @return true when they do
   */
  bool inGround(std::span<const Footprint> boxes, const TrafficClaim& h) const;

  /**
   * Whether `c` is already in `o`'s stopping stretch, its way leading on
   * away from `o`: the one in front, with `o` closing on it from behind.
   * @param c The one that may be in the stretch.
   * @param o The one whose stopping stretch it may be in.
   * @return True when only where `o` is now holds `c`, not its stretch.
   */
  bool inStretchAhead(const TrafficClaim& c, const TrafficClaim& o) const;

  /**
   * Whether a sample meets `h`'s reservation as it stands, up to its stop.
   * @param s the sample
   * @param h the one reserving
   * @param body whether its body counts
   * @param hereOnly whether only where it is now counts, not its stretch
   * @return true when they meet in space and time
   */
  bool meets(const TrafficSample& s,
             const NavTrafficState& h,
             bool body = true,
             bool hereOnly = false) const;

  /**
   * Whether a sample meets `h`'s reservation as planned: its body, its next
   * seconds and its way on from when they end.
   * @param s the sample
   * @param h the claim
   * @param hereOnly as for meets()
   * @return true when they meet in space and time
   */
  bool meetsPlanned(const TrafficSample& s,
                    const TrafficClaim& h,
                    bool hereOnly = false) const;

  /**
   * Whether a sample meets a reservation up to `upTo` metres along its path:
   * the core of meets() and meetsPlanned().
   * @param s the sample
   * @param c the claim reserving
   * @param upTo metres along its path it reserves to
   * @param body whether its body counts
   * @param hereOnly whether only where it is now counts, not its stretch
   * @return true when they meet in space and time
   */
  bool meetsUpTo(const TrafficSample& s,
                 const TrafficClaim& c,
                 float upTo,
                 bool body,
                 bool hereOnly) const;

  /**
   * Gives up a held area, keeping the others in order.
   * @param held the ground held
   * @param i the area
   */
  static void release(HeldGround& held, std::size_t i);

  /**
   * Never hold-and-wait: gives up the narrow ground it isn't in yet beyond
   * where it stands, to be granted again once it can go on to it.
   * @param a its traffic state
   * @param stopAt metres along its path it stands at
   */
  static void releaseShort(NavTrafficState& a, float stopAt);

  /**
   * Works out one agent's schedule against the others, those ranked above it
   * scheduled already.
   * @param id the agent
   * @param a its traffic state
   * @param above those ranked above it
   */
  void scheduleOne(AgentId id,
                   NavTrafficState& a,
                   const std::vector<AgentId>& above);

  /**
   * Where an agent stands short of its sample `i`: the sample before it, or
   * where it is.
   * @param c its claim
   * @param i the sample
   * @return metres along its path
   */
  static float standBefore(const TrafficClaim& c, std::size_t i);

  /**
   * Whether it stands in the way of one ranked above that waits for it: it
   * must move off, or each waits on the other. Its schedule names that one.
   * @param id the agent
   * @param c its claim
   * @param above those ranked above it
   * @param out its schedule so far
   * @return true when it must move off
   */
  bool standsInHigherWay(AgentId id,
                         const TrafficClaim& c,
                         const std::vector<AgentId>& above,
                         TrafficSchedule& out) const;

  /**
   * An agent's traffic state.
   * @param id the agent
   * @return its state, or null for an id that isn't an agent here
   */
  const NavTrafficState* stateOf(AgentId id) const;

  /** stateOf(), to write. */
  NavTrafficState* stateOf(AgentId id);

  /**
   * Stands it short of another's body on its way.
   * @param c its claim
   * @param oid the other
   * @param o the other's claim
   * @param out its schedule so far
   */
  void stopForBody(const TrafficClaim& c,
                   AgentId oid,
                   const TrafficClaim& o,
                   TrafficSchedule& out) const;

  /**
   * Stands it short of the first higher reservation its way meets, at the
   * last point clear of them all.
   * @param id the agent
   * @param c its claim
   * @param m where its way meets it
   * @param out its schedule so far
   * @return true when nowhere on its way is clear, not even where it is
   */
  bool stopForReserved(AgentId id,
                       const TrafficClaim& c,
                       const Meeting& m,
                       TrafficSchedule& out) const;

  /**
   * Stands it short of a lower one's way out of its way, where they'd meet in
   * time.
   * @param id the agent
   * @param c its claim
   * @param oid the lower one
   * @param o its claim
   * @param out its schedule so far
   */
  void stopForWayOut(AgentId id,
                     const TrafficClaim& c,
                     AgentId oid,
                     const TrafficClaim& o,
                     TrafficSchedule& out) const;

  /**
   * Stands it short of the narrow ground another holds.
   * @param c its claim
   * @param oid the holder
   * @param o the holder's traffic state
   * @param out its schedule so far
   * @return true when it's in the holder's way with nowhere clear short of it
   */
  bool stopForZones(const TrafficClaim& c,
                    AgentId oid,
                    const NavTrafficState& o,
                    TrafficSchedule& out) const;

  /**
   * Takes a stop into a schedule when it comes first.
   * @param out the schedule
   * @param why why it would stand
   * @param s metres along its path
   * @param by whom for
   */
  static void
  takeStop(TrafficSchedule& out, TrafficSchedule::Why why, float s, AgentId by);

  /**
   * Whether `h` stands for `id`'s body or for the narrow place it holds.
   * @param h the one that may wait
   * @param id the one it may wait for
   * @return true when it does
   */
  static bool waitsFor(const NavTrafficState& h, AgentId id);

  /**
   * Where `c` waits for narrow ground `h` holds, its way first coming into
   * that ground at its sample `i`: the last point short of it where its
   * body is clear of all the ground `h` claims, its way out included, and
   * that isn't a no-wait place.
   * @param c The one waiting.
   * @param i Its first sample in the held ground.
   * @param h The holder.
   * @return Metres along its path; none where nowhere short of it is clear.
   */
  std::optional<float> waitShortOf(const TrafficClaim& c,
                                   std::size_t i,
                                   const TrafficClaim& h) const;

  /**
   * With its body in `h`'s ground and moving on its way out of it, how many
   * of its next seconds' samples from its first take it out, through the
   * first clear of it; leaving it for a wait spot, through the last of its
   * way there that's in it.
   * @param c the lower one's claim
   * @param hid the higher one
   * @param h its claim
   * @return the samples; 0 when it's not in it or not on its way out
   */
  std::size_t
  wayOut(const TrafficClaim& c, AgentId hid, const TrafficClaim& h) const;

  /**
   * This schedule()'s wayOut() of `lower` out of `higher`'s way.
   * @param lower The lower agent.
   * @param higher The higher agent.
   * @return Its samples on its way out; 0 for none.
   */
  std::size_t wayOutOf(AgentId lower, AgentId higher) const;

  /**
   * How a reason to stand ranks, at the same stop: a static obstacle first.
   * @param why the reason
   * @return its rank, higher first
   */
  static int whyRank(TrafficSchedule::Why why);

  /**
   * Whether two samples' time windows meet, the time slack either side.
   * @param a one sample
   * @param b the other
   * @return true when they overlap in time
   */
  bool windowsMeet(const TrafficSample& a, const TrafficSample& b) const;

  /** schedule()'s scratch: the agents scheduled so far, ranked above. */
  std::vector<AgentId> m_above;
  /** schedule()'s scratch: each agent's ground's bounds, in rank order. */
  std::vector<Rect> m_bounds;
  /** crossing()'s scratch: those ranked above the agent checked. */
  std::vector<Above> m_crossing;
  /** holdZones()' scratch: the narrow ground being held, swapped in. */
  HeldGround m_heldScratch;
  /** What claim() hands back for an id with no living entity. */
  TrafficClaim m_lostClaim;
  /** Where nothing may stop and wait; empty for nowhere. */
  std::function<bool(glm::vec2)> m_noWait;
  /** schedule()'s scratch: every agent, in rank order. */
  std::vector<AgentId> m_order;
  /** The agents' registry. */
  Registry& m_registry;
  /** How it gives way. */
  Settings m_settings;
  /**
   * This schedule()'s wayOut() of each lower and higher pair met, sorted by
   * lower then higher; none for a pair with no way out.
   */
  std::vector<WayOut> m_wayOut;
};

} // namespace sfs::nav
