#pragma once

#include "engine/core/assets/scriptableObject.h"

namespace sfs
{

struct VehicleSpec; // engine/runtime/navigation/vehicle/vehicleSpec.h

/**
 * Makes the entity a vehicle of a model: its VehicleSpec (an asset of a
 * type derived from it too, a game's TruckSpec say). NavigationSystem
 * drives an agent of kind "vehicle" (NavAgentComponent) by it, and WheelSystem
 * works out its geometry from the spec and the wheels below it.
 */
struct [[sfs::component]] VehicleComponent
{
  /** What a driver asks of a vehicle that physics moves. */
  struct Controls
  {
    /** How hard its brakes are on, 0 to 1. */
    float brake = 0.0f;
    /** How far its steered wheels are turned, -1 (right) to 1 (left). */
    float steer = 0.0f;
    /** How much of its engine's push it uses, -1 (backing up) to 1. */
    float throttle = 0.0f;
  };

  /**
   * What its driver asks of it: written by a game whose vehicle is a dynamic
   * body (RigidBody3DComponent), read by WheelSystem.
   */
  [[sfs::hide]] Controls controls;
  /**
   * Where its fixed axle is along it from its origin, metres along its +X: the
   * spec's axle when that's set, else the middle of its wheels that don't
   * steer. It turns on a circle through this point.
   */
  [[sfs::hide]] float fixedAxle = 0.0f;
  /**
   * The furthest the scene's ground can let it sink, metres (0 on hard
   * ground). Navigation plans its raised parts that much lower, so they clear
   * what they pass over wherever it's soft.
   */
  [[sfs::hide]] float mostSink = 0.0f;
  /** The vehicle's model. */
  AssetRef<sfs::VehicleSpec> spec;
  /**
   * How far its steered axle is from its fixed one, metres: the spec's
   * wheelbase when that's set, else measured from its wheels. 0 until it's
   * known, and navigation leaves it out till then.
   */
  [[sfs::hide]] float wheelbase = 0.0f;
};

} // namespace sfs
