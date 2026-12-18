#include "heuristic2d.h"

#include "engine/core/util/minHeap.h"
#include "engine/core/util/stopwatch.h"
#include "engine/runtime/navigation/distanceField.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/grid.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/navigation/vehicle/motions.h"
#include "engine/runtime/navigation/vehicle/vehicleSearch.h"
#include "engine/runtime/navigation/vehicleParams.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

/** The most solids sealing goals off handed back. */
constexpr std::size_t MOST_WALLS = 8;

} // namespace

void HeuristicGround::build(const Motions& rig, Rect area)
{
  frame(rig, area);
  const std::size_t n = m_grid.cells();
  rig.space.raster(m_grid.origin,
                   m_grid.cell,
                   m_grid.w,
                   m_grid.h,
                   std::max(rig.inscribed - HALF_DIAGONAL * m_grid.cell, 0.0f),
                   m_solid);

  // Every other cell's distance to the nearest solid one, the textbook exact
  // transform the coarse graph's clearance is made by too: the cells the room
  // may be short in are read off it, never rastered again.
  distanceField(m_solid, m_grid.w, m_grid.h, m_grid.cell, m_clear);

  if (!rig.cost)
  {
    m_factor.assign(n, 1.0f);
    return;
  }

  const Stopwatch t0;
  rig.groundBounds(m_grid.origin, m_grid.cell, m_grid.w, m_grid.h, m_factor);
  CheckStats& stats = checkStats();
  ++stats.costs;
  stats.costMs += t0.milliseconds();
}

void HeuristicGround::frame(const Motions& rig, Rect area)
{
  m_grid.cell = rig.request.tunables.heuristicCell;
  m_grid.origin = area.lo;
  m_grid.w = std::max(
      1, static_cast<int>(std::ceil((area.hi.x - area.lo.x) / m_grid.cell)));
  m_grid.h = std::max(
      1, static_cast<int>(std::ceil((area.hi.y - area.lo.y) / m_grid.cell)));
}

void ObstacleHeuristic::build(const Motions& rig,
                              std::shared_ptr<const HeuristicGround> over,
                              const std::vector<Pose2>& goals)
{
  m_ground = std::move(over);

  if (goals.empty())
  {
    m_none = true;
    return;
  }

  m_factor = m_ground->factor();

  if (rig.room > 0.0f)
    priceRoom(rig);

  spread(goals, std::max(rig.request.vehicle.topSpeed, LEAST_SPEED));
}

