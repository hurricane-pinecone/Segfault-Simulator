#include "engine/runtime/navigation/vehicle/vehicleKind.h"

#include "engine/core/components/navAgentComponent.h"
#include "engine/core/components/vehicleComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/runtime/navigation/agentKind.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planningState.h"
#include "engine/runtime/navigation/vehicle/fold.h"
#include "engine/runtime/navigation/vehicle/follower.h"
#include "engine/runtime/navigation/vehicle/laneTrip.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicle/vehicleSpec.h"
#include "engine/runtime/navigation/vehicleParams.h"
#include "obstacleHeuristic.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/trigonometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

/**
 * What a vehicle agent keeps between its plans: its last plan's obstacle
 * heuristic, for the next to the same goals over the same costmap to reuse.
 */
struct VehicleKeep : PlanKeep
{
  /** The heuristic, filled by its plans. */
  std::shared_ptr<HeuristicKeep> heuristic = std::make_shared<HeuristicKeep>();
};

/**
 * A vehicle's AgentMotion: the Follower driving its path, or the HandDrive
 * taking the controls, by the same model its paths are planned by.
 */
class VehicleMotion : public AgentMotion
{
public:
  /**
   * Sets the motion up for an agent.
   * @param spec the agent
   */
  explicit VehicleMotion(const AgentSpec& spec) { setSpec(spec); }

  float curvature() const override
  {
    return m_handOn ? m_hand.curvature() : m_follower.curvature();
  }

  void handBack() override { m_handOn = false; }

  bool handDriven() const override { return m_handOn; }

  float hitch() const override
  {
    return m_handOn ? m_hand.hitch() : m_follower.hitch();
  }

  std::size_t index() const override { return m_follower.index(); }

  const AgentPath* path() const override { return m_path.get(); }

  Pose2 pose() const override
  {
    return m_handOn ? m_hand.pose() : m_follower.pose();
  }

  float s() const override { return m_follower.s(); }

  void setControls(const Controls& controls) override { m_controls = controls; }

  void setPath(std::shared_ptr<const AgentPath> path,
               float speed,
               float fromS) override
  {
    m_path = std::move(path);
    const auto* v = dynamic_cast<const VehicleAgentPath*>(m_path.get());

    if (!v)
    {
      m_follower.setPath({}, 0.0f);
      return;
    }

    if (fromS > 1.0e-4f)
    {
      // It keeps its own copy of the rest, as the follower drives from a
      // path's start.
      auto rest = std::make_shared<VehicleAgentPath>(tail(v->path, fromS));
      m_path = rest;
      v = rest.get();
    }

    m_follower.setPath(v->path, speed);
  }

  void setSpec(const AgentSpec& spec) override
  {
    m_follower.setVehicle(spec);
    m_hand.setModel(modelOf(spec));
  }

  float speed() const override
  {
    return m_handOn ? m_hand.speed() : m_follower.speed();
  }

  Step step(float dt, float speedCap, float stopAt) override
  {
    if (m_handOn)
    {
      // By hand it takes the controls, with no path; the caller's cap still
      // holds.
      m_hand.step(m_controls, dt, speedCap);
      return {};
    }

    const Follower::State st = m_follower.step(dt, speedCap, stopAt);
    return {.done = st.done,
            .hardStopFrom = st.hardStopFrom,
            .waiting = st.waiting};
  }

  float stoppingDistance(float dt) const override
  {
    return Follower::stoppingDistance(
        std::abs(speed()), m_follower.vehicle().brake, dt);
  }

  bool takeWheel(Pose2 pose, float hitch, float speed) override
  {
    m_path = nullptr;
    m_follower.setPath({}, 0.0f);
    m_hand.start(pose, hitch, speed);
    m_controls = {};
    m_handOn = true;
    return true;
  }

private:
  /** The controls while it's driven by hand. */
  Controls m_controls;
  /** What drives its path, and how it pulls away, brakes and shuttles. */
  Follower m_follower;
  /** What drives it by hand. */
  HandDrive m_hand;
  /** Whether it's driven by hand. */
  bool m_handOn = false;
  /** The path it drives. */
  std::shared_ptr<const AgentPath> m_path;
};

/**
 * A path's points as an agent path's samples.
 * @param path the path
 * @return the samples
 */
std::vector<AgentPath::Sample> samplesOf(const VehiclePath& path)
{
  std::vector<AgentPath::Sample> out;
  out.reserve(path.points.size());

  for (const PathPoint& p : path.points)
    out.push_back({.gear = p.gear,
                   .hitch = p.hitch,
                   .pose = p.pose,
                   .s = p.s,
                   .time = p.time});

  return out;
}

/**
 * A plan's result as an agent's plan, taken from it.
 * @param r the result
 * @return the agent's plan
 */
AgentPlan toPlan(PlanResult r)
{
  AgentPlan out;
  out.state = r.state;

  if (!r.path.empty())
    out.path = std::make_shared<VehicleAgentPath>(std::move(r.path));

  out.seconds = r.seconds;
  out.startIn = std::move(r.startIn);
  out.goal = r.goal;
  out.blockers = std::move(r.blockers);
  out.mayGrow = r.mayGrow;
  out.stats = r.stats;
  out.why = std::move(r.why);
  return out;
}

} // namespace

