#pragma once

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicleParams.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

// sfs::nav::vehicle is the "vehicle" agent kind: cars, trucks and rigs towing a
// trailer. It is the textbook layered stack: HC/CC Reeds-Shepp
// continuous-curvature steering, a coarse route laid with those curves and
// searched by hybrid A* only in windows where the curves fail, a smoother, a
// speed profile and a follower that drives the path exactly. A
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
 * The costs a plan is priced by, all in seconds: the time the motion takes, so
 * a three-point turn and a loop are compared by how long each takes. The
 * defaults are general ones; a game sets its own.
 */
struct Tunables
{
  bool operator==(const Tunables&) const = default;

  /** Metres: the window search's position bins. */
  float cell = 0.5f;
  /**
   * Metres between the poses every check of a motion takes: the search's,
   * the final check's and a game's look-ahead's alike. Each look covers the
   * motion between two poses, its boxes stretched by the most any point of
   * the rig moves over it, and is halved where it touches, so nothing slips
   * between poses and no finer second check is needed.
   */
  float checkStep = 0.3f;
  /**
   * The weighted A* factor of the window search: its heuristic is multiplied
   * by this, and its first way to a goal is taken, never more than this times
   * the quickest within the window when the heuristic is a lower bound
   * (Pohl 1970).
   */
  float epsilon = 2.0f;
  /**
   * How much quicker a way that backs up must be than the quickest forward
   * way to be taken instead, as a share of the forward way's time: a farmer
   * drives on forward rather than shunt for a few seconds. The planner's
   * choice between drivable curves and any check of it use this one value.
   */
  float forwardSlack = 0.1f;
  /** Metres kept round the exact boxes: the one gap every check keeps. */
  float gap = 0.02f;
  /**
   * Metres a goal is off per pose the window search grows between its
   * analytic shots at it, by the closest any pose has come to it so far
   * (Nav2 Smac's analytic expansion ratio): shots come more often as the
   * search nears the goal, never from every pose (shotEveryLeast).
   */
  float goalShotEvery = 6.0f;
  /**
   * Radians: the window search's heading bins, 5 degrees by default. With
   * hitchBin, authored: fine enough that every rig of the way checks' gate
   * suite (a car, a wide tool, a towing rig) finds its way through a gap a
   * few centimetres wider than itself at every angle tried.
   */
  float headingBin = 0.0873f;
  /** Metres: the 2D heuristic's raster. */
  float heuristicCell = 0.5f;
  /**
   * Radians: the bins of a trailer's angle on its hitch. Only which poses
   * count as the same: the angle each node holds is exact, as THE motion
   * model integrated it.
   */
  float hitchBin = 0.35f;
  /**
   * How many times a trip's coarse route is planned again round a stretch
   * whose window search found no way, before the trip is given up as having
   * none.
   */
  int mostReroutes = 3;
  /**
   * Metres a driver keeps off solids where there's room. A way passing
   * nearer costs more, by roomCost, so it goes through the middle of an opening
   * and gives posts and walls this much room when it can. It's a cost, never a
   * barrier: a gap the boxes fit through, keeping `gap`, stays usable, and the
   * middle of one narrower than the vehicle and twice this costs nothing. At
   * 0 no room is kept, as for a tight squeeze along a wall, and the term isn't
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
  /** Metres between a way's points, as it's handed back sampled. */
  float sampleStep = 0.05f;
  /**
   * The fewest poses the window search grows between its analytic shots,
   * however close the goal (Nav2 Smac: the ratio rounded up).
   */
  int shotEveryLeast = 4;
  /** Metres a second through the path's steering transitions. */
  float turnSpeed = 2.0f;
  /**
   * How many times wider a window that found no way is searched again, its
   * margin round the stretch it repairs times this, before the stretch is
   * barred and the route planned again round it.
   */
  float windowGrowth = 2.0f;
};

/**
 * A vehicle as the planner sees it. Its curvature changes no faster than its
 * wheel turns: `steerRate`, the radians a second the wheel turns at, over the
 * wheelbase is how fast curvature may change a second. The path's steering
 * transitions are laid for Tunables::turnSpeed, and the speed profile slows
 * wherever the curvature changes faster than that allows.
 */
struct VehicleModel : VehicleParams
{
  /**
   * How fast curvature may change a second.
   * @return 1/m a second: steerRate over the wheelbase
   */
  float curvatureRate() const { return steerRate / wheelbase; }

