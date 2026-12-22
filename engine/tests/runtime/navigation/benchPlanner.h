#pragma once

#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/planningState.h"
#include "engine/runtime/navigation/shape.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "navBench.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

// The bench's planner runner: the engine's own planNow() over a costmap built
// from each scenario's shapes (Costmap::build()), each world's costmap built
// once and shared by its scenarios, and every plan sharing one planning
// state, its distance tables kept on disk, as a scene's plans share theirs.
namespace navBench
{

/** A planner the bench runs its scenarios on. */
struct Planner
{
  /** Its name, as the bench prints it. */
  std::string name;
  /** Plans a scenario; safe to call from several threads at once. */
  std::function<sfs::nav::vehicle::PlanResult(const Scenario&)> plan;
};

/**
 * What the runner keeps between plans: each world's costmap and the planning
 * state its plans share.
 */
class BenchWorlds
{
public:
  /**
   * A runner's worlds, made as its scenarios first ask for them.
   * @param seconds real seconds a plan may take before it's stopped
   * @param tables where the distance tables are kept on disk; empty for none
   */
  BenchWorlds(double seconds, std::filesystem::path tables);

  /**
   * A world's costmap, built the first time it's asked for.
   * @param shapes the world's shapes
   * @return its costmap
   */
  std::shared_ptr<const sfs::nav::CostmapSnapshot>
  mapOf(const std::shared_ptr<const std::vector<sfs::nav::Shape>>& shapes);

  /**
   * Plans a scenario: requestOf() it, stopped once it has run the runner's
   * seconds, ending Partial ("cancelled").
   * @param scenario the scenario
   * @return what planNow() made of it
   */
  sfs::nav::vehicle::PlanResult plan(const Scenario& scenario);

  /**
   * The request a scenario is planned by: its rig in travel mode, its start,
   * goals and trailer's angle, its ground (costOf()), heuristic weight and
   * room, over its
   * world's costmap and the runner's planning state.
   * @param scenario the scenario
   * @return the request
   */
  sfs::nav::vehicle::PlanRequest requestOf(const Scenario& scenario);

private:
  /** Each world's costmap, by the shapes it's of. */
  std::unordered_map<const std::vector<sfs::nav::Shape>*,
                     std::shared_ptr<const sfs::nav::CostmapSnapshot>>
      m_maps;
  /** Guards m_maps, as plans ask from several threads. */
  std::mutex m_mutex;
  /** Real seconds a plan may take. */
  double m_seconds;
  /** The shapes of each world mapped, kept while their costmaps are. */
  std::vector<std::shared_ptr<const std::vector<sfs::nav::Shape>>> m_shapes;
  /** The planning state its plans share. */
  std::shared_ptr<sfs::nav::PlanningState> m_state;
};

/**
 * The engine's planner over a costmap of each scenario's shapes, its worlds
 * and planning state shared by every plan it makes.
 * @param seconds real seconds a plan may take
 * @param tables where its distance tables are kept on disk; empty for none
 * @return the planner
 */
Planner costmapPlanner(double seconds, const std::filesystem::path& tables);

/**
 * Plans a request on this thread, stopped once it has run `seconds` (its
 * cancel flag set), ending Partial ("cancelled") then.
 * @param request the plan; its own cancel flag is replaced
 * @param seconds real seconds it may take; 0 for no limit
 * @return what planNow() made of it
 */
sfs::nav::vehicle::PlanResult planWithin(sfs::nav::vehicle::PlanRequest request,
                                         double seconds);

} // namespace navBench
