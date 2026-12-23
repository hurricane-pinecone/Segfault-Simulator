#pragma once

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicleParams.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

// sfs::nav::vehicle is the "vehicle" agent kind: cars, trucks and rigs towing a
// trailer, planned as Nav2's Smac hybrid A* plans: a lane graph on roads, one
// hybrid A* over the costmap for the whole trip off them, priced by distance
// times penalties from the rig's properties and guided by the max of a
// Dubins or Reeds-Shepp distance table and a cost-aware 2D obstacle
// heuristic, with analytic continuous-curvature shots; then a smoother to
// curvature-continuous, a speed profile and a follower that drives the path
// exactly. A vehicle's pose is that of its reference point: the middle of its
// fixed rear axle, the point that turns on a circle.
namespace sfs::nav::vehicle
{

/**
 * Metres a way may take to get out of a touch it starts in. The planner's
 * let-off and Traffic's, for a body it stands touching, use this one reach.
 */
constexpr float ESCAPE_REACH = 3.0f;

/**
 * The settings a plan is searched and priced by. Costs are metres times
 * penalties (Nav2 Smac's), the penalties derived from the vehicle's
 * properties at turnSpeed (searchCosts()), so a cost is close to the time at
 * manoeuvring speed times turnSpeed; a way's seconds come from the speed
 * profile afterwards. The defaults are general ones; a game sets its own.
 */
struct Tunables
{
  bool operator==(const Tunables&) const = default;

