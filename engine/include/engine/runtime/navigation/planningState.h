#pragma once

#include "engine/runtime/navigation/collisionSpace.h"
#include "engine/runtime/navigation/namedRegistry.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <typeindex>
#include <utility>
#include <vector>

namespace sfs
{
class WorkerPool;
}

namespace sfs::nav
{

class AgentKind;

/**
 * What a scene's plans share and keep between them, owned by its
 * NavigationSystem and handed to every plan in its World or request: the
 * agent kinds by name, the clearance fields and prepared probes kept over its
 * frozen worlds, and each kind's own part, such as the vehicle kind's
 * searches, its searches left at their budget caps to go on with, and its
 * tables and heuristics kept across plans. Nothing of it is process-wide, so
 * two scenes, or two tests, share nothing. Safe from any thread.
 *
 * What's kept for later plans is kept for a number of steps, the engine's
 * step count (`time().step()`), never wall-clock seconds, so a run plans the
 * same each time: a plan carries the step it was asked at, and forget() lets
 * go of what no plan asked from then on may use.
 */
class PlanningState
{
public:
  /** A kind's own part, made by part() the first time it's asked for. */
  class Part
  {
  public:
    virtual ~Part() = default;

    /**
     * Lets go of what's kept for later plans that no plan asked at `step` or
     * after may use: what was kept more than `keptSteps` before it.
     * @param step the step under way
     * @param keptSteps how many steps what's kept for later plans lasts
     */
    virtual void forget(uint64_t step, uint64_t keptSteps);
  };

  /** How long what's kept for later plans lasts, and where plans fork. */
  struct Settings
  {
    /**
     * Steps a search left at its budget cap is kept to go on with: a minute
     * at 60 steps a second.
     */
    uint64_t keptSteps = 3600;
    /**
     * The folder the vehicle planner's free-space tables are kept in between
     * runs, a file a table, each made only when it isn't there yet
     * (vehicle::FreeSpaceTable). Empty: each process makes its own.
     */
    std::filesystem::path tableCache;
    /**
     * The pool a plan forks work beside its search onto (Fork): the
     * scheduler's own, so a plan's side work takes a thread only when one is
     * free. Null: a plan does it all on its own thread, with the same result.
     */
    WorkerPool* workers = nullptr;
  };

  PlanningState();
  /**
   * A scene's planning state.
   * @param settings how long what's kept lasts
   */
  explicit PlanningState(const Settings& settings);
  PlanningState(const PlanningState&) = delete;
  PlanningState& operator=(const PlanningState&) = delete;

  /**
   * The clearance fields and prepared probes kept over the scene's frozen
   * worlds, for CollisionSpace::Options::fields.
   * @return the cache
   */
  inline const std::shared_ptr<CollisionSpace::Fields>& fields() const
  {
    return m_fields;
  }

  /**
   * Lets go of what no plan asked at `step` or after may use, in every part.
   * NavigationSystem calls it each update.
   * @param step the step under way
   */
  void forget(uint64_t step);

  /**
   * The agent kinds by name. NavigationSystem adds "vehicle"; a game or a
   * later kind adds its own, as add("walker", ...), without touching the
   * system.
   * @return the kinds
   */
  inline NamedRegistry<std::shared_ptr<const AgentKind>>& kinds()
  {
    return m_kinds;
  }

  /**
   * The agent kinds by name.
   * @return the kinds
   */
  inline const NamedRegistry<std::shared_ptr<const AgentKind>>& kinds() const
  {
    return m_kinds;
  }

  /**
   * A kind's own part, made the first time it's asked for.
   * @tparam T the part, a Part with a default constructor
   * @return the part, which lives as long as the state
   */
  template <typename T>
  T& part()
  {
    const std::lock_guard lock(m_partsMutex);

    for (const auto& [type, held] : m_parts)
      if (type == typeid(T))
        return static_cast<T&>(*held);

    auto made = std::make_unique<T>();
    T& out = *made;
    m_parts.emplace_back(typeid(T), std::move(made));
    return out;
  }

  /**
   * How long what's kept lasts.
   * @return the settings
   */
  inline const Settings& settings() const { return m_settings; }

private:
  std::shared_ptr<CollisionSpace::Fields> m_fields;
  NamedRegistry<std::shared_ptr<const AgentKind>> m_kinds;
  std::vector<std::pair<std::type_index, std::unique_ptr<Part>>> m_parts;
  std::mutex m_partsMutex;
  Settings m_settings;
};

} // namespace sfs::nav
