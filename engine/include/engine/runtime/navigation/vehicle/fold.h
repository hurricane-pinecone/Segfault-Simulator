#pragma once

#include "engine/runtime/navigation/vehicle/vehicleModel.h"

namespace sfs::nav::vehicle
{

/** The most radians a trailer may stand on its hitch, either way round. */
struct FoldLimits
{
  /** Going forward. */
  float forward = 0.0f;
  /** Backing up. */
  float reverse = 0.0f;
};

/**
 * How far a vehicle's trailer may fold on its hitch, worked out from the two:
 * touchingFold() going forward, and backing the lesser of that and
 * recoverableFold().
 * @param vehicle the vehicle, with its trailer's boxes and hitch
 * @return the limits; 0 without a trailer
 */
FoldLimits foldLimits(const VehicleModel& vehicle);

/**
 * The tightest turn a towing vehicle can hold going forward for as long as it
 * likes, its trailer settling at no more than its forward limit. Any tighter,
 * the trailer passes its limit unless the vehicle straightens in time.
 * @param vehicle the vehicle, with its trailer's hitch and limits
 * @return metres of radius; 0 without a trailer, or one with no limit
 */
float heldRadius(const VehicleModel& vehicle);

/**
 * The most a trailer may be folded backing up and still be straightened by
 * backing on. Backing, an angle grows by itself, and full lock brings it back
 * only while sin(angle) < (drawbar + hitchBehind cos(angle)) / tightest turn.
 * The wheel takes time to get there, so it's the angle from which the wheel,
 * going from full lock the wrong way to full lock the right way at the speed
 * the vehicle backs, still catches it.
 * @param vehicle the vehicle, with its trailer's hitch
 * @return radians, at most a quarter turn; 0 without a trailer
 */
float recoverableFold(const VehicleModel& vehicle);

/**
 * The angle at which a trailer's boxes would come against its towing
 * vehicle's, the lesser of the two ways round: the trailer swung on the hitch
 * until two boxes that share a height come within a hand's breadth. A box
 * that reaches the hitch, as a drawbar does, is the coupling itself and never
 * counts, nor do two that are already that near straight behind.
 * @param vehicle the vehicle in plain travel, with its trailer's boxes and
 *   hitch
 * @return radians, at most a quarter turn; 0 without a trailer
 */
float touchingFold(const VehicleModel& vehicle);

} // namespace sfs::nav::vehicle
