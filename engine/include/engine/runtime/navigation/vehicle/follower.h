#pragma once

#include "engine/runtime/navigation/agentKind.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicleParams.h"

#include <cstddef>
#include <limits>

namespace sfs::nav::vehicle
{

/**
 * Following a path exactly (AI vehicles): the vehicle IS its path, its pose
 * the path's at the distance it's come, moved on at its profile's speed. The
 * caller may cap the speed (a traffic hold, a working speed) and
 * name where to stop (`stopAt`, metres along): it brakes to stand there (at
 * its derived rate, the one its speed profile is priced with; never past a
 * stop named too late: stood there, told as a hard stop). Its
 * wheel's angle and a trailer's angle are the path's there, for looks.
 */
class Follower
{
public:
  /** How a step went. */
  struct State
  {
    /** It's at its path's end. */
    bool done = false;
    /**
     * m/s it stood at its stop from, faster than its brakes could take off:
     * a stop named too late, never priced; 0 for none.
     */
    float hardStopFrom = 0.0f;
    /** It stands at a cusp, changing direction. */
    bool waiting = false;
  };

  /**
   * The path's curvature where it is.
   * @return 1/m, + left
   */
  float curvature() const;

  /**
   * A towed body's angle on its hitch where it is, the path's.
   * @return radians
   */
  float hitch() const;

  /**
   * The index of its path's point at or before where it is.
   * @return the index
   */
  inline std::size_t index() const { return m_index; }

  /**
   * The path it follows.
   * @return the path
   */
  inline const VehiclePath& path() const { return m_path; }

  /**
   * Where it is: its path's pose there.
   * @return its pose
   */
  Pose2 pose() const;

  /**
   * Metres along its path it is.
   * @return metres
   */
  inline float s() const { return m_s; }

  /**
   * Has it follow a path from its start.
   * @param path the path
   * @param speed m/s it's going at already
   */
  void setPath(VehiclePath path, float speed = 0.0f);

  /**
   * Sets the numbers it drives by, its spec's, derived: the time a direction
   * change stands it (shuttleSeconds), as the wheel goes on turning while it
   * moves off, and its acceleration and braking.
   * @param vehicle its numbers
   */
  inline void setVehicle(const VehicleParams& vehicle) { m_vehicle = vehicle; }

  /**
   * Its speed.
   * @return m/s, below 0 backing up
   */
  inline float speed() const
  {
    return m_speed * static_cast<float>(here().gear);
  }

  /**
   * Moves it on along its path.
   * @param deltaTime seconds
   * @param speedCap m/s it may go at most
   * @param stopAt metres along its path it must stand by
   * @return how it went
   */
  State step(float deltaTime,
             float speedCap = std::numeric_limits<float>::infinity(),
             float stopAt = std::numeric_limits<float>::infinity());

  /**
   * THE stopping distance: from `speed` braking at `brake`, its spec's,
   * derived, the step `dt` it goes on at that speed first counted:
   * v dt + v² / 2b. The follower stands by it; anyone reckoning how far a
   * vehicle goes before it can stand, a look-ahead or a hand-over, calls
   * this.
   * @param speed m/s
   * @param brake m/s²
   * @param dt seconds it goes on first
   * @return metres
   */
  static float stoppingDistance(float speed, float brake, float dt = 0.0f);

  /**
   * stoppingDistance()'s inverse: the fastest it may go and still stand
   * within `distance`.
   * @param distance metres
   * @param brake m/s²
   * @param dt seconds it goes on first
   * @return m/s
   */
  static float stopSpeed(float distance, float brake, float dt = 0.0f);

  /**
   * The numbers it drives by.
   * @return its numbers, as setVehicle() last gave them
   */
  inline const VehicleParams& vehicle() const { return m_vehicle; }

  /** m/s it creeps at, at least, while there's way left to a stop. */
  static constexpr float CREEP = 0.15f;
  /** m/s²: the least braking or pulling away it's reckoned with. */
  static constexpr float LEAST_RATE = 0.05f;

private:
  /**
   * Its path's point at `s` metres along, between its samples.
   * @param s metres along
   * @return the point
   */
  PathPoint at(float s) const;

