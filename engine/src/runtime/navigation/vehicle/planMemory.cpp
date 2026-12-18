#include "planMemory.h"

#include "engine/runtime/navigation/planningState.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "heuristic2d.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace sfs::nav::vehicle
{

PlanMemory::PlanMemory() = default;

PlanMemory::~PlanMemory() = default;

void PlanMemory::forget(uint64_t step, uint64_t keptSteps)
{
  const std::lock_guard lock(m_mutex);

  for (auto it = m_grown.begin(); it != m_grown.end();)
  {
    std::erase_if(it->second,
                  [&](const Grown& kept)
                  { return step > kept.q.step + keptSteps; });
    it = it->second.empty() ? m_grown.erase(it) : std::next(it);
  }

  std::erase_if(
      m_heuristics,
      [](const Heuristics& h)
      { return h.spaceAlive.expired() || (h.cost && h.costAlive.expired()); });
}

std::shared_ptr<const std::vector<float>>
PlanMemory::elementaryTurns(float kappa, float sigma)
{
  {
    const std::lock_guard lock(m_mutex);

    if (const auto it = m_tables.find({kappa, sigma}); it != m_tables.end())
      return it->second;
  }

  // Made outside the lock: it takes milliseconds, and two made at once are
  // the same.
  auto made = std::make_shared<const std::vector<float>>(
      Steering::elementaryTurns(kappa, sigma));
  const std::lock_guard lock(m_mutex);

  if (m_tables.size() >= TABLES_MOST)
    m_tables.clear();

  return m_tables.try_emplace({kappa, sigma}, std::move(made)).first->second;
}

std::shared_ptr<HeuristicCache> PlanMemory::heuristicsFor(const PlanRequest& q)
{
  const std::lock_guard lock(m_mutex);
  std::erase_if(
      m_heuristics,
      [](const Heuristics& h)
      { return h.spaceAlive.expired() || (h.cost && h.costAlive.expired()); });

  for (const Heuristics& h : m_heuristics)
    if (h.space == q.space.get() && h.cost == q.cost.get() &&
        h.mode == q.mode && h.speedCap == q.speedCap &&
        h.tunables == q.tunables && h.vehicle == q.vehicle)
      return h.cache;

  if (m_heuristics.size() >= HEURISTICS_MOST)
    m_heuristics.erase(m_heuristics.begin());

  m_heuristics.push_back({.cache = std::make_shared<HeuristicCache>(),
                          .cost = q.cost.get(),
                          .costAlive = q.cost,
                          .mode = q.mode,
                          .space = q.space.get(),
                          .spaceAlive = q.space,
                          .speedCap = q.speedCap,
                          .tunables = q.tunables,
                          .vehicle = q.vehicle});
  return m_heuristics.back().cache;
}

void PlanMemory::keep(Grown grown)
{
  // A kept plan holds no reference back to the state that keeps it.
  grown.q.cancel = nullptr;
  grown.q.state = nullptr;
  const std::lock_guard lock(m_mutex);
  std::vector<Grown>& kept = m_grown[grown.q.requester];
  std::erase_if(
      kept, [&](const Grown& k) { return k.q.resumeKey == grown.q.resumeKey; });

  if (kept.size() >= KEPT_PLANS)
    kept.erase(kept.begin());

  kept.push_back(std::move(grown));
}

std::optional<Grown> PlanMemory::take(uint64_t requester, uint64_t resumeKey)
{
  const std::lock_guard lock(m_mutex);
  const auto found = m_grown.find(requester);

  if (found == m_grown.end())
    return std::nullopt;

  std::vector<Grown>& kept = found->second;
  const auto it = std::ranges::find_if(
      kept, [&](const Grown& k) { return k.q.resumeKey == resumeKey; });

  if (it == kept.end())
    return std::nullopt;

  Grown out = std::move(*it);
  kept.erase(it);
  return out;
}

PlanMemory* memoryOf(const PlanRequest& q)
{
  return q.state ? &q.state->part<PlanMemory>() : nullptr;
}

} // namespace sfs::nav::vehicle
