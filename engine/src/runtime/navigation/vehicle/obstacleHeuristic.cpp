#include "obstacleHeuristic.h"

#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/grid.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/rig.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <span>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

/** A cost never reached. */
constexpr float NEVER = std::numeric_limits<float>::infinity();

} // namespace

float ObstacleHeuristic::at(glm::vec2 p)
{
  if (m_goals.empty())
    return 0.0f;

  const int64_t cell = m_grid.indexOf(p);

  if (cell < 0)
    return NEVER;

  const auto c = static_cast<uint32_t>(cell);
  settle(c);

  if (m_stamps[c] != m_stamp + 1)
    return NEVER;

  // Kept on the low side of any way of the rig: an 8-connected way
  // overstates the line it stands for, and the pose and the goal may each be
  // anywhere in their cells.
  const float ends = OCTILE_END_CELLS * m_grid.cell * m_made.floor;
  return std::max(m_g[c] / OCTILE_OVER - ends, 0.0f);
}

void ObstacleHeuristic::blockersInto(std::vector<Hit>& out) const
{
  out.clear();

  if (!m_rig)
    return;

  /** A shut cell bordering the reached ones, and how far it is from the start.
   */
  struct Edge
  {
    /** Its index. */
    uint32_t cell = 0;
    /** Its squared distance from the start. */
    float d2 = 0.0f;
  };

  std::vector<Edge> edges;

  for (const uint32_t c : m_closed)
  {
    const int x = static_cast<int>(c % static_cast<uint32_t>(m_grid.w));
    const int y = static_cast<int>(c / static_cast<uint32_t>(m_grid.w));

    for (int k = 0; k < 8; ++k)
    {
      const glm::ivec2 n(x + NEIGHBOUR_X[k], y + NEIGHBOUR_Y[k]);

      if (!m_grid.contains(n))
        continue;

      const auto ni = static_cast<uint32_t>(m_grid.index(n.x, n.y));
      const std::size_t block = static_cast<std::size_t>(n.y / BLOCK) *
                                    static_cast<std::size_t>(m_blocksW) +
                                static_cast<std::size_t>(n.x / BLOCK);

      if (m_blockStamp[block] != m_stamp || std::isfinite(m_price[ni]))
        continue;

      const glm::vec2 d = m_grid.centreOf(n.x, n.y) - m_startAt;
      edges.push_back({.cell = ni, .d2 = glm::dot(d, d)});
    }
  }

  std::ranges::sort(edges,
                    [](const Edge& a, const Edge& b)
                    { return a.d2 != b.d2 ? a.d2 < b.d2 : a.cell < b.cell; });
  const RigCheck& rig = *m_rig;
  const float slack = rig.map ? rig.map->slack() : 0.0f;
  const float reach = rig.inscribed + HALF_DIAGONAL * m_grid.cell +
                      2.0f * slack + DISTANCE_STEP;
  uint32_t last = std::numeric_limits<uint32_t>::max();

  for (const Edge& e : edges)
  {
    if (out.size() >= BLOCKER_MOST)
      break;

    if (e.cell == last)
      continue;

    last = e.cell;
    const glm::vec2 centre = m_grid.centreOf(
        static_cast<int>(e.cell % static_cast<uint32_t>(m_grid.w)),
        static_cast<int>(e.cell / static_cast<uint32_t>(m_grid.w)));
    const Rect around{.lo = centre - reach, .hi = centre + reach};
    const auto add = [&](uint32_t, const Shape& shape)
    {
      if (out.size() >= BLOCKER_MOST)
        return;

      if (std::ranges::any_of(
              out, [&](const Hit& h) { return h.id == shape.entity; }))
        return;

      out.push_back({.id = shape.entity, .part = shape.part, .point = centre});
    };

    if (rig.map)
      rig.map->forShapesIn(around, add);

    if (rig.overlay)
      rig.overlay->forShapesIn(around, add);
  }
}

