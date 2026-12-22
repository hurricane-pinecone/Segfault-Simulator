#include "benchPlanner.h"

#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/planningState.h"
#include "engine/runtime/navigation/shape.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "navBench.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

using namespace sfs;
using namespace sfs::nav;
using namespace sfs::nav::vehicle;

namespace navBench
{

BenchWorlds::BenchWorlds(double seconds, std::filesystem::path tables)
    : m_seconds(seconds),
      m_state(std::make_shared<PlanningState>(
          PlanningState::Settings{.tableCache = std::move(tables)}))
{
}

std::shared_ptr<const CostmapSnapshot>
BenchWorlds::mapOf(const std::shared_ptr<const std::vector<Shape>>& shapes)
{
  if (!shapes)
    return nullptr;

  const std::lock_guard lock(m_mutex);
  std::shared_ptr<const CostmapSnapshot>& map = m_maps[shapes.get()];

  if (!map)
  {
    map = Costmap::build(*shapes);
    m_shapes.push_back(shapes);
  }

  return map;
}

PlanResult BenchWorlds::plan(const Scenario& scenario)
{
  return planWithin(requestOf(scenario), m_seconds);
}

PlanRequest BenchWorlds::requestOf(const Scenario& scenario)
{
  PlanRequest q;
  q.cost = costOf(scenario);
  q.from = scenario.start;
  q.goals = scenario.goals;
  q.hitch = scenario.hitch;
  q.map = mapOf(scenario.shapes);
  q.state = m_state;
  q.vehicle = scenario.vehicle;

  if (scenario.epsilon)
    q.tunables.epsilon = *scenario.epsilon;

  if (scenario.nonStraight)
    q.tunables.nonStraight = *scenario.nonStraight;

  if (scenario.room)
    q.tunables.room = *scenario.room;

  if (scenario.turnPower)
    q.tunables.turnPower = *scenario.turnPower;

  if (const char* epsilon = std::getenv("SFS_NAVBENCH_EPSILON"))
    q.tunables.epsilon = std::strtof(epsilon, nullptr);

  if (const char* cell = std::getenv("SFS_NAVBENCH_CELL"))
    q.tunables.cell = std::strtof(cell, nullptr);

  return q;
}

Planner costmapPlanner(double seconds, const std::filesystem::path& tables)
{
  const auto worlds = std::make_shared<BenchWorlds>(seconds, tables);
  return {.name = "costmap", .plan = [worlds](const Scenario& scenario) {
            return worlds->plan(scenario);
          }};
}

PlanResult planWithin(PlanRequest request, double seconds)
{
  if (seconds <= 0.0)
    return planNow(request);

  std::atomic<bool> cancel{false};
  std::mutex mutex;
  std::condition_variable woken;
  bool done = false;
  std::thread watch(
      [&]
      {
        std::unique_lock lock(mutex);

        if (!woken.wait_for(lock,
                            std::chrono::duration<double>(seconds),
                            [&] { return done; }))
          cancel.store(true, std::memory_order_relaxed);
      });
  request.cancel = &cancel;
  PlanResult result = planNow(request);

  {
    const std::lock_guard lock(mutex);
    done = true;
  }

  woken.notify_all();
  watch.join();
  return result;
}

} // namespace navBench