  /**
   * The time a cusp, a change of direction, typically costs, as the follower
   * drives it: reverseSeconds() from and to the speed it goes there, which is
   * turnSpeed or slower, one side forward and the other backing up. The
   * heuristic's guess at a cusp; a walk prices each one from the speed it
   * really comes to it at (standSeconds()).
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
   * What a second driven in a gear is priced at, as a factor of its time:
   * reversePenalty backing up, never under 1, and 1 forward. The time itself
   * is the time the motion takes; this only makes a way that backs dearer.
   * @param gear 1 forward, -1 backing
   * @return the factor
   */
  float gearCost(int gear) const
  {
    return gear < 0 ? std::max(reversePenalty, 1.0f) : 1.0f;
  }

  /**
   * How far the rig reaches to either side of its middle line: its widest
   * box, its trailer's included, from the line.
   * @return metres
   */
  float halfWidth() const
  {
    float half =
        trailer ? trailer->box.half + std::abs(trailer->box.shift) : 0.0f;

    for (const Box3& b : boxes)
      half = std::max(half, b.half + std::abs(b.shift));

    return half;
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
   * The most it can be going `metres` on from `from`, pulling away as a walk
   * does (speedChangeSeconds()).
   * @param from the speed it comes at, m/s
   * @param metres metres on
   * @return m/s
   */
  float speedAfter(float from, float metres) const
  {
    return std::sqrt(from * from +
                     2.0f * pullingAccel() * std::max(metres, 0.0f));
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
   * The time lost changing speed onto a stretch it goes at most `most` on,
   * over driving the stretch at that, as the speed profile drives it: getting
   * up to it from a slower `speed` at the rate it pulls away at, only as far
   * as the stretch lets it, or braking to it from a faster one.
   * @param most the stretch's own speed, m/s, above 0
   * @param metres the stretch's length
   * @param speed the speed it comes at, m/s; set to the speed it leaves at
   * @return seconds
   */
  float speedChangeSeconds(float most, float metres, float& speed) const
  {
    if (metres <= 0.0f)
      return 0.0f;

    const float up = pullingAccel();
    const float down = stoppingBrake();

    if (speed > most)
    {
      const float lost =
          (speed - most) * (speed - most) / (2.0f * down * speed);
      speed = most;
      return lost;
    }

    if (speed == most)
      return 0.0f;

    const float reached =
        std::min(most, std::sqrt(speed * speed + 2.0f * up * metres));
    const float lost = 2.0f * metres / (speed + reached) - metres / most;
    speed = reached;
    return lost;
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
   * The least time lost getting up to `top` from `from` over `metres`, over
   * driving them at top, at the rate the speed profile pulls away at: what any
   * way that long at most `top` loses setting off at that speed.
   * @param from the speed it sets off at, m/s
   * @param metres the way's length, at least
   * @param top the most it goes, m/s
   * @return seconds: pullAwaySeconds() once `metres` reach top speed, less on
   *   a shorter way
   */
  float speedUpSeconds(float from, float metres, float top) const
  {
    if (from >= top)
      return 0.0f;

    const float a = pullingAccel();

    if (2.0f * a * metres >= top * top - from * from)
      return (top - from) * (top - from) / (2.0f * a * top);

    return (speedAfter(from, metres) - from) / a - metres / top;
  }

  /**
   * The time lost coming to a stand from `speed`, over driving those metres
   * at it: braking.
   * @param speed m/s
   * @return seconds
   */
  float standSeconds(float speed) const { return stopSeconds(speed); }

  /**
   * The time lost braking to a stand, over driving those metres at speed.
   * @param v the speed it brakes from, m/s
   * @return seconds: v / 2 brake
   */
  float stopSeconds(float v) const { return v / (2.0f * stoppingBrake()); }

private:
  /** m/s^2 it pulls away at, never so little that a stand is never left. */
  float pullingAccel() const { return std::max(accel, 0.05f); }

  /** m/s^2 it brakes at, never so little that it never stops. */
  float stoppingBrake() const { return std::max(brake, 0.05f); }
};

/**
 * The bicycle model's curvature at a steering angle: a rear axle rolling
 * straight, the front wheel steered, it turns at tan(steer) / wheelbase.
 * @param steer the front wheel's angle, radians, + left
 * @param wheelbase metres between the axles
 * @return 1/m, + left
 */
inline float curvatureOf(float steer, float wheelbase)
{
  return std::tan(steer) / wheelbase;
}

/**
 * The bicycle model's turning radius at a steering angle:
 * wheelbase / tan(steer).
 * @param steer the front wheel's angle, radians, above 0
 * @param wheelbase metres between the axles
 * @return metres
 */
inline float radiusOf(float steer, float wheelbase)
{
  return wheelbase / std::tan(steer);
}

/**
 * The bicycle model's steering angle that turns on a circle:
 * atan(wheelbase / radius).
 * @param radius the circle's radius, metres
 * @param wheelbase metres between the axles
 * @return radians
 */
inline float steerFor(float radius, float wheelbase)
{
  return std::atan(wheelbase / radius);
}

} // namespace sfs::nav::vehicle