bool ObstacleHeuristic::sealedFrom(const Motions& rig,
                                   std::span<const Pose2> goals,
                                   glm::vec2 start,
                                   std::vector<Space::Hit>& walls) const
{
  walls.clear();

  if (m_none || !m_ground)
    return false;

  const Grid2& g = m_ground->grid();
  const std::vector<uint8_t>& solid = m_ground->solid();
  const std::vector<float>& factor = m_ground->factor();
  const glm::ivec2 from = g.cellOf(start);

  if (solid.empty() || factor.size() != solid.size() || !g.contains(from))
    return false;

  // Each cell: unseen, reached, a solid wall met (to be confirmed), or a wall
  // confirmed (solid, or barred ground).
  enum : uint8_t
  {
    UNSEEN,
    REACHED,
    WALL,
    CONFIRMED
  };

  thread_local std::vector<uint8_t> state;
  thread_local std::vector<uint32_t> reached;
  thread_local std::vector<uint32_t> met;
  state.assign(g.cells(), UNSEEN);
  reached.clear();
  met.clear();

  for (const Pose2& goal : goals)
  {
    const glm::ivec2 c = g.cellOf(goal.position);

    if (!g.contains(c))
      return false;

    const std::size_t i = g.index(c.x, c.y);

    if (!solid[i] && std::isfinite(factor[i]) && !state[i])
    {
      state[i] = REACHED;
      reached.push_back(static_cast<uint32_t>(i));
    }
  }

  if (reached.empty())
    return false;

  const std::optional<Box3> probe = wallProbe(rig, g.cell);
  const std::shared_ptr<const void> prepared =
      probe ? rig.space.prepare(std::span<const Box3>(&*probe, 1), 0.0f, 0.0f)
            : nullptr;
  std::vector<std::pair<float, Space::Hit>> hits;
  std::size_t q = 0;

  // A breadth-first spread over the cells the reference point may be on. Any
  // way of the rig's moves its reference point from one such cell to one next
  // to it, a step being shorter than a cell, so cells next to each other, the
  // diagonals too, are joined. The solid raster may mark a cell the rig can
  // stand on, such as under a roof, so a solid cell the spread is sealed by
  // is checked exactly before it counts, and spread through when it isn't
  // one.
  for (;;)
  {
    for (; q < reached.size(); ++q)
    {
      const int x = static_cast<int>(reached[q] % static_cast<uint32_t>(g.w));
      const int y = static_cast<int>(reached[q] / static_cast<uint32_t>(g.w));

      if (std::abs(x - from.x) <= 1 && std::abs(y - from.y) <= 1)
        return false;

      for (int k = 0; k < 8; ++k)
      {
        const int nx = x + NEIGHBOUR_X[k], ny = y + NEIGHBOUR_Y[k];

        if (!g.contains({nx, ny}))
          return false;

        const std::size_t j = g.index(nx, ny);

        if (state[j] != UNSEEN)
          continue;

        if (!std::isfinite(factor[j]))
        {
          state[j] = CONFIRMED;
          continue;
        }

        if (solid[j])
        {
          state[j] = WALL;
          met.push_back(static_cast<uint32_t>(j));
          continue;
        }

        state[j] = REACHED;
        reached.push_back(static_cast<uint32_t>(j));
      }
    }

    // The solid walls met, each checked once: a probe within the reference
    // point's reach from anywhere in the cell that meets a solid in the band
    // of the rig's box round the point.
    for (const uint32_t j : met)
    {
      const int x = static_cast<int>(j % static_cast<uint32_t>(g.w));
      const int y = static_cast<int>(j / static_cast<uint32_t>(g.w));
      const glm::vec2 c = g.centreOf(x, y);
      const std::optional<Space::Hit> h =
          prepared ? rig.space.hit(prepared.get(), Pose2{c, 0.0f})
                   : std::nullopt;

      if (h)
      {
        state[j] = CONFIRMED;
        hits.emplace_back(glm::length(c - start), *h);
        continue;
      }

      state[j] = REACHED;
      reached.push_back(j);
    }

    met.clear();

    if (q == reached.size())
      break;
  }

  // What seals it off, nearest the start first, each solid once.
  std::sort(hits.begin(),
            hits.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });

  for (const auto& [d, h] : hits)
  {
    if (walls.size() >= MOST_WALLS)
      break;

    if (std::none_of(walls.begin(),
                     walls.end(),
                     [&](const Space::Hit& w) { return w.id == h.id; }))
      walls.push_back(h);
  }

  return true;
}

void ObstacleHeuristic::priceRoom(const Motions& rig)
{
  const Grid2& g = m_ground->grid();
  const std::vector<uint8_t>& solid = m_ground->solid();
  const std::vector<float>& clear = m_ground->clear();
  const Stopwatch t0;
  // A solid within the inscribed half width and the room of a cell's middle
  // is within a solid cell's middle and a half diagonal more of it, as a
  // solid point's own cell is solid.
  const float near = rig.room + HALF_DIAGONAL * g.cell +
                     std::max(HALF_DIAGONAL * g.cell, rig.inscribed);

  for (int y = 0; y < g.h; ++y)
    for (int x = 0; x < g.w; ++x)
    {
      const std::size_t i = g.index(x, y);

      if (clear[i] > near || solid[i] || !std::isfinite(m_factor[i]))
        continue;

      m_factor[i] *= rig.roomAround(g.centreOf(x, y));
    }

  checkStats().roomMs += t0.milliseconds();
}

