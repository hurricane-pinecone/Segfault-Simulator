#pragma once

#include "engine/runtime/navigation/geometry.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

// sfs::nav::vehicle is the "vehicle" agent kind: cars, trucks and rigs towing a
// trailer. It is the textbook stack: HC/CC Reeds-Shepp continuous-curvature
// steering, a path search over those motions with hybrid A* built in, a
// smoother, a speed profile and a follower that drives the path exactly. A
// vehicle's pose is that of its reference point: the middle of its fixed rear
// axle, the point that turns on a circle.
namespace sfs::nav::vehicle
{

/**
 * Metres a way may take to get out of a touch it starts in. The planner's
 * let-off and Traffic's, for a body it stands touching, use this one reach.
 */
constexpr float ESCAPE_REACH = 3.0f;

/**
 * A trailer on a hitch `hitchBehind` behind the reference point, its own axle
 * `drawbar` behind the hitch; its box is in the frame of its axle. Its angle
 * on the hitch, positive with the towing vehicle turned left of it, never
 * passes forwardLimit going forward nor reverseLimit backing up, so backing it
 * stays tight and the rig never jack-knifes.
 */
struct Trailer
{
  bool operator==(const Trailer&) const = default;

  /** The trailer's box, in the frame of its axle. */
  Box3 box;
  /** Metres from the hitch back to the trailer's axle. */
  float drawbar = 4.0f;
  /** The most radians the trailer may stand on its hitch going forward. */
  float forwardLimit = 1.45f;
  /** Metres from the reference point back to the hitch. */
  float hitchBehind = 1.0f;
  /** The most radians the trailer may stand on its hitch backing up. */
  float reverseLimit = 0.61f;
};

/**
 * The costs a plan is priced by, all in seconds: the time the motion takes, so
 * a three-point turn and a loop are compared by how long each takes. The
 * defaults are general ones; a game sets its own.
 */
struct Tunables
{
  bool operator==(const Tunables&) const = default;

  /** Metres: the search's position bins. */
  float cell = 0.5f;
  /** Metres between the poses the search checks. */
  float checkStep = 0.3f;
  /** Metres between the poses of the final check. */
  float exactStep = 0.1f;
  /** Metres kept round the exact boxes: the one gap every check keeps. */
  float gap = 0.02f;
  /** Metres between the analytic shots at the goal the search tries. */
  float goalShotEvery = 6.0f;
  /** Radians: the search's heading bins, 5 degrees by default. */
  float headingBin = 0.0873f;
  /** Metres: the 2D heuristic's raster. */
  float heuristicCell = 0.5f;
  /** Radians: the bins of a trailer's angle on its hitch. */
  float hitchBin = 0.35f;
  /**
   * The most poses grown, once a shot has found a way, looking for a quicker
   * one before that way is taken: a U-turn's whole budget. Without this a long
   * trip grew its whole first budget proving the way it had.
   */
  uint32_t improveNodes = 4000;
  /** Metres clear past the rig's reach where the search's bins are coarser. */
  float openClear = 1.5f;
  /**
   * Metres a driver keeps off solids where there's room. A way passing
   * nearer costs more, by roomCost, so it goes through the middle of an opening
   * and gives posts and walls this much room when it can. It's a cost, never a
   * barrier: a gap the boxes fit through, keeping `gap`, stays usable, and the
   * middle of one narrower than the vehicle and twice this costs nothing. At
   * 0 no room is kept, as for tight work along a fence, and the term isn't
   * priced.
   */
  float room = 1.0f;
  /**
   * The extra fraction of its time a second driven with no room at all costs,
   * falling smoothly to nothing at `room`: 2 makes it three times as dear.
   */
  float roomCost = 2.0f;
  /**
   * Metres of a way the room is read for at once. Each stretch this long is
   * priced by the room where it ends, read over the shape the rig sweeps along
   * the stretch's arc, as Nav2 Smac prices a motion by its end pose: a post
   * passed on the way is read as the rig passes it. A search's motion is one
   * stretch, and a cusp ends one. Shorter reads more often, no differently.
   */
  float roomStep = 2.0f;
  /** The weighted A* factor the heuristic is multiplied by. */
  float searchWeight = 1.5f;
  /** Metres a second through the path's steering transitions. */
  float turnSpeed = 2.0f;
};

/**
 * A vehicle as the planner sees it. Its curvature changes no faster than its
 * wheel turns: `steerRate`, the radians a second the wheel turns at, over the
 * wheelbase is how fast curvature may change a second. The path's steering
 * transitions are laid for Tunables::turnSpeed, and the speed profile slows
 * wherever the curvature changes faster than that allows.
 */
struct VehicleModel
{
  /**
   * A working mode, such as a tool lowered: its own boxes and tightest turn,
   * forward only if it must be. Mode 0 is plain travel, the vehicle's own
   * fields; the CostLayer is told which mode a pose is driven in.
   */
  struct Mode
  {
    bool operator==(const Mode&) const = default;

    /** The mode's collider boxes; empty for the vehicle's own. */
    std::vector<Box3> boxes;
    /** Whether the mode may only be driven forward. */
    bool forwardOnly = true;
    /** Metres: the mode's tightest turn radius at the reference point. */
    float minRadius = 5.0f;
  };

  /**
   * How fast curvature may change a second.
   * @return 1/m a second: steerRate over the wheelbase
   */
  float curvatureRate() const { return steerRate / wheelbase; }

