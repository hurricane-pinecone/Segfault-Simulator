#include "engine/runtime/navigation/agentState.h"

#include "engine/runtime/navigation/geometry.h"

#include <optional>
#include <vector>

namespace sfs
{

std::vector<nav::Footprint> NavAgentState::footprint() const
{
  return kind->footprint(spec, where(), hitchNow());
}

std::optional<nav::Pose2> NavAgentState::towedPose() const
{
  return kind->towedPose(spec, where(), hitchNow());
}

} // namespace sfs

namespace sfs::nav
{

const char* toString(AgentStatus state)
{
  switch (state)
  {
  case AgentStatus::Idle:
    return "idle";
  case AgentStatus::Planning:
    return "planning";
  case AgentStatus::Moving:
    return "moving";
  case AgentStatus::Yielding:
    return "giving way";
  case AgentStatus::Arrived:
    return "arrived";
  case AgentStatus::Blocked:
    return "blocked";
  }

  return "unknown";
}

} // namespace sfs::nav
