#include "engine/runtime/navigation/agentKind.h"

#include "engine/runtime/navigation/geometry.h"

#include <memory>
#include <optional>
#include <vector>

namespace sfs::nav
{

void AgentMotion::handBack() {}

bool AgentMotion::handDriven() const { return false; }

void AgentMotion::setControls(const Controls& controls) { (void)controls; }

void AgentMotion::setSpec(const AgentSpec& spec) { (void)spec; }

float AgentMotion::stoppingDistance(float deltaTime) const
{
  (void)deltaTime;
  return 0.0f;
}

bool AgentMotion::takeWheel(Pose2 pose, float hitch, float speed)
{
  (void)pose;
  (void)hitch;
  (void)speed;
  return false;
}

std::vector<Footprint>
AgentKind::footprint(const AgentSpec& agent, Pose2 pose, float hitch) const
{
  std::vector<Footprint> out;
  footprintInto(agent, pose, hitch, out);
  return out;
}

std::shared_ptr<PlanKeep> AgentKind::makeKeep() const { return nullptr; }

void AgentKind::shaped(AgentSpec& spec) const { (void)spec; }

std::optional<Pose2>
AgentKind::towedPose(const AgentSpec& agent, Pose2 pose, float hitch) const
{
  (void)agent;
  (void)pose;
  (void)hitch;
  return std::nullopt;
}

} // namespace sfs::nav
