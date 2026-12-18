#pragma once

#include "engine/runtime/navigation/agentId.h"
#include "engine/runtime/navigation/geometry.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <cstddef>
#include <limits>
#include <span>
#include <vector>

namespace sfs::nav
{

/** One point of an agent's next seconds: where its body is, and when. */
struct TrafficSample
{
  /**
   * Its boxes' bounds, for Traffic's broad phase: written by Traffic when it
   * schedules or checks a claim, never by the claim's writer. Until then all
   * the ground, so the broad phase lets everything through.
   */
  Rect bounds{.lo = glm::vec2(-FOREVER), .hi = glm::vec2(FOREVER)};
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
struct TrafficZone
{
  /** The ground its body covers along it. */
  std::vector<Footprint> area;
  /** Where it starts, in metres along its path. */
  float from = 0.0f;
  /** Where it ends, in metres along its path. */
  float to = 0.0f;
};

/** What an agent claims this frame: where it is and the way it goes. */
struct TrafficClaim
{
  /**
   * The boxes of `body` where it is now.
   * @return Its first `here` boxes, or all of them when `here` is 0.
   */
  std::span<const Footprint> bodyHere() const
  {
    return {body.data(), here > 0 && here <= body.size() ? here : body.size()};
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
  std::vector<TrafficSample> ahead;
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
   * Metres a way out of a touch it stands in isn't held by what it touches:
   * its kind's planner's own let-off (AgentKind::escapeReach()).
   */
  float escapeReach = 0.0f;
  /**
   * Metres its planner keeps from exact boxes (AgentKind::gap()): one
   * standing or still is passed at this gap, as planners plan past it.
   */
  float gap = 0.0f;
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
  /** A static obstacle, standing for good: permanent. */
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
  std::vector<TrafficZone> zones;
};

/** What an agent is to do this frame. */
struct TrafficSchedule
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
 * The narrow ground an agent holds: each area a run of `boxes`, all of them
 * in one array, so holding them again each frame allocates nothing.
 */
struct HeldGround
{
  /** One held area. */
  struct Area
  {
    /** How many of `boxes` it is. */
    std::size_t count = 0;
    /** Its first box in `boxes`. */
    std::size_t first = 0;
    /** Its start in metres along the agent's path; -infinity when it's in it.
     */
    float from = 0.0f;
  };

  /**
   * An area's boxes.
   * @param i the area
   * @return its boxes
   */
  inline std::span<const Footprint> area(std::size_t i) const
  {
    return {boxes.data() + areas[i].first, areas[i].count};
  }

  /** The areas, in the order they were held. */
  std::vector<Area> areas;
  /** Every area's boxes. */
  std::vector<Footprint> boxes;
};

} // namespace sfs::nav

namespace sfs
{

/**
 * An agent's part in its scene's traffic (nav::Traffic): what it claims this
 * frame, the narrow ground it holds and what it's scheduled to do. Hidden
 * runtime state on the agent's entity: its fleet fills its claim each frame,
 * and its Traffic writes the rest.
 */
struct NavTrafficState
{
  /** What it claims this frame, filled by its fleet before scheduling. */
  nav::TrafficClaim claim;
  /** The narrow ground it holds. */
  nav::HeldGround held;
  /** Its stop as reserved, in metres along its path. */
  float reservedTo = std::numeric_limits<float>::infinity();
  /** What it's to do this frame. */
  nav::TrafficSchedule schedule;
};

} // namespace sfs