std::size_t ObstacleHeuristic::bytes() const
{
  return m_blockStamp.capacity() * sizeof(uint32_t) +
         m_closed.capacity() * sizeof(uint32_t) +
         m_g.capacity() * sizeof(float) + m_ground.capacity() * sizeof(float) +
         m_open.capacity() * sizeof(Open) +
         m_path.capacity() * sizeof(uint32_t) +
         m_price.capacity() * sizeof(float) +
         m_stamps.capacity() * sizeof(uint32_t);
}

void ObstacleHeuristic::reset(const RigCheck& rig,
                              const Rect& area,
                              float cell,
                              std::span<const Pose2> goals,
                              glm::vec2 start,
                              bool startTouching)
{
  const Tunables& t = rig.request.tunables;
  const Made made{.area = area,
                  .cell = cell,
                  .cost = rig.cost,
                  .costPenalty = rig.costs.costPenalty,
                  .costScaling = t.costScaling,
                  .floor = std::max(rig.floor, 0.0f),
                  .inscribed = rig.inscribed,
                  .map = rig.map,
                  .mapRevision = rig.map ? rig.map->revision() : 0,
                  .mode = rig.request.mode,
                  .overlay = rig.overlay,
                  .room = std::max(t.room, 0.0f),
                  .top = rig.top};

  // A pointer is the same thing only while what it was made from lives on.
  const bool alive = (!made.map || !m_madeMap.expired()) &&
                     (!made.overlay || !m_madeOverlay.expired()) &&
                     (!made.cost || !m_madeCost.expired());
  const bool same = m_keepable && !startTouching && alive && made == m_made;

  // The grid: the area at the cells asked for, coarser when they'd be too
  // many.
  const glm::vec2 size = glm::max(area.hi - area.lo, glm::vec2(0.0f));
  float c = std::max(cell, 0.05f);
  c = std::max(
      c, std::sqrt(size.x * size.y / static_cast<float>(MOST_CELLS)) * 1.01f);
  Grid2 grid{.cell = c,
             .h = std::max(1, static_cast<int>(std::ceil(size.y / c))),
             .origin = area.lo,
             .w = std::max(1, static_cast<int>(std::ceil(size.x / c)))};

  std::vector<uint32_t> goalCells;
  goalCells.reserve(goals.size());

  for (const Pose2& g : goals)
  {
    const int64_t i = grid.indexOf(g.position);

    if (i >= 0 && std::ranges::find(goalCells, static_cast<uint32_t>(i)) ==
                      goalCells.end())
      goalCells.push_back(static_cast<uint32_t>(i));
  }

  m_rig = &rig;
  m_startAt = start;
  m_start = grid.cellOf(start);

  // Kept: what's settled stays, the open cells aimed at the new start.
  if (same && goalCells == m_goals && grid.cell == m_grid.cell &&
      grid.w == m_grid.w && grid.h == m_grid.h && !opensNearStart(start))
  {
    for (Open& o : m_open)
      o.f = o.g + toStart(o.cell);

    std::ranges::make_heap(m_open, std::greater<>());
    return;
  }

  m_made = made;
  m_madeCost = rig.request.cost;
  m_madeMap = rig.request.map;
  m_madeOverlay = rig.request.overlay;
  m_keepable = !startTouching;
  m_startTouching = startTouching;
  m_grid = grid;
  m_goals = std::move(goalCells);
  m_blocksW = (m_grid.w + BLOCK - 1) / BLOCK;
  const int blocksH = (m_grid.h + BLOCK - 1) / BLOCK;

  // A new generation makes every stamp stale; at the counter's end they're
  // all cleared once.
  if (m_stamp >= std::numeric_limits<uint32_t>::max() - 4)
  {
    std::ranges::fill(m_stamps, 0u);
    std::ranges::fill(m_blockStamp, 0u);
    m_stamp = 0;
  }

  m_stamp += 2;
  const std::size_t cells = m_grid.cells();

  if (m_stamps.size() < cells)
  {
    m_stamps.resize(cells, 0);
    m_g.resize(cells, 0.0f);
    m_price.resize(cells, 0.0f);
  }

  const std::size_t blocks =
      static_cast<std::size_t>(m_blocksW) * static_cast<std::size_t>(blocksH);

  if (m_blockStamp.size() < blocks)
    m_blockStamp.resize(blocks, 0);

  m_closed.clear();
  m_open.clear();

  for (const uint32_t g : m_goals)
  {
    m_g[g] = 0.0f;
    m_stamps[g] = m_stamp;
    m_open.push_back({.cell = g, .f = toStart(g), .g = 0.0f});
  }

  std::ranges::make_heap(m_open, std::greater<>());
}