void ObstacleHeuristic::spread(const std::vector<Pose2>& goals, float speed)
{
  const Grid2& g = m_ground->grid();
  const std::vector<uint8_t>& solid = m_ground->solid();
  const std::size_t n = g.cells();
  m_secs.assign(n, UNKNOWN);
  m_metres.assign(n, UNKNOWN);
  thread_local std::vector<std::pair<float, uint32_t>> heap;
  MinHeap<std::pair<float, uint32_t>> open(heap);

  // A goal's cell is where the wavefront starts even when the raster marks
  // it solid: a goal against a wall is still the goal.
  for (const Pose2& goal : goals)
  {
    const glm::ivec2 c = g.cellOf(goal.position);

    if (!g.contains(c))
      continue;

    const auto i = static_cast<uint32_t>(g.index(c.x, c.y));
    m_secs[i] = 0.0f;
    m_metres[i] = 0.0f;
    open.push({0.0f, i});
  }

  while (!open.empty())
  {
    const auto [d, c] = open.pop();

    if (d > m_secs[c])
      continue;

    const int x = static_cast<int>(c) % g.w;
    const int y = static_cast<int>(c) / g.w;

    for (int k = 0; k < 8; ++k)
    {
      const int nx = x + NEIGHBOUR_X[k];
      const int ny = y + NEIGHBOUR_Y[k];

      if (!g.contains({nx, ny}))
        continue;

      const auto j = static_cast<uint32_t>(g.index(nx, ny));

      if (solid[j])
        continue;

      const float len = (k < 4 ? 1.0f : SQRT2) * g.cell;
      const float fac = std::min(m_factor[c], m_factor[j]);
      const float nd = d + len * (std::isfinite(fac) ? fac : 1.0f) / speed;

      if (nd >= m_secs[j])
        continue;

      m_secs[j] = nd;
      m_metres[j] = m_metres[c] + len;
      open.push({nd, j});
    }
  }
}

std::optional<Box3> ObstacleHeuristic::wallProbe(const Motions& rig, float cell)
{
  // Anywhere in the cell, the reference point is within HALF_DIAGONAL cells
  // of its middle, so a solid within `reach` of the middle is within the
  // inscribed half width of it: inside the rig's box round the point, in that
  // box's height band. The probe is the square inside that circle.
  const float reach = rig.inscribed - HALF_DIAGONAL * cell;
  const auto round = std::find_if(rig.boxes.begin(),
                                  rig.boxes.end(),
                                  [](const Box3& b) {
                                    return b.back <= 0.0f && b.front >= 0.0f &&
                                           std::abs(b.shift) <= b.half;
                                  });

  if (reach <= 0.0f || round == rig.boxes.end())
    return std::nullopt;

  const float half = reach / SQRT2;
  return Box3{.back = -half,
              .bottom = round->bottom,
              .front = half,
              .half = half,
              .shift = 0.0f,
              .top = round->top};
}

std::shared_ptr<const ObstacleHeuristic>
obstacleFor(const Motions& rig,
            Rect area,
            const std::vector<Pose2>& goals,
            HeuristicCache* cache)
{
  std::shared_ptr<const HeuristicGround> ground;

  if (cache)
  {
    const std::lock_guard lock(cache->mutex);

    for (const HeuristicCache::Obstacle& o : cache->obstacles)
      if (o.area == area && o.goals == goals)
        return o.map;

    for (const HeuristicCache::Ground& g : cache->grounds)
      if (g.area == area)
        ground = g.ground;
  }

  // Built outside the lock: two plans building the same at once build the
  // same.
  if (!ground)
  {
    auto made = std::make_shared<HeuristicGround>();

    if (goals.empty())
      made->frame(rig, area);
    else
      made->build(rig, area);

    ground = std::move(made);

    if (cache && !goals.empty())
    {
      const std::lock_guard lock(cache->mutex);

      if (cache->grounds.size() >= HeuristicCache::MOST)
        cache->grounds.erase(cache->grounds.begin());

      cache->grounds.push_back({.area = area, .ground = ground});
    }
  }

  auto map = std::make_shared<ObstacleHeuristic>();
  map->build(rig, std::move(ground), goals);

  if (cache)
  {
    const std::lock_guard lock(cache->mutex);

    if (cache->obstacles.size() >= HeuristicCache::MOST)
      cache->obstacles.erase(cache->obstacles.begin());

    cache->obstacles.push_back({.area = area, .goals = goals, .map = map});
  }

  return map;
}

} // namespace sfs::nav::vehicle