VehicleAgentPath::VehicleAgentPath(VehiclePath p) : path(std::move(p))
{
  samples = samplesOf(path);
}

float VehicleKind::escapeReach() const { return ESCAPE_REACH; }

void VehicleKind::footprintInto(const AgentSpec& agent,
                                Pose2 pose,
                                float hitch,
                                std::vector<Footprint>& out) const
{
  for (const Box3& b : agent.boxes)
    out.push_back(footprintOf(b, pose));

  if (!agent.trailer)
    return;

  const Pose2 towed = trailerPose(*agent.trailer, pose, hitch);

  for (const Box3& b : agent.trailer->boxes)
    out.push_back(footprintOf(b, towed));
}

std::unique_ptr<AgentMotion>
VehicleKind::makeFollower(const AgentSpec& agent) const
{
  return std::make_unique<VehicleMotion>(agent);
}

std::shared_ptr<PlanKeep> VehicleKind::makeKeep() const
{
  return std::make_shared<VehicleKeep>();
}

std::string VehicleKind::paramsOf(const Entity& agent,
                                  const NavAgentComponent& component,
                                  PlanningState& state,
                                  AgentParams& params) const
{
  const VehicleComponent* vehicle =
      agent.getComponent<const VehicleComponent>();

  if (!vehicle)
    return "is a vehicle with no VehicleComponent";

  const VehicleSpec* spec = vehicle->spec.get();

  if (!spec)
    return vehicle->spec.empty()
               ? "has a VehicleComponent with no spec"
               : "has a VehicleComponent whose spec " +
                     vehicle->spec.asset().reference() + " can't be read";

  // What it tows and carries, and the grip under it.
  const std::function<Rig(const Entity&)>& provider =
      state.part<RigSource>().rig;

  if (params.gravity <= 0.0f)
    return "has no gravity to grip the ground with";

  // Never planned with a guessed shape (WheelSystem works it out).
  if (vehicle->wheelbase <= 0.0f)
    return "has no wheelbase: set its spec's, or give it steered and fixed "
           "wheels";

  Rig rig = provider ? provider(agent) : Rig{};
  rig.effort = component.effort;
  applySpec(params.spec, *spec, *vehicle, rig, params.gravity);
  params.axle = spec->axle != glm::vec3(0.0f)
                    ? spec->axle
                    : glm::vec3(vehicle->fixedAxle, 0.0f, 0.0f);
  return {};
}

AgentPlan
VehicleKind::plan(const AgentSpec& agent,
                  const PlanAsk& ask,
                  const std::function<void(const AgentPlan&)>& onPartial) const
{
  const PlanRequest q = requestOf(agent, ask);
  bool lanesFailed = false;

  // Travel only: a working mode's ways are the game's own ground to cover.
  if (ask.world.lanes && ask.mode == 0)
  {
    PlanResult byLanes = planByLanes(ask.world.lanes, q, agent.laneSpeed);

    if (byLanes.state == PlanState::Found)
      return toPlan(std::move(byLanes));

    lanesFailed = byLanes.stats.lanesFailed;
  }

  std::function<void(const PlanResult&)> partial;

  if (onPartial)
    partial = [&](const PlanResult& r) { onPartial(toPlan(PlanResult(r))); };

  AgentPlan out = toPlan(planNow(q, partial));
  out.stats.lanesFailed = lanesFailed;
  return out;
}

void VehicleKind::shaped(AgentSpec& spec) const
{
  if (!spec.trailer)
    return;

  const FoldLimits limits = foldLimits(modelOf(spec));
  spec.trailer->forwardLimit = limits.forward;
  spec.trailer->reverseLimit = limits.reverse;
}

std::optional<Hit> VehicleKind::standHit(const AgentSpec& agent,
                                         const World& world,
                                         Pose2 pose,
                                         const StandAsk& ask) const
{
  const PlanRequest q =
      requestOf(ask.spec ? *ask.spec : agent,
                PlanAsk{.from = pose, .mode = ask.mode, .world = world});
  return touches(q, pose, ask.hitch, ask.ignore);
}

std::optional<Pose2>
VehicleKind::towedPose(const AgentSpec& agent, Pose2 pose, float hitch) const
{
  if (!agent.trailer)
    return std::nullopt;

  return trailerPose(*agent.trailer, pose, hitch);
}

void addKind(PlanningState& state)
{
  state.kinds().add("vehicle", std::make_shared<const VehicleKind>());
}