int ObstacleHeuristic::routeInto(Pose2 start,
                                 std::span<const Pose2> goals,
                                 std::vector<RouteCorner>& out)
{
  out.clear();
  m_path.clear();
  const int64_t first = m_grid.indexOf(start.position);

  if (m_goals.empty() || first < 0)
    return -1;

  auto cell = static_cast<uint32_t>(first);
  settle(cell);

  if (m_stamps[cell] != m_stamp + 1)
    return -1;

  // Down the field to a goal's cell, each step to the neighbour the cell's
  // cost came from: the one whose cost and the step's price come to least,
  // its cost below the cell's so the descent never turns back. Each open
  // neighbour is settled first, so the route is the same whatever an earlier
  // plan left settled.
  const auto w = static_cast<uint32_t>(m_grid.w);
  m_path.push_back(cell);

  while (std::ranges::find(m_goals, cell) == m_goals.end())
  {
    const int x = static_cast<int>(cell % w);
    const int y = static_cast<int>(cell / w);
    const float here = priceOf(cell);
    uint32_t next = cell;
    float least = NEVER;

    for (int k = 0; k < 8; ++k)
    {
      const glm::ivec2 n(x + NEIGHBOUR_X[k], y + NEIGHBOUR_Y[k]);

      if (!m_grid.contains(n))
        continue;

      const auto ni = static_cast<uint32_t>(m_grid.index(n.x, n.y));
      const float there = priceOf(ni);
      const bool goalCell = std::ranges::find(m_goals, ni) != m_goals.end();

      // A goal's cell is open whatever it holds.
      if (!std::isfinite(there) && !goalCell)
        continue;

      settle(ni);

      if (m_stamps[ni] != m_stamp + 1 || m_g[ni] >= m_g[cell])
        continue;

      const float length = (k < 4 ? 1.0f : SQRT2) * m_grid.cell;
      const float through = m_g[ni] + length * std::min(here, there);

      if (through < least)
      {
        least = through;
        next = ni;
      }
    }

    if (next == cell || m_path.size() > m_grid.cells())
    {
      m_path.clear();
      return -1;
    }

    cell = next;
    m_path.push_back(cell);
  }

  int goal = -1;

  for (std::size_t i = 0; i < goals.size() && goal < 0; ++i)
    if (m_grid.indexOf(goals[i].position) == static_cast<int64_t>(cell))
      goal = static_cast<int>(i);

  if (goal < 0)
  {
    m_path.clear();
    return -1;
  }

  // Its corners: from each, on past the cells a straight line reaches no
  // dearer than the route between them.
  const Pose2& end = goals[static_cast<std::size_t>(goal)];
  const std::size_t last = m_path.size() - 1;
  const auto pointOf = [&](std::size_t k)
  {
    if (k == 0)
      return start.position;

    if (k == last)
      return end.position;

    return m_grid.centreOf(
        static_cast<int>(m_path[k] % w), static_cast<int>(m_path[k] / w));
  };
  out.push_back({.pose = start, .s = 0.0f});
  std::size_t from = 0;

  // The route's costs are from cell centres, its ends anywhere in their
  // cells: a cell's worth at the cheapest price is let off for that.
  const float slack = m_grid.cell * m_made.floor;

  while (from < last)
  {
    std::size_t to = from + 1;

    while (to < last && sight(pointOf(from),
                              pointOf(to + 1),
                              m_g[m_path[from]] - m_g[m_path[to + 1]] + slack))
      ++to;

    const glm::vec2 p = pointOf(to);
    out.push_back(
        {.pose = {p, 0.0f},
         .s = out.back().s + glm::distance(out.back().pose.position, p)});
    from = to;
  }

  if (out.size() == 1)
    out.push_back(
        {.pose = end, .s = glm::distance(start.position, end.position)});

  for (std::size_t k = 1; k + 1 < out.size(); ++k)
    faceCorner(out, k);

  out.back().pose = end;
  return goal;
}

