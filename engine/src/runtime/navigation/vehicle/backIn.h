#pragma once

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/rig.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <array>
#include <cstddef>
#include <functional>
#include <optional>
#include <span>
#include <vector>

/**
 * Backing a trailer into a goal, for the vehicle planner (planner.cpp).
 * Internal to the vehicle planner.
 */
namespace sfs::nav::vehicle
{

class TurningGuide;

/**
 * A way to back a trailer into a goal: from a pose the rig is lined up at,
 * and how the steering answers it being off that way.
 */
struct InWay
{
  /** One step of the way, from the line-up on. */
  struct Step
  {
    /** The steering's answer to being off to the side, off the heading, off
     * the trailer's angle and to the curvature it holds, and its own part. */
    std::array<double, 5> gain{};
    /** The trailer's angle where the step starts. */
    float hitch = 0.0f;
    /** The way's curvature over the step. */
    float k = 0.0f;
    /** Metres of the step. */
    float length = 0.0f;
    /** Where the step starts. */
    Pose2 pose;
  };

  /**
   * The goal the rig is lined up at to back in from.
   * @return the first step's pose and trailer angle, within the tolerance
   */
  Goal lineUp() const;

  /** The search cost of backing along it. */
  float cost = 0.0f;
  /** The way's end. */
  Goal goal;
  /** Its steps, from the line-up on; never empty. */
  std::vector<Step> steps;
  /** What the curvature to set off with weighs, as Step::gain does. */
  std::array<double, 4> setOff{};
  /** Radians the trailer may be off its angle at the line-up and still be
   * backed in. */
  float tolerance = 0.0f;
};

/**
 * Backing a trailer in. Backing, a trailer runs away from any angle it's at,
 * while pulled forward it follows; so a way in is a way driven forward out of
 * the goal, taken in reverse, which the rig's own shape keeps drivable. The
 * way actually driven is then laid along it from where the rig stands, by
 * steering that answers what it's off by (a time-varying linear quadratic
 * regulator, within the lock and the wheel's rate): opposite lock first to
 * turn the trailer, then round after it. A rig hemmed in ahead backs the same
 * way to where it can set off from.
 */
class BackIn
{
public:
  /**
   * Backing in for a plan.
   * @param rig the plan's rig, which tows a trailer and may back; kept by
   *   reference
   */
  explicit BackIn(const RigCheck& rig);

  /**
   * The ways in round a corner: those a search forward out of the goal
   * reaches, ending where the rig stands in line with a straight run up to it,
   * cheapest first.
   * @param goal the goal
   * @param out the ways are added to this
   */
  void corners(const Goal& goal, std::vector<InWay>& out) const;

  /**
   * Lays the way from where the rig stands along a way in, checked.
   * @param way the way in
   * @param from the walk where the rig stands, carried on from
   * @param out given the segments, all backing
   * @param end given the walk at their end
   * @return true when it's clear, keeps the trailer within its limit and
   *   arrives as the goal asks
   */
  bool lay(const InWay& way,
           const RigCheck::Walk& from,
           std::vector<Segment>& out,
           RigCheck::Walk& end) const;

  /**
   * Ways to back from where the rig stands to a pose it has a way on ahead
   * from, those that cost least in all first: no further than that takes, as
   * backing costs more than driving ahead.
   * @param from the walk where the rig stands
   * @param guide what it costs to go on from a pose
   * @param out the ways are added to this, each cost its way on included
   */
  void setOffs(const RigCheck::Walk& from,
               const TurningGuide& guide,
               std::vector<InWay>& out) const;

  /**
   * The straight way in from as far ahead of the goal as the rig stands, for
   * a rig that may back in from there.
   * @param goal the goal
   * @param from where the rig stands
   * @return the way; none when it isn't ahead of the goal facing its way, or
   *   the straight isn't clear
   */
  std::optional<InWay> straightFrom(const Goal& goal, Pose2 from) const;

  /**
   * The straight ways in from ahead of a goal, nearest first.
   * @param goal the goal
   * @param out the ways are added to this
   */
  void straights(const Goal& goal, std::vector<InWay>& out) const;

private:
  /** A pose a search out of a pose has reached (spread()). */
  struct Reached
  {
    /** The search cost to it. */
    float cost = 0.0f;
    /** The curvature it was come to by. */
    float k = 0.0f;
    /** The one before it, by its index; -1 for the first. */
    int parent = -1;
    /** The walk at it. */
    RigCheck::Walk walk;
  };

  /**
   * A way in from a way out: reversed, cut into steps, its steering's answers
   * worked out.
   * @param goal the goal
   * @param outWay the way out, driven forward from the goal
   * @return the way in, without its tolerance
   */
  InWay along(const Goal& goal, std::span<const Segment> outWay) const;

  /**
   * Whether a place is far enough from others to be worth trying too.
   * @param at the place
   * @param others the others
   * @return true when it is
   */
  bool apart(glm::vec2 at, std::span<const glm::vec2> others) const;

  /**
   * The bin of a heading.
   * @param heading the heading
   * @return the bin
   */
  static int headingBin(float heading);

  /**
   * Whether a way out ending at a pose has a straight run up to it as long as
   * the rig, so it comes to it in line.
   * @param at the pose
   * @return true when it's clear
   */
  bool runUp(Pose2 at) const;

  /**
   * Searches out of a pose in one gear, cheapest first, the trailer carried
   * and some lock and some fold kept spare.
   * @param first the pose
   * @param gear the gear
   * @param come told every pose reached so far and which one it has come to;
   *   returns whether to go on
   * @return every pose reached
   */
  std::vector<Reached>
  spread(const Reached& first,
         int gear,
         const std::function<bool(const std::vector<Reached>&, std::size_t)>&
             come) const;

  /**
   * Finds how far off its angle the trailer may be at a way's line-up.
   * @param way the way, its tolerance written
   * @return false when it can't be backed along at all
   */
  bool tolerated(InWay& way) const;

  /** The plan's rig. */
  const RigCheck& m_rig;
  /** The most the curvature changes over a metre backed. */
  float m_sharpest = 0.0f;
};

} // namespace sfs::nav::vehicle