  /**
   * The time a cusp, a change of direction, really costs, as the follower
   * drives it: reverseSeconds() from and to the speed it goes there, which is
   * turnSpeed or slower, one side forward and the other backing up.
   * @param turnSpeed Tunables::turnSpeed, m/s
   * @return seconds over driving those metres at speed
   */
  float cuspSeconds(float turnSpeed) const
  {
    const float ahead = std::min(topSpeed, turnSpeed);
    const float back = std::min(reverseSpeed, turnSpeed);
    const float v = 0.5f * (ahead + back);
    return reverseSeconds(v, v);
  }

  /**
   * The largest curvature.
   * @return 1/m, at the tightest turn
   */
  float maxCurvature() const { return 1.0f / std::max(minRadius, 0.01f); }

  bool operator==(const VehicleModel&) const = default;

  /**
   * The time lost pulling away to `v`, over driving those metres at v, at the
   * acceleration the speed profile pulls away at, speedPullingAway()'s.
   * @param v the speed it pulls away to, m/s
   * @param from the speed it's going already, m/s: 0 from a stand
   * @return seconds: v / 2 accel from a stand, (v - from)^2 / (2 accel v) on
   * the move, 0 once it's going at least v
   */
  float pullAwaySeconds(float v, float from = 0.0f) const
  {
    const float a = 2.0f * pullingAccel();

    if (from <= 0.0f)
      return v / a;

    if (from >= v)
      return 0.0f;

    return (v - from) * (v - from) / (a * v);
  }

  /**
   * The time a change of direction costs, as the follower drives it:
   * standing shuttleSeconds, plus the time lost braking to a stand from the
   * speed it goes before and pulling away to the speed it goes after.
   * @param from the speed it goes before it stops, m/s
   * @param to the speed it pulls away to the other way, m/s
   * @return seconds over driving those metres at speed
   */
  float reverseSeconds(float from, float to) const
  {
    return std::max(shuttleSeconds, 0.0f) + stopSeconds(from) +
           pullAwaySeconds(to);
  }

  /**
   * The most it goes at a point of a path: its gear's top speed, slowed to
   * sqrt(lateralAccel / |k|) for a tight curve and to curvatureRate / |dk/ds|
   * where the wheel must turn fast. The speed profile and the planner's pricing
   * both ask this.
   * @param gear 1 forward, -1 backing
   * @param k the path's curvature there, 1/m
   * @param dkds how fast the curvature changes along it, 1/m^2
   * @return m/s
   */
  float speedAt(int gear, float k, float dkds) const
  {
    float s = gear > 0 ? topSpeed : reverseSpeed;

    if (std::abs(k) > 1e-6f)
      s = std::min(s, std::sqrt(lateralAccel / std::abs(k)));

    if (std::abs(dkds) > 1e-6f)
      s = std::min(s, curvatureRate() / std::abs(dkds));

    return s;
  }

  /**
   * The speed reached pulling away: what the speed profile allows `ds` metres
   * on from a point it passes at `from`.
   * @param from its speed at the point, m/s
   * @param ds metres on
   * @return m/s
   */
  float speedPullingAway(float from, float ds) const
  {
    return std::sqrt(from * from + 2.0f * pullingAccel() * ds);
  }

  /**
   * The most it may go `ds` metres before a point it must pass at `to`, still
   * braking to it in time.
   * @param to its speed at the point, m/s
   * @param ds metres before it
   * @return m/s
   */
  float speedStoppingBy(float to, float ds) const
  {
    return std::sqrt(to * to + 2.0f * stoppingBrake() * ds);
  }

  /**
   * The time lost braking to a stand, over driving those metres at speed.
   * @param v the speed it brakes from, m/s
   * @return seconds: v / 2 brake
   */
  float stopSeconds(float v) const { return v / (2.0f * stoppingBrake()); }

  /** m/s^2 it pulls away at. */
  float accel = 1.2f;
  /** The exact collider boxes, the trailer's not among them. */
  std::vector<Box3> boxes;
  /** m/s^2 it brakes at. */
  float brake = 2.0f;
  /** m/s^2 sideways it takes round a curve. */
  float lateralAccel = 0.9f;
  /** Whether it may back up at all. */
  bool mayReverse = true;
  /** Metres: the tightest turn radius at the reference point, on full lock. */
  float minRadius = 5.0f;
  /** The working modes 1 and up, mode m at index m - 1. */
  std::vector<Mode> modes;
  /** m/s: its top speed backing up. */
  float reverseSpeed = 2.0f;
  /** Seconds it stands at a change of direction. */
  float shuttleSeconds = 0.5f;
  /** Radians a second the wheel turns at. */
  float steerRate = 1.2f;
  /** m/s: its top speed forward. */
  float topSpeed = 7.0f;
  /** The trailer it tows, if any. */
  std::optional<Trailer> trailer;
  /** Metres from the reference point to the steered axle. */
  float wheelbase = 2.6f;

private:
  /** m/s^2 it pulls away at, never so little that a stand is never left. */
  float pullingAccel() const { return std::max(accel, 0.05f); }

  /** m/s^2 it brakes at, never so little that it never stops. */
  float stoppingBrake() const { return std::max(brake, 0.05f); }
};

} // namespace sfs::nav::vehicle