float ObstacleHeuristic::cellPrice(int x, int y, float ground) const
{
  if (!std::isfinite(ground))
    return NEVER;

  const RigCheck& rig = *m_rig;
  const glm::vec2 centre = m_grid.centreOf(x, y);
  const float halfDiagonal = HALF_DIAGONAL * m_grid.cell;
  const bool nearStart = m_startTouching && glm::distance(centre, m_startAt) <=
                                                ESCAPE_REACH + halfDiagonal;

  // The most the reference point anywhere in the cell can be from a solid:
  // the stored distance at its middle, out by its rounding either way and
  // half the cell's diagonal. Less than the inscribed radius, it touches
  // wherever it is in the cell.
  float far = NEVER;

  if (rig.map)
  {
    const float out = 2.0f * rig.map->slack() + halfDiagonal + DISTANCE_STEP;
    const float ground2d = rig.map->distance(centre) + out;
    const float overhead = rig.map->overheadClearance(centre, rig.top) + out;

    if (!nearStart && std::min(ground2d, overhead) < rig.inscribed)
      return NEVER;

    far = ground2d;
  }

  if (rig.overlay && !rig.overlay->empty())
  {
    const float most = rig.inscribed + m_made.room + halfDiagonal;
    const float others = rig.overlay->distance(centre, most) + halfDiagonal;

    if (!nearStart && others < rig.inscribed)
      return NEVER;

    far = std::min(far, others);
  }

  // The inflation's least there, priced as the search prices a pose
  // (RigCheck::inflationAt()): the rig's body holds the disc of its
  // inscribed radius round its reference point, and its cover's discs cover
  // the body, so one of them comes as near a solid as that disc's edge does.
  // The pose's clearance is at most the point's distance less the inscribed
  // radius, and it costs at least what that clearance costs.
  const float clearance = far - rig.inscribed;
  const float inflation =
      m_made.room > 0.0f && clearance < m_made.room
          ? std::exp(-m_made.costScaling * std::max(clearance, 0.0f))
          : 0.0f;
  return ground * (1.0f + m_made.costPenalty * inflation);
}

void ObstacleHeuristic::layBlock(std::size_t block)
{
  const int x0 =
      static_cast<int>(block % static_cast<std::size_t>(m_blocksW)) * BLOCK;
  const int y0 =
      static_cast<int>(block / static_cast<std::size_t>(m_blocksW)) * BLOCK;
  const int w = std::min(BLOCK, m_grid.w - x0);
  const int h = std::min(BLOCK, m_grid.h - y0);
  const glm::vec2 origin =
      m_grid.origin +
      glm::vec2(static_cast<float>(x0), static_cast<float>(y0)) * m_grid.cell;
  m_rig->groundBounds(origin, m_grid.cell, w, h, m_ground);

  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x)
    {
      const float ground =
          m_ground[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                   static_cast<std::size_t>(x)];
      m_price[m_grid.index(x0 + x, y0 + y)] = cellPrice(x0 + x, y0 + y, ground);
    }

  m_blockStamp[block] = m_stamp;
}

