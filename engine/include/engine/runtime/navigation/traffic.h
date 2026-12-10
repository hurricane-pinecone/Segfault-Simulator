#pragma once

#include <glm/glm/ext/vector_float2.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <set>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sfs::nav
{

/** An upright box on the ground in 2D: its middle, half sizes and heading. */
struct Footprint
{
  /** Its middle. */
  glm::vec2 centre{0.0f};
  /** Half its length along its heading in x, and half its width in y. */
  glm::vec2 half{0.5f};
  /** Radians its length points along. */
  float heading = 0.0f;
};

/**
 * Whether any of `a` comes within `margin` of any of `b`.
 * @param a One body.
 * @param b The other.
 * @param margin Metres they keep apart.
 * @return True when they come that close.
 */
bool hits(std::span<const Footprint> a,
          std::span<const Footprint> b,
          float margin = 0.0f);

/**
 * Whether the middle or a corner of any of `boxes` is in a place where
 * nothing may stop and wait.
 * @param boxes The body.
 * @param noWait Where nothing may wait; empty for nowhere.
 * @return True when the body would wait somewhere it mustn't.
 */
bool inNoWait(std::span<const Footprint> boxes,
              const std::function<bool(glm::vec2)>& noWait);

/**
 * Whether two footprints come within `margin` of each other, the same either
 * way round.
 * @param a One footprint.
 * @param b The other.
 * @param margin Metres they keep apart.
 * @return True when they come that close.
 */
bool overlaps(const Footprint& a, const Footprint& b, float margin = 0.0f);

/**
 * Multi-agent traffic for any kind of agent, the textbook way: prioritised
 * planning with a space-time reservation table, as AGV and mining fleets run
 * it after Erdmann & Lozano-Perez 1987 and Silver 2005.
 *
 * - **Fixed priorities.** Agents are ranked by their priority, which comes
 *   from their task with a working machine first, then by id: one total
 *   order, never negotiated per meeting, so a pair never swap who goes first.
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
 *   Claim::zones, found from the statics, contended once an agent's claim
 *   comes into their ground. They go by the same ranks as reservations: an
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
 *   way and able to go with Claim::cantMoveOff unset.
 * - **Permanent reservations.** An agent marked solid, with nothing to do,
 *   parked or stuck, is a static obstacle: a path into it is planned again
 *   round it with Why::Solid, never waited on.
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
 *   Schedule::easeTo instead of braking to a stand at its stop; it still
 *   never passes the stop while the crossing is reserved.
 * - **Deadlocks.** Who stands waiting for whom is a wait-for graph in which
 *   each agent waits on at most one, by waitsOn(); a cycle in it, by
 *   cycles(), is a deadlock nobody leaves by waiting. Fleet breaks it.
 */
class Traffic
{
public:
  /** An agent's id, as its fleet gives it. */
  using AgentId = uint64_t;
  /**
   * A wait-for graph: whom each agent waits on, as (waiter, waited on) pairs
   * sorted by waiter, each waiter once.
   */
  using WaitGraph = std::vector<std::pair<AgentId, AgentId>>;

  /** One point of an agent's next seconds: where its body is, and when. */
  struct Sample
  {
    /** Its body there. */
    std::vector<Footprint> boxes;
    /** Seconds from now it gets there. */
    float enter = 0.0f;
    /** Seconds from now it's gone from there. */
    float exit = 0.0f;
    /** Metres along its path. */
    float s = 0.0f;
  };

  /** A narrow stretch of its way: two can't pass there. */
  struct Zone
  {
    /** The ground its body covers along it. */
    std::vector<Footprint> area;
    /** Where it starts, in metres along its path. */
    float from = 0.0f;
    /** Where it ends, in metres along its path. */
    float to = 0.0f;
  };

  /** What an agent claims this frame: where it is and the way it goes. */
  struct Claim
  {
    /**
     * The boxes of `body` where it is now.
     * @return Its first `here` boxes, or all of them when `here` is 0.
     */
    std::span<const Footprint> bodyHere() const
    {
      return {
          body.data(), here > 0 && here <= body.size() ? here : body.size()};
    }

    /**
     * The boxes of `body` past where it is now.
     * @return Its stopping stretch; empty when it stands.
     */
    std::span<const Footprint> stretch() const
    {
      return std::span<const Footprint>(body).subspan(bodyHere().size());
    }

    /** Its path's next seconds. */
    std::vector<Sample> ahead;
    /**
     * Where it is now and, moving, its stopping stretch too: the way it goes
     * on before it can stand, braking now. It's committed to all of it.
     */
    std::vector<Footprint> body;
    /**
     * It can't move off to a wait spot when in another's way: its fleet has
     * it stuck, its last wait-spot search failed, or it may not move. One
     * held by its body is then asked to move off itself.
     */
    bool cantMoveOff = false;
    /**
     * How many of `body`'s first boxes are where it is now, the rest being
     * its stopping stretch; 0 when all of them are.
     */
    std::size_t here = 0;
    /**
     * On its way to a wait spot off this one's way: the ground this one
     * holds doesn't stop it, as it's leaving. Bodies still do.
     */
    AgentId leaving = 0;
    /**
     * Breaking a deadlock on its way to a wait spot: nobody's held ground
     * stops it. Bodies still do.
     */
    bool leavingAll = false;
    /** Its rank's first key: higher goes first. */
    int priority = 0;
    /** How far along its path it is, in metres. */
    float s = 0.0f;
    /** A static obstacle by Fleet::solid(): permanent. */
    bool solid = false;
    /** It has no path to drive: its body is its claim. */
    bool standing = false;
    /**
     * Its body where its path starts while it stands still, and empty
     * otherwise: a way planned out of a touch there is let off that touch
     * over the planner's own let-off reach from its start, by escaping().
     */
    std::vector<Footprint> start;
    /**
     * Not moving, slower than the fleet's STILL: its body is passed at the
     * planners' own gap, as one standing is, since planners plan past it at
     * that gap.
     */
    bool still = false;
    /**
     * The rest of its way past `ahead`, untimed, its end included: what one
     * ranked lower stands clear of.
     */
    std::vector<Footprint> way;
    /** The narrow stretches on its way, in order. */
    std::vector<Zone> zones;
  };

  /** What an agent is to do this frame. */
  struct Schedule
  {
    /** Why it stands. */
    enum class Why
    {
      /** On its way. */
      None,
      /** It keeps out of a higher agent's reservation. */
      Reserved,
      /** A narrow place another holds. */
      Zone,
      /** Another's body is on its way. */
      Body,
      /** A static obstacle is on its way: plan round it. */
      Solid,
    };

    /** Whose reservation, zone, body or solid it stands for. */
    AgentId by = 0;
    /**
     * The speed in m/s it eases off to when Reserved with its stop short of
     * a crossing the higher ones will have cleared in time: it gets to its
     * stop as the crossing clears, never braking to a stand there. Infinity
     * when it doesn't ease off.
     */
    float easeTo = std::numeric_limits<float>::infinity();
    /**
     * Standing in the way of a higher agent, or of the holder of narrow
     * ground it waits for, with nowhere clear on its path: it goes to a wait
     * spot clear of reservedAbove().
     */
    bool inTheWay = false;
    /** Where it stands, in metres along its path. */
    float stopAt = std::numeric_limits<float>::infinity();
    /** Why it stands. */
    Why why = Why::None;
  };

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
   * The body `id` claims this frame: where it is and, moving, its stopping
   * stretch to where it will have come to a stand braking now.
   * @param id The agent.
   * @return Its claimed body; empty for an agent with no claim.
   */
  std::span<const Footprint> bodyOf(AgentId id) const;
  /**
   * The claim `id` gives this frame, to be filled in place before schedule():
   * where it is and what it claims. Its buffers are kept from frame to frame,
   * so filling it again allocates nothing once they've grown. A new id joins.
   * @param id The agent.
   * @return Its claim, as it was last filled.
   */
  Claim& claim(AgentId id) { return m_agents[id].claim; }
  /**
   * All the ground it claims: its body, its next seconds and its way on to
   * wayReach; one yielding to it in a deadlock waits clear of it.
   * @param id The agent.
   * @return Its claimed ground; empty for an agent with no claim.
   */
  std::vector<Footprint> claimed(AgentId id) const;
  /**
   * Marks a pair that keep their own spacing, such as one working alongside
   * another: neither holds the other up.
   * @param a One agent.
   * @param b The other.
   * @param on Whether they cooperate from now on.
   */
  void cooperate(AgentId a, AgentId b, bool on);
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
   *   leaving and leavingAll as it will claim them.
   * @param onTheWay Whether it may wait anywhere short of a meeting.
   * @return Where it's first held in another's way; `at` is -1 for nowhere.
   */
  Crossing crossing(AgentId id, const Claim& way, bool onTheWay = true) const;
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
  bool has(AgentId id) const { return m_agents.contains(id); }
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
  float margin() const { return m_margin; }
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
  Schedule scheduleOf(AgentId id) const;
  /**
   * Sets the gap agents on the move keep from each other.
   * @param metres The gap.
   */
  void setMargin(float metres) { m_margin = metres; }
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
  /**
   * The narrow ground an agent holds: each area a run of `boxes`, all of them
   * in one array, so holding them again each frame allocates nothing.
   */
  struct Held
  {
    /** One held area. */
    struct Area
    {
      /** How many of `boxes` it is. */
      std::size_t count = 0;
      /** Its first box in `boxes`. */
      std::size_t first = 0;
      /**
       * Its start in metres along the agent's path; -infinity when it's in
       * it.
       */
      float from = 0.0f;
    };

    /**
     * Adds an area at the end.
     * @param area Its boxes.
     * @param from Its start in metres along the agent's path.
     */
    void add(std::span<const Footprint> area, float from);
    /**
     * An area's boxes.
     * @param i The area.
     * @return Its boxes.
     */
    std::span<const Footprint> area(std::size_t i) const
    {
      return {boxes.data() + areas[i].first, areas[i].count};
    }
    /** Holds nothing, keeping the buffers. */
    void clear();
    /**
     * Gives up an area, keeping the others in order.
     * @param i The area.
     */
    void erase(std::size_t i);

    /** The areas, in the order they were added. */
    std::vector<Area> areas;
    /** Every area's boxes. */
    std::vector<Footprint> boxes;
  };

  struct Agent
  {
    Claim claim;
    /** The narrow ground it holds. */
    Held held;
    // Its stop, in metres along its path.
    float reservedTo = std::numeric_limits<float>::infinity();
    Schedule schedule;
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

  float bodyMargin(const Claim& c) const;
  // Seconds till every higher reservation its way meets from `first` on is
  // clear; infinity when one will stand there, or meets it past its next
  // seconds.
  float clearIn(AgentId id,
                const Claim& c,
                std::size_t first,
                const std::vector<AgentId>& above) const;
  bool clearOfAbove(AgentId id,
                    const std::vector<Footprint>& boxes,
                    AgentId meeting) const;
  bool cooperating(AgentId a, AgentId b) const;
  // Standing still touching `o`'s body, its way started in that touch: its
  // way out is let off for ESCAPE_REACH from its start.
  bool escaping(const Claim& c, const Claim& o) const;
  void holdZones(AgentId id, Agent& a);
  // Whether `boxes` come into the ground `h` claims as planned, its body,
  // all its next seconds and its way on, within the traffic margin.
  bool inGround(std::span<const Footprint> boxes, const Claim& h) const;
  /**
   * Whether `c` is already in `o`'s stopping stretch, its way leading on
   * away from `o`: the one in front, with `o` closing on it from behind.
   * @param c The one that may be in the stretch.
   * @param o The one whose stopping stretch it may be in.
   * @return True when only where `o` is now holds `c`, not its stretch.
   */
  bool inStretchAhead(const Claim& c, const Claim& o) const;
  // Whether a sample meets `h`'s reservation in space and time; with `body`
  // its body counts too, and with `hereOnly` only where it is now, not its
  // stopping stretch.
  bool meets(const Sample& s,
             const Agent& h,
             bool body = true,
             bool hereOnly = false) const;
  // Its samples meet `h`'s reservation as planned: body, next seconds, way
  // on from when they end; `hereOnly` as for meets().
  bool
  meetsPlanned(const Sample& s, const Claim& h, bool hereOnly = false) const;
  static void releaseShort(Agent& a, float stopAt);
  void scheduleOne(AgentId id, Agent& a, const std::vector<AgentId>& above);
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
  std::optional<float>
  waitShortOf(const Claim& c, std::size_t i, const Claim& h) const;
  // With its body in `h`'s ground and moving on its way out of it, how many
  // of its next seconds' samples from its first take it out, through the
  // first clear of it. Leaving it for a wait spot, through the last of its
  // way there that's in it. 0 when it's not in it or not on its way out.
  std::size_t wayOut(const Claim& c, AgentId hid, const Claim& h) const;
  /**
   * This schedule()'s wayOut() of `lower` out of `higher`'s way.
   * @param lower The lower agent.
   * @param higher The higher agent.
   * @return Its samples on its way out; 0 for none.
   */
  std::size_t wayOutOf(AgentId lower, AgentId higher) const;

  /** schedule()'s scratch: the agents scheduled so far, ranked above. */
  std::vector<AgentId> m_above;
  std::unordered_map<AgentId, Agent> m_agents;
  /** schedule()'s scratch: each agent's ground's bounds, in rank order. */
  std::vector<std::pair<glm::vec2, glm::vec2>> m_bounds;
  std::set<std::pair<AgentId, AgentId>> m_cooperating;
  /** holdZones()' scratch: the narrow ground being held, swapped in. */
  Held m_heldScratch;
  float m_margin = 0.3f;
  std::function<bool(glm::vec2)> m_noWait;
  /** schedule()'s scratch: every agent, in rank order. */
  std::vector<AgentId> m_order;
  /**
   * This schedule()'s wayOut() of each lower and higher pair met, sorted by
   * lower then higher; none for a pair with no way out.
   */
  std::vector<WayOut> m_wayOut;
};

} // namespace sfs::nav