  /**
   * The most nodes a bounded search of the two-tier planner grows in its
   * first area of a stretch: enough for a yard manoeuvre, a three-point turn
   * or a way through a gateway (about twice the most a yard's area grew in
   * navBench). A grown area's budget is this times how many times larger it
   * is. An area out of its budget is taken as exhausted, so it grows, or
   * opens to the plan's bounds when it searches to the goals, and the
   * whole-trip search is the last fallback.
   */
  uint32_t areaBudget = 4096;
  /**
   * How far a bounded search of the two-tier planner reaches, in spans of
   * the rig (its tightest turn radius plus its length): its rejoin this far
   * along the route past the stretch no curve got past, and its area grown
   * this far round the stretch. Doubled for the stretch each time an area is
   * exhausted or out of its budget (areaBudget), until the area is the
   * plan's bounds.
   */
  float areaSpans = 1.0f;
  /**
   * Metres: the search's position bins. Rigs that turn tighter than two
   * cells search at a quarter of their turning radius instead, never below
   * 0.1 m, and long trips (longTrip) at twice this.
   */
  float cell = 0.5f;
  /**
   * How much dearer a pose with no room at all is, per metre, than one with
   * room enough (Nav2 Smac's cost_penalty): its inflation, 0..1, times this
   * is added to the step's factor.
   */
  float costPenalty = 2.0f;
  /**
   * 1/m: how fast the inflation cost falls off with clearance, exp(-this c)
   * (Nav2 costmap_2d's cost_scaling_factor).
   */
  float costScaling = 3.0f;
  /**
   * The search's heuristic is multiplied by this (weighted A*, Pohl 1970): a
   * way found costs at most this many times the cheapest within the search's
   * bins; 1 for the cheapest.
   */
  float epsilon = 2.0f;
  /**
   * Metres a goal is off per pose the search grows between its analytic
   * shots at it, by the closest any pose has come to it so far (Nav2 Smac's
   * analytic expansion ratio): shots come more often as the search nears the
   * goal, never from every pose (shotEveryLeast).
   */
  float goalShotEvery = 6.0f;
  /**
   * Radians: the search's heading bins, 5 degrees by default: fine enough
   * that a car, a wide tool and a towing rig find their way through a gap a
   * few centimetres wider than themselves at every angle tried.
   */
  float headingBin = 0.0873f;
  /** Metres: the obstacle heuristic's cells; twice this on long trips. */
  float heuristicCell = 0.5f;
  /**
   * Radians: the bins of a trailer's angle on its hitch. Only which poses
   * count as the same: the angle each node holds is exact, as THE hitch
   * model integrated it.
   */
  float hitchBin = 0.35f;
  /**
   * Metres between a trip's ends past which it's searched downsampled, its
   * cells and heuristic cells doubled (Nav2 Smac's downsample_costmap), and
   * searched again at the fine cells only if that finds no way.
   */
  float longTrip = 150.0f;
  /**
   * How much dearer a metre on full lock is than a straight one: a metre
   * costs 1 + this (|k| / kmax)^turnPower. Authored per kind of request, as
   * epsilon is: 1.0 at the cubic power for travel, so a gentler way round is
   * the cheaper wherever it isn't much longer; a request turning in a tight
   * space of its own, such as a turn at the end of a row, may author 0.3 at
   * power 1, the quickest turn that fits.
   */
  float nonStraight = 1.0f;
  /**
   * Metres a driver keeps off solids where there's room: the inflation
   * radius. A way passing nearer costs more, so it goes through the middle
   * of an opening and gives posts and walls this much room when it can. It's
   * a cost, never a barrier: a gap the boxes fit through stays usable. At 0 no
   * room is kept and nothing is priced.
   */
  float room = 1.0f;
  /** Metres between a way's points, as it's handed back sampled. */
  float sampleStep = 0.05f;
  /**
   * How many times the shortest way between its ends a shot's word may be
   * long: the closed-form Reeds-Shepp length (Dubins for a rig driven
   * forward only), the shortest any way there can be. The steering can't lay
   * a turn smaller than its clothoids, so a word far longer than that is a
   * loop standing in for a short way, a shunt or a lane change, which the
   * search lays instead. A length, not a cost, so dear ground never turns a
   * straight shot away.
   */
  float shotBound = 2.0f;
  /**
   * The fewest poses the search grows between its analytic shots, however
   * close the goal (Nav2 Smac: the ratio rounded up).
   */
  int shotEveryLeast = 4;
  /**
   * Metres a shot from a node may reach, at least: five turning radii when
   * that's more (Nav2 Smac's analytic_expansion_max_length). The shot from
   * a search's start and the two-tier planner's curves are never capped.
   */
  float shotReach = 15.0f;
  /**
   * The power the share of full lock is raised to in a metre's turn price
   * (nonStraight): 3 by default, so the same angle turned costs a quarter as
   * much at half lock as at full lock; 1 prices every radius the same per
   * angle turned, so the search takes the shortest turn.
   */
  float turnPower = 3.0f;
  /**
   * Metres a second the vehicle manoeuvres at: the speed the search's
   * penalties are derived at, and the one its path's steering transitions
   * are laid for.
   */
  float turnSpeed = 2.0f;
};

/**
 * The search's penalties for one vehicle (Nav2 Smac's, derived from the
 * vehicle's properties, never authored as outcomes).
 */
struct SearchCosts
{
  /** Tunables::costPenalty. */
  float costPenalty = 2.0f;
  /**
   * Metres a change of direction costs (Dolgov's switching penalty): the
   * shuttle, braking and pulling away at turnSpeed, as metres at turnSpeed.
   */
  float cuspMetres = 0.0f;
  /** Tunables::nonStraight. */
  float nonStraight = 1.0f;
  /**
   * The factor a metre backing costs over one forward: the vehicle's
   * reversePenalty times how much slower it backs than it goes forward at
   * turnSpeed.
   */
  float reverseFactor = 1.0f;
  /** Tunables::turnPower. */
  float turnPower = 3.0f;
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
 * THE search's penalties for a vehicle, from its properties at the speed it
 * manoeuvres at (Tunables::turnSpeed, v_m): backing costs its reversePenalty
 * times min(topSpeed, v_m) / min(reverseSpeed, v_m); a cusp costs v_m times
 * the shuttle, braking from and pulling away to v_m
 * (VehicleModel::reverseSeconds()) and its cuspPenalty.
 * @param vehicle the vehicle
 * @param tunables the plan's settings
 * @return the penalties
 */
inline SearchCosts searchCosts(const VehicleModel& vehicle,
                               const Tunables& tunables)
{
  const float vm = std::max(tunables.turnSpeed, 0.1f);
  const float ahead = std::max(std::min(vehicle.topSpeed, vm), 0.1f);
  const float back = std::max(std::min(vehicle.reverseSpeed, vm), 0.1f);
  return {
      .costPenalty = std::max(tunables.costPenalty, 0.0f),
      .cuspMetres = vm * (vehicle.reverseSeconds(vm, vm) +
                          std::max(vehicle.cuspPenalty, 0.0f)),
      .nonStraight = std::max(tunables.nonStraight, 0.0f),
      .reverseFactor = std::max(vehicle.reversePenalty, 1.0f) * ahead / back,
      .turnPower = std::max(tunables.turnPower, 0.0f)};
}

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