bool ObstacleHeuristic::opensNearStart(glm::vec2 start)
{
  if (!m_rig->cost)
    return false;

  const float reach = ESCAPE_REACH + 2.0f * m_grid.cell;
  const CellRange r = m_grid.rangeOf(start - reach, start + reach);
  const int w = r.hi.x - r.lo.x + 1;
  const int h = r.hi.y - r.lo.y + 1;

  if (w <= 0 || h <= 0)
    return false;

  const glm::vec2 origin = m_grid.origin + glm::vec2(r.lo) * m_grid.cell;
  m_rig->groundBounds(origin, m_grid.cell, w, h, m_ground);

  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x)
    {
      const int cx = r.lo.x + x;
      const int cy = r.lo.y + y;
      const std::size_t i = m_grid.index(cx, cy);
      const std::size_t block = static_cast<std::size_t>(cy / BLOCK) *
                                    static_cast<std::size_t>(m_blocksW) +
                                static_cast<std::size_t>(cx / BLOCK);

      if (m_blockStamp[block] != m_stamp || std::isfinite(m_price[i]))
        continue;

      const float ground =
          m_ground[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                   static_cast<std::size_t>(x)];

      if (std::isfinite(cellPrice(cx, cy, ground)))
        return true;
    }

  return false;
}

float ObstacleHeuristic::priceOf(uint32_t cell)
{
  const auto w = static_cast<uint32_t>(m_grid.w);
  const std::size_t block = static_cast<std::size_t>((cell / w) / BLOCK) *
                                static_cast<std::size_t>(m_blocksW) +
                            static_cast<std::size_t>((cell % w) / BLOCK);

  if (m_blockStamp[block] != m_stamp)
    layBlock(block);

  return m_price[cell];
}

void ObstacleHeuristic::settle(uint32_t target)
{
  const auto w = static_cast<uint32_t>(m_grid.w);

  while (m_stamps[target] != m_stamp + 1 && !m_open.empty())
  {
    std::ranges::pop_heap(m_open, std::greater<>());
    const Open o = m_open.back();
    m_open.pop_back();

    // A cell settled already, or reached more cheaply since: lazy deletion.
    if (m_stamps[o.cell] != m_stamp || o.g != m_g[o.cell])
      continue;

    m_stamps[o.cell] = m_stamp + 1;
    m_closed.push_back(o.cell);
    const int x = static_cast<int>(o.cell % w);
    const int y = static_cast<int>(o.cell / w);
    // A goal's cell is open whatever it holds, so a step from it pays its
    // neighbour's price.
    const float here = priceOf(o.cell);

    for (int k = 0; k < 8; ++k)
    {
      const glm::ivec2 n(x + NEIGHBOUR_X[k], y + NEIGHBOUR_Y[k]);

      if (!m_grid.contains(n))
        continue;

      const auto ni = static_cast<uint32_t>(m_grid.index(n.x, n.y));

      if (m_stamps[ni] == m_stamp + 1)
        continue;

      const float there = priceOf(ni);

      if (!std::isfinite(there))
        continue;

      // The step's price is the cheaper end's: the way between them may
      // cross either cell's ground.
      const float length = (k < 4 ? 1.0f : SQRT2) * m_grid.cell;
      const float g = o.g + length * std::min(here, there);

      if (m_stamps[ni] == m_stamp && m_g[ni] <= g)
        continue;

      m_g[ni] = g;
      m_stamps[ni] = m_stamp;
      m_open.push_back({.cell = ni, .f = g + toStart(ni), .g = g});
      std::ranges::push_heap(m_open, std::greater<>());
    }
  }
}

