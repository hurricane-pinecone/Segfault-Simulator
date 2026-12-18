#pragma once

#include "engine/runtime/navigation/planningState.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/vehicleSearch.h"
#include "heuristic2d.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace sfs::nav::vehicle
{

/**
 * A plan that ended out of budget, kept so the same request asked again plans
 * with twice the budget it had: its request, all but its budgets, cancel flag
 * and state, and how many times its budget has been doubled.
 */
struct Grown
{
  /** How many times asking again has doubled its budget cap. */
  uint32_t doublings = 0;
  /** The request, its budget cap the one it ended at. */
  PlanRequest q;
};

/**
 * The vehicle kind's part of a scene's PlanningState: its searches by name,
 * the plans that ended out of budget, kept per requester to be asked again
 * with a bigger one, and what its plans share across them: the steering's
 * elementary turn tables and the 2D heuristics of the same world and vehicle.
 * Safe from any thread.
 */
class PlanMemory final : public PlanningState::Part
{
public:
  PlanMemory();
  PlanMemory(const PlanMemory&) = delete;

  ~PlanMemory() override;

  PlanMemory& operator=(const PlanMemory&) = delete;

  /**
   * The elementary turn table of a steering, Steering::elementaryTurns(),
   * kept and shared.
   * @param kappa the largest curvature
   * @param sigma the clothoids' sharpness
   * @return the table
   */
  std::shared_ptr<const std::vector<float>> elementaryTurns(float kappa,
                                                            float sigma);

  /**
   * Lets go of the plans kept from more than `keptSteps` before `step`.
   * @param step the step under way
   * @param keptSteps how many steps a kept search lasts
   */
  void forget(uint64_t step, uint64_t keptSteps) override;

  /**
   * The 2D heuristics kept for plans over the same space and cost, of the
   * same vehicle, mode, tunables and speed cap as a request.
   * @param q the request
   * @return the cache, shared with every such plan
   */
  std::shared_ptr<HeuristicCache> heuristicsFor(const PlanRequest& q);

  /**
   * Keeps a plan that ended out of budget, as its requester's, in place of
   * any it keeps for the same key; past two, its oldest is let go.
   * @param grown the plan, its request naming the requester, key and step
   */
  void keep(Grown grown);

  /**
   * The vehicle kind's searches added by name, besides the built-in one.
   * @return the registry
   */
  inline Searches& searches() { return m_searches; }

  /**
   * Takes out the plan a requester keeps for a key.
   * @param requester who asks
   * @param resumeKey the key
   * @return the plan; none for none
   */
  std::optional<Grown> take(uint64_t requester, uint64_t resumeKey);

private:
  /** The 2D heuristics kept for one world and vehicle. */
  struct Heuristics
  {
    /** The cache. */
    std::shared_ptr<HeuristicCache> cache;
    /** The cost layer, to match by; null for none. */
    const CostLayer* cost = nullptr;
    /** The cost layer, to know when it's gone. */
    std::weak_ptr<const CostLayer> costAlive;
    /** The request's mode. */
    int mode = 0;
    /** The space, to match by. */
    const Space* space = nullptr;
    /** The space, to know when it's gone. */
    std::weak_ptr<const Space> spaceAlive;
    /** The request's speed cap. */
    float speedCap = 0.0f;
    /** The request's tunables. */
    Tunables tunables;
    /** The vehicle. */
    VehicleModel vehicle;
  };

  /** The most heuristic caches kept; past it the oldest is let go. */
  static constexpr std::size_t HEURISTICS_MOST = 16;
  /** The most plans a requester keeps. */
  static constexpr std::size_t KEPT_PLANS = 2;
  /** The most elementary turn tables kept; past it they're all let go. */
  static constexpr std::size_t TABLES_MOST = 256;

  std::vector<Heuristics> m_heuristics;
  std::mutex m_mutex;
  /** Each requester's kept plans, oldest first. */
  std::map<uint64_t, std::vector<Grown>> m_grown;
  Searches m_searches;
  std::map<std::pair<float, float>, std::shared_ptr<const std::vector<float>>>
      m_tables;
};

/**
 * A request's vehicle part of its planning state.
 * @param q the request
 * @return the part; null when it has no state
 */
PlanMemory* memoryOf(const PlanRequest& q);

} // namespace sfs::nav::vehicle