  /**
   * Its path's point at or before where it is.
   * @return the point
   */
  const PathPoint& here() const;

  /** Seconds left standing at a cusp. */
  float m_dwell = 0.0f;
  /** The direction it goes in: 1 forward, -1 backing. */
  int m_gear = 1;
  /** The index of its path's point at or before where it is. */
  std::size_t m_index = 0;
  /** The path it follows. */
  VehiclePath m_path;
  /** Metres along its path. */
  float m_s = 0.0f;
  /** m/s, unsigned. */
  float m_speed = 0.0f;
  /** The numbers it drives by. */
  VehicleParams m_vehicle;
};

/**
 * A vehicle driven by hand (a player at the wheel): the controls move it by
 * the same model its paths are driven by (VehicleModel: one physics source).
 * The wheel turns toward the steering asked for at steerRate, never past
 * full lock (minRadius); the throttle asks for its share of the gear's top
 * speed, no faster than VehicleModel::speedAt() allows on the curve it's on
 * (the speed profile's function), reached at the derived accel, and the
 * drive holds it back to that at the same rate when it's let off (the
 * drivetrain carries the same force either way); the brake adds its derived
 * brake rate. Asked for the other gear while moving, it brakes to a stand
 * first, then stands shuttleSeconds before it moves off the other way (as
 * the follower does at a cusp). A trailer swings on its hitch
 * (hitchStep()) within its limits. Its pose is its reference point's (the
 * fixed axle), moved as the bicycle model moves it.
 */
class HandDrive
{
public:
  /**
   * The curvature its wheel turns now.
   * @return 1/m, + left
   */
  float curvature() const;

  /**
   * Its fullest lock, from its wheelbase and tightest turn.
   * @return radians
   */
  float fullLock() const;

  /**
   * A towed body's angle on its hitch.
   * @return radians
   */
  inline float hitch() const { return m_hitch; }

  /**
   * The model it's driven by.
   * @return its model
   */
  inline const VehicleModel& model() const { return m_model; }

  /**
   * Where it is: its reference point's pose, the fixed axle's.
   * @return its pose
   */
  inline Pose2 pose() const { return m_pose; }

  /**
   * Sets the model it's driven by.
   * @param model its model
   */
  inline void setModel(const VehicleModel& model) { m_model = model; }

  /**
   * Seconds it stands still to change direction.
   * @return seconds left
   */
  inline float shuttleLeft() const { return m_dwell; }

  /**
   * Its speed.
   * @return m/s, below 0 backing up
   */
  inline float speed() const { return m_speed; }

  /**
   * Starts it from a pose, at a speed, the wheel straight.
   * @param pose where it is
   * @param hitch a towed body's angle on its hitch
   * @param speed m/s, below 0 backing up
   */
  void start(Pose2 pose, float hitch, float speed);

  /**
   * Its front wheel's angle.
   * @return radians, + left
   */
  inline float steerAngle() const { return m_steer; }

  /**
   * Moves it on by its controls.
   * @param controls its driver's controls
   * @param dt seconds
   * @param speedCap m/s it may go at most
   */
  void step(const Controls& controls,
            float dt,
            float speedCap = std::numeric_limits<float>::infinity());

private:
  /** Seconds left standing to change direction. */
  float m_dwell = 0.0f;
  /** The direction it goes in: 1 forward, -1 backing. */
  int m_gear = 1;
  /** A towed body's angle on its hitch. */
  float m_hitch = 0.0f;
  /** The model it's driven by. */
  VehicleModel m_model;
  /** Where it is. */
  Pose2 m_pose;
  /** m/s, below 0 backing up. */
  float m_speed = 0.0f;
  /** Its front wheel's angle, radians. */
  float m_steer = 0.0f;
};

} // namespace sfs::nav::vehicle
