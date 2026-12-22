#pragma once

#include "engine/runtime/navigation/planningState.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/vehicleSearch.h"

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
 * elementary turn tables.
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
  /** The most plans a requester keeps. */
  static constexpr std::size_t KEPT_PLANS = 2;
  /** The most elementary turn tables kept; past it they're all let go. */
  static constexpr std::size_t TABLES_MOST = 256;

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
