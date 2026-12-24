#include "turningGuide.h"

#include "engine/core/math/angles.h"
#include "engine/core/util/profiling.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "obstacleHeuristic.h"
#include "searchScratch.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <memory>
#include <numbers>
#include <queue>
#include <span>
#include <utility>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

/** The most metres across a cell, and turning radii across one. */
constexpr float MOST_CELL = 1.5f, CELL_RADII = 0.5f;
/** Cells a motion is long, more than one's diagonal so it always leaves it. */
constexpr float MOTION_CELLS = 1.5f;
/** Its heading bins round a turn, and the radians across one. */
constexpr int HEADINGS = 24;
constexpr float HEADING = 2.0f * std::numbers::pi_v<float> / HEADINGS;
/** The most poses it settles. */
constexpr uint32_t MOST_GROWN = 120000;
/** How many poses it settles in all, by how many it took to the start. */
constexpr float PAST_START = 1.2f;
/** What a pose it didn't come to costs, by the most it found. */
constexpr float BEYOND = 1.25f;
/** What a bin key's cell coordinates are offset by, so they're never < 0. */
constexpr int64_t CELL_BIAS = int64_t{1} << 20;

/** A pose the guide has come to. */
struct Node
{
  /** The search cost from it to the nearest goal. */
  float cost = 0.0f;
  /** The gear it's left in; 0 at a goal. */
  int gear = 0;
  /** Where it is. */
  Pose2 pose;
};

} // namespace

TurningGuide::TurningGuide(const RigCheck& rig,
                           const Rect& area,
                           std::span<const Goal> goals,
                           Pose2 from,
                           float most)
    : m_cell(glm::min(MOST_CELL, CELL_RADII * rig.minRadius)), m_from(from),
      m_request(soloOf(rig)), m_solo(m_request)
{
  SFS_PROFILE_SCOPE("nav/plan turning guide");
  using Item = std::pair<float, uint32_t>;
  const float motion = MOTION_CELLS * m_cell;
  const float bend = 1.0f / m_solo.minRadius;
  // Its headings are a motion's turn apart, so one of them comes this near the
  // start's.
  const float facing = 0.5f * glm::max(motion * bend, HEADING) + 0.01f;
  std::vector<Node> nodes;
  std::priority_queue<Item, std::vector<Item>, std::greater<>> open;

  if (goals.empty())
    return;

  // Led by the least cost over the ground to the start.
  const std::unique_ptr<SearchScratch, void (*)(SearchScratch*)> scratch(
      SearchScratch::take(), &SearchScratch::give);

  if (!scratch->heuristic)
    scratch->heuristic = std::make_unique<ObstacleHeuristic>();

  ObstacleHeuristic& near = *scratch->heuristic;
  near.reset(m_solo,
             area,
             m_request.tunables.heuristicCell,
             std::span<const Pose2>(&from, 1),
             goals.front().pose.position,
             false);
  // Where no way at all gets there the vehicle may stand touching something,
  // which the least cost can't tell: it's then only the line to it.
  const bool reaches = std::ranges::any_of(
      goals,
      [&](const Goal& goal)
      { return std::isfinite(near.at(goal.pose.position)); });
  const auto push = [&](const Node& node)
  {
    const float left =
        reaches
            ? near.at(node.pose.position)
            : m_solo.floor * glm::distance(node.pose.position, from.position);
    const float f = node.cost + left;

    if (f > most || !std::isfinite(f))
      return;

    open.emplace(f, static_cast<uint32_t>(nodes.size()));
    nodes.push_back(node);
  };

  for (const Goal& goal : goals)
    push({.pose = goal.pose});

  uint32_t limit = MOST_GROWN;

  while (!open.empty() && m_grown < limit)
  {
    if (m_request.cancel && m_request.cancel->load(std::memory_order_relaxed))
      return;

    const Node node = nodes[open.top().second];
    open.pop();
    const uint64_t bin = binOf(node.pose, node.gear);

    if (m_costs.contains(bin))
      continue;

    m_costs[bin] = node.cost;
    m_furthest = glm::max(m_furthest, node.cost);
    ++m_grown;

    if (!m_startCost &&
        glm::distance(node.pose.position, from.position) < m_cell &&
        std::abs(math::wrapAngle(node.pose.heading - from.heading)) < facing)
    {
      m_startCost = node.cost;
      limit = glm::min(
          limit,
          static_cast<uint32_t>(PAST_START * static_cast<float>(m_grown)));
    }

    for (const int gear : {1, -1})
    {
      if (!m_solo.mayDrive(gear))
        continue;

      for (const float k : {0.0f, bend, -bend})
      {
        // Where the vehicle comes from, driving the motion to this pose.
        const Segment back{-gear, motion, k, k};
        const Pose2 pose = advance(node.pose, back, motion);

        if (!area.contains(pose.position) ||
            m_costs.contains(binOf(pose, gear)))
          continue;

        const Segment ahead{gear, motion, k, k};
        RigCheck::Walk walk;

        if (!m_solo.walk(pose, std::span<const Segment>(&ahead, 1), true, walk))
          continue;

        const bool turnsBack = node.gear != 0 && node.gear != gear;
        push({.cost = node.cost + walk.cost +
                      (turnsBack ? m_solo.costs.cuspMetres : 0.0f),
              .gear = gear,
              .pose = pose});
      }
    }
  }
}

std::optional<float> TurningGuide::at(Pose2 pose) const
{
  std::optional<float> least;
  const auto look = [&](Pose2 near, float more)
  {
    for (const int gear : {1, -1})
      if (const float* cost = m_costs.find(binOf(near, gear));
          cost && (!least || *cost + more < *least))
        least = *cost + more;
  };
  look(pose, 0.0f);

  if (least)
    return least;

  // Its motions step over bins, so one it came to all round may be empty.
  for (int x = -1; x <= 1; ++x)
    for (int y = -1; y <= 1; ++y)
      for (int turn = -1; turn <= 1; ++turn)
        look({pose.position + m_cell * glm::vec2(x, y),
              pose.heading + HEADING * static_cast<float>(turn)},
             m_solo.floor * m_cell);

  return least;
}

float TurningGuide::beyond() const
{
  return BEYOND * m_startCost.value_or(m_furthest);
}

uint64_t TurningGuide::binOf(Pose2 pose, int gear) const
{
  const glm::vec2 cell = glm::floor(pose.position / m_cell);
  const auto x =
      static_cast<uint64_t>(static_cast<int64_t>(cell.x) + CELL_BIAS);
  const auto y =
      static_cast<uint64_t>(static_cast<int64_t>(cell.y) + CELL_BIAS);
  const auto turned =
      static_cast<int>(std::lround(math::wrapAngle(pose.heading) / HEADING));
  const auto heading = static_cast<uint64_t>((turned + HEADINGS) % HEADINGS);
  return (((x << 21 | y) << 5 | heading) << 1) | (gear < 0 ? 1u : 0u);
}

PlanRequest TurningGuide::soloOf(const RigCheck& rig)
{
  PlanRequest solo = rig.request;
  solo.hitch = 0.0f;
  solo.vehicle.trailer.reset();
  return solo;
}

} // namespace sfs::nav::vehicle
