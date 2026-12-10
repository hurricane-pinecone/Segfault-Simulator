#pragma once

#include "engine/runtime/navigation/agentKind.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/traffic.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"

#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace sfs
{
struct VehicleSpec;
}

namespace sfs::nav::vehicle
{

/**
 * What a vehicle's motion depends on besides its spec: the mass it moves
 * besides its own, the grip under it, its driving style, and its wheelbase
 * and fixed axle as measured from its model, each of the last two used where
 * the spec's is 0. The axle is the vehicle's reference point: what its poses,
 * paths and boxes are of. One game function makes it for both the game's
 * planners and NavigationSystem::setRigProvider(), so there is one AgentSpec
 * and one reference point.
 */
struct Rig
{
  /**
   * Metres from the entity's origin to the fixed, rear, axle along +X, below
   * 0 behind it, as measured from the model; 0 for the spec's own.
   */
  float axle = 0.0f;
  /**
   * The share of what its engine, brakes and grip allow that it uses, from
   * NavAgentComponent::effort.
   */
  float effort = 0.25f;
  /** Kilograms it moves besides its own mass: what it tows and carries. */
  float extraMass = 0.0f;
  /** The friction coefficient under it, its tyres on the surface. */
  float grip = 0.6f;
  /** Metres between its axles, as measured from the model; 0 for the spec's. */
  float wheelbase = 0.0f;
};

/** A vehicle's planned way as an AgentPath: the path beside its samples. */
class VehicleAgentPath : public AgentPath
{
public:
  /**
   * The way, sampled for the fleet.
   * @param path the planned path
   */
  explicit VehicleAgentPath(VehiclePath path);

  /** The planned path. */
  VehiclePath path;
};

/**
 * The "vehicle" agent kind: planNow() with the request's search, hybrid A*
 * by default, the smoother and the speed profile, and the Follower that
 * drives the path exactly.
 */
class VehicleKind : public AgentKind
{
public:
  void footprintInto(const AgentSpec& agent,
                     Pose2 pose,
                     float hitch,
                     std::vector<Footprint>& out) const override;
  std::unique_ptr<AgentMotion>
  makeFollower(const AgentSpec& agent) const override;
  AgentPlan
  plan(const AgentSpec& agent,
       const PlanAsk& ask,
       const std::function<void(const AgentPlan&)>& onPartial) const override;
  std::optional<Pose2>
  towedPose(const AgentSpec& agent, Pose2 pose, float hitch) const override;
};

/**
 * Adds "vehicle" to AgentKinds, once; NavigationSystem does it.
 */
void addKind();

/**
 * Fills an agent's motion from a spec's properties and its rig, the outcomes
 * derived, never stored: the tightest turn from the wheelbase and steer
 * angle; speeding up from power over the whole rig's mass, 2P / (m v) to road
 * speed, and braking from brake force over it, both no more than the grip on
 * the machine's own weight gives; cornering from grip times g; each times the
 * effort. Towing or loading makes it slower to speed up and stop.
 * @param agent the agent's spec, its motion filled
 * @param spec the vehicle's spec
 * @param rig what it moves, the grip under it and what was measured
 */
void applySpec(AgentSpec& agent, const VehicleSpec& spec, const Rig& rig);

/**
 * The vehicle a spec describes: its boxes, turn, speeds, trailer and modes.
 * @param agent the agent's spec
 * @return the vehicle
 */
VehicleModel modelOf(const AgentSpec& agent);

/**
 * The planner's request for a spec and an ask: its vehicle, budgets, goals,
 * world and held start.
 * @param agent the agent's spec
 * @param ask what's asked
 * @return the request
 */
PlanRequest requestOf(const AgentSpec& agent, const PlanAsk& ask);

/**
 * A path from some metres on, re-based to start there, its metres and time
 * from 0.
 * @param path the path
 * @param fromS metres along it to start at
 * @return the rest of it
 */
VehiclePath tail(const VehiclePath& path, float fromS);

} // namespace sfs::nav::vehicle
