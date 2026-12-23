#pragma once

#include "engine/core/components/vehicleComponent.h"
#include "engine/runtime/navigation/geometry.h"

#include <optional>
#include <vector>

namespace sfs::nav
{

/**
 * A towed body on a hitch `hitchBehind` behind the reference point, its own
 * axle `drawbar` behind the hitch; its boxes are in the frame of its axle. Its
 * angle on the hitch, positive with the towing vehicle turned left of it,
 * never passes forwardLimit going forward nor reverseLimit backing up. An
 * agent's limits are worked out from its shape as it's hitched
 * (vehicle::foldLimits()): the angle at which the two would touch and,
 * backing, the most that full lock can still bring back.
 */
struct Towed
{
  bool operator==(const Towed&) const = default;

  /** Its collider boxes, in the frame of its axle. */
  std::vector<Box3> boxes;
  /** Metres from the hitch back to its axle. */
  float drawbar = 4.0f;
  /** The most radians it may stand on its hitch going forward. */
  float forwardLimit = 1.45f;
  /** Metres from the reference point back to the hitch. */
  float hitchBehind = 1.0f;
  /** The most radians it may stand on its hitch backing up. */
  float reverseLimit = 0.61f;
};

/**
 * A working mode, 1 and up, such as an attachment lowered: its own boxes and
 * tightest turn, forward only if it must be. Mode 0 is plain travel, the
 * vehicle's own numbers; the CostLayer is told which mode a pose is driven in.
 */
struct VehicleMode
{
  bool operator==(const VehicleMode&) const = default;

  /** Its collider boxes in that mode; empty for the vehicle's own. */
  std::vector<Box3> boxes;
  /** Whether it may only be driven forward in that mode. */
  bool forwardOnly = true;
  /** Metres: its tightest turn radius at the reference point in that mode. */
  float minRadius = 5.0f;
};

/**
 * THE numbers a vehicle is planned and driven by: its boxes, how it turns,
 * how fast it goes and what a way's gears cost. An agent's spec carries them
 * (AgentSpec), the planner's vehicle is them (vehicle::VehicleModel) and its
 * follower drives by them, so there is one set and one set of defaults.
 */
struct VehicleParams
{
  bool operator==(const VehicleParams&) const = default;

  /** m/s^2 it pulls away at. */
  float accel = 1.2f;
  /**
   * The exact collider boxes, in its reference point's frame, what it tows
   * not among them.
   */
  std::vector<Box3> boxes;
  /** m/s^2 it brakes at. */
  float brake = 2.0f;
  /**
   * Seconds every change of direction costs on top of the time it takes:
   * the direction-change penalty of Dolgov's hybrid A* and Nav2 Smac's
   * change_penalty. A way with fewer cusps is preferred by this much each.
   */
  float cuspPenalty = 0.0f;
  /** m/s^2 sideways it takes round a curve. */
  float lateralAccel = 0.9f;
  /** Whether it may back up at all. */
  bool mayReverse = true;
  /** Metres: the tightest turn radius at the reference point, on full lock. */
  float minRadius = 5.0f;
  /** The working modes 1 and up, mode m at index m - 1. */
  std::vector<VehicleMode> modes;
  /**
   * The factor a second backing up is priced at over a second forward, as
   * Dolgov's hybrid A* and Nav2 Smac's reverse_penalty price reversing: a
   * driver goes forward where it can and backs only where it must. Below 1
   * counts as 1.
   */
  float reversePenalty = 1.15f;
  /** m/s: its top speed backing up. Backing takes its time at this speed. */
  float reverseSpeed = 2.0f;
  /**
   * Seconds it stands at a change of direction, changing gear. A change of
   * direction is priced at its real time, VehicleModel::cuspSeconds(), from
   * this and the accel and brake it's driven with, and cuspPenalty on top.
   */
  float shuttleSeconds = 0.5f;
  /** Radians a second the wheel turns at. */
  float steerRate = 1.2f;
  /** m/s: its top speed forward. */
  float topSpeed = 7.0f;
  /** What it tows, if anything. */
  std::optional<Towed> trailer;
  /** Metres from the reference point to the steered axle. */
  float wheelbase = 2.6f;
  /**
   * Where its wheels stand, which the ground leans it by; none to lean it by
   * the ground under its boxes' corners.
   */
  std::optional<VehicleComponent::WheelSpan> wheels;
};

} // namespace sfs::nav