bool ObstacleHeuristic::sight(glm::vec2 a, glm::vec2 b, float most)
{
  // The cells the line crosses, each with the metres of the line in it
  // (Amanatides and Woo's traversal), each priced as a step of the route is,
  // at the cheaper of it and the cell before.
  const glm::vec2 ga = (a - m_grid.origin) / m_grid.cell;
  const glm::vec2 gb = (b - m_grid.origin) / m_grid.cell;
  const glm::vec2 d = gb - ga;
  const float length = glm::distance(a, b);
  glm::ivec2 c(
      static_cast<int>(std::floor(ga.x)), static_cast<int>(std::floor(ga.y)));
  const glm::ivec2 cb(
      static_cast<int>(std::floor(gb.x)), static_cast<int>(std::floor(gb.y)));
  const glm::ivec2 step(d.x > 0.0f ? 1 : -1, d.y > 0.0f ? 1 : -1);
  const auto firstCross = [](float from, int at, int dir, float delta)
  {
    if (std::abs(delta) < 1e-9f)
      return NEVER;

    const float edge = static_cast<float>(at + (dir > 0 ? 1 : 0));
    return (edge - from) / delta;
  };
  glm::vec2 cross(
      firstCross(ga.x, c.x, step.x, d.x), firstCross(ga.y, c.y, step.y, d.y));
  const glm::vec2 every(std::abs(d.x) < 1e-9f ? NEVER : 1.0f / std::abs(d.x),
                        std::abs(d.y) < 1e-9f ? NEVER : 1.0f / std::abs(d.y));

  if (!m_grid.contains(c) || !m_grid.contains(cb))
    return false;

  const auto ia = static_cast<uint32_t>(m_grid.index(c.x, c.y));
  const auto ib = static_cast<uint32_t>(m_grid.index(cb.x, cb.y));
  float before = priceOf(ia);
  float cost = 0.0f;
  float t = 0.0f;
  const int mostCells = std::abs(cb.x - c.x) + std::abs(cb.y - c.y) + 1;

  for (int visited = 0; visited < mostCells; ++visited)
  {
    if (!m_grid.contains(c))
      return false;

    const auto i = static_cast<uint32_t>(m_grid.index(c.x, c.y));
    const float price = priceOf(i);

    // Only the line's own ends may stand in a shut cell: a goal's cell is
    // open whatever it holds.
    if (!std::isfinite(price) && i != ia && i != ib)
      return false;

    const float leave = std::min({cross.x, cross.y, 1.0f});
    cost += (leave - t) * length * std::min(price, before);

    if (cost > most * (1.0f + 1e-4f) + 1e-4f)
      return false;

    if (leave >= 1.0f)
      break;

    before = price;
    t = leave;

    if (cross.x < cross.y)
    {
      c.x += step.x;
      cross.x += every.x;
    }
    else
    {
      c.y += step.y;
      cross.y += every.y;
    }
  }

  return true;
}

float ObstacleHeuristic::toStart(uint32_t cell) const
{
  const auto w = static_cast<uint32_t>(m_grid.w);
  const float dx =
      std::abs(static_cast<float>(static_cast<int>(cell % w) - m_start.x));
  const float dy =
      std::abs(static_cast<float>(static_cast<int>(cell / w) - m_start.y));
  const float octile = std::max(dx, dy) + SQRT2_LESS_ONE * std::min(dx, dy);
  return octile * m_grid.cell * m_made.floor;
}

void faceCorner(std::vector<RouteCorner>& route, std::size_t k)
{
  const glm::vec2 in = route[k].pose.position - route[k - 1].pose.position;
  const glm::vec2 on = route[k + 1].pose.position - route[k].pose.position;
  const glm::vec2 inDir =
      glm::length(in) > 1e-6f ? glm::normalize(in) : glm::vec2(0.0f);
  const glm::vec2 onDir =
      glm::length(on) > 1e-6f ? glm::normalize(on) : glm::vec2(0.0f);
  const glm::vec2 mean = inDir + onDir;
  const glm::vec2 facing = glm::length(mean) > 1e-3f ? mean : onDir;
  route[k].pose.heading = std::atan2(facing.y, facing.x);
}

} // namespace sfs::nav::vehicle