void applySpec(AgentSpec& agent,
               const VehicleSpec& spec,
               const VehicleComponent& vehicle,
               const Rig& rig,
               float gravity)
{
  const float own = std::max(spec.mass, 1.0f);
  const float rigMass = own + std::max(rig.extraMass, 0.0f);
  const float grip = std::max(rig.grip, 0.01f);
  const float effort = std::clamp(rig.effort, 0.01f, 1.0f);
  const float steer = glm::radians(std::clamp(spec.maxSteerAngle, 1.0f, 80.0f));

  agent.wheelbase = glm::max(vehicle.wheelbase, 0.05f);
  agent.wheels = vehicle.wheels;
  agent.minRadius = radiusOf(steer, agent.wheelbase);
  agent.steerRate = glm::radians(std::max(spec.steerRate, 0.1f));
  agent.laneSpeed = glm::max(glm::min(spec.roadSpeed, rig.roadSpeed), 0.1f);
  agent.topSpeed = glm::min(agent.laneSpeed, glm::max(spec.topSpeed, 0.1f));
  agent.reverseSpeed = std::max(spec.reverseSpeed, 0.05f);
  agent.mayReverse = spec.mayReverse;
  agent.shuttleSeconds = std::max(spec.shuttleSeconds, 0.0f);
  agent.reversePenalty = std::max(spec.reversePenalty, 1.0f);
  agent.cuspPenalty = std::max(spec.cuspPenalty, 0.0f);
  // The driven wheels carry the vehicle's own weight, not what it tows.
  const float traction = grip * gravity * own;
  // At its full power P a body of mass m reaches speed v in m v^2 / 2P
  // seconds, so its mean force on the way is 2P / v.
  const float drive = 2.0f * spec.power * 1000.0f / agent.topSpeed;
  agent.accel = effort * std::min(drive, traction) / rigMass;
  agent.brake =
      effort * std::min(spec.brakeForce * 1000.0f, traction) / rigMass;
  agent.lateralAccel = effort * grip * gravity;
}

VehicleModel modelOf(const AgentSpec& a)
{
  return {static_cast<const VehicleParams&>(a)};
}

PlanRequest requestOf(const AgentSpec& a, const PlanAsk& ask)
{
  PlanRequest q;
  q.vehicle = modelOf(a);
  q.search = a.search.empty() ? std::string(DEFAULT_SEARCH) : a.search;
  q.mode = ask.mode;
  q.map = ask.world.map;
  q.overlay = ask.world.overlay;
  q.cost = ask.world.cost;
  q.state = ask.world.state;

  // Only a vehicle's own keep is read: another kind's is no use to it.
  if (const auto* keep = dynamic_cast<const VehicleKeep*>(ask.keep.get()))
    q.heuristicKeep = keep->heuristic;

  q.from = ask.from;
  q.hitch = ask.hitch;

  if (a.room)
    q.tunables.room = *a.room;

  for (const AgentGoal& g : ask.goals)
  {
    q.goals.push_back(
        {.arriveGear = g.arriveGear, .hitch = g.hitch, .pose = g.pose});
    q.speedCap = std::min(q.speedCap, g.speedCap);
  }

  q.goalTest = ask.goalTest;
  q.nodeBudget = ask.nodeBudget;
  q.budgetCap = ask.budgetCap;
  q.cancel = ask.cancel;
  q.startIn = ask.startIn;
  q.mostDoublings = ask.mostDoublings;
  q.requester = ask.requester;
  q.resumeKey = ask.resumeKey;
  q.step = ask.step;
  return q;
}

void setRigProvider(PlanningState& state, std::function<Rig(const Entity&)> rig)
{
  state.part<RigSource>().rig = std::move(rig);
}

std::optional<float> touchesAlong(const AgentSpec& agent,
                                  const World& world,
                                  int mode,
                                  Pose2 from,
                                  float hitch,
                                  std::span<const Segment> segments,
                                  std::span<const uint64_t> endAgainst)
{
  const PlanRequest q =
      requestOf(agent, PlanAsk{.from = from, .mode = mode, .world = world});
  return touchesAlong(q, from, hitch, segments, endAgainst);
}

VehiclePath tail(const VehiclePath& path, float fromS)
{
  VehiclePath out;
  const std::vector<PathPoint>& p = path.points;

  if (p.empty())
    return out;

  std::size_t i = 0;

  while (i + 1 < p.size() && p[i + 1].s <= fromS)
    ++i;

  const float s0 = p[i].s;
  const float t0 = p[i].time;

  for (std::size_t k = i; k < p.size(); ++k)
  {
    PathPoint q = p[k];
    q.s -= s0;
    q.time -= t0;
    out.points.push_back(q);
  }

  out.start = out.points.front().pose;
  out.startHitch = out.points.front().hitch;
  // The segments from there, the first one cut where it starts.
  float at = 0.0f;

  for (const Segment& g : path.segments)
  {
    const float end = at + g.length;

    if (end > s0 + 1.0e-4f)
    {
      Segment cut = g;

      if (at < s0)
      {
        const float u = g.length > 0.0f ? (s0 - at) / g.length : 0.0f;
        cut.k0 = g.k0 + u * (g.k1 - g.k0);
        cut.length = end - s0;
      }

      out.segments.push_back(cut);
    }

    at = end;
  }

  return out;
}

} // namespace sfs::nav::vehicle
