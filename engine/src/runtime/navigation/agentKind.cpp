#include "engine/runtime/navigation/agentKind.h"

#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sfs::nav
{

namespace
{

/** The agent kinds added, by name. */
struct Kinds
{
  /** Guards the list. */
  std::mutex mutex;
  /** Each kind with its name, in the order they were added. */
  std::vector<std::pair<std::string, std::shared_ptr<const AgentKind>>> list;
};

/**
 * THE list of agent kinds, made the first time it's asked for.
 * @return the list
 */
Kinds& kinds()
{
  static Kinds k;
  return k;
}

} // namespace

std::vector<Footprint>
AgentKind::footprint(const AgentSpec& agent, Pose2 pose, float hitch) const
{
  std::vector<Footprint> out;
  footprintInto(agent, pose, hitch, out);
  return out;
}

void AgentKinds::add(std::string name, std::shared_ptr<const AgentKind> kind)
{
  Kinds& k = kinds();
  std::lock_guard lock(k.mutex);

  for (auto& [n, f] : k.list)
    if (n == name)
    {
      f = std::move(kind);
      return;
    }

  k.list.emplace_back(std::move(name), std::move(kind));
}

std::shared_ptr<const AgentKind> AgentKinds::find(std::string_view name)
{
  Kinds& k = kinds();
  std::lock_guard lock(k.mutex);

  for (const auto& [n, f] : k.list)
    if (n == name)
      return f;

  return nullptr;
}

std::vector<std::string> AgentKinds::names()
{
  Kinds& k = kinds();
  std::lock_guard lock(k.mutex);
  std::vector<std::string> out;
  out.reserve(k.list.size());

  for (const auto& [n, f] : k.list)
    out.push_back(n);

  return out;
}

} // namespace sfs::nav
