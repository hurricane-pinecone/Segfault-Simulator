#include "engine/runtime/navigation/clearanceField.h"

#include "engine/runtime/navigation/distanceField.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/grid.h"
#include "engine/runtime/navigation/space.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace sfs::nav
{

namespace
{
/**
 * A hair over a cell's diagonal, in cells: a point in a cell and a surface in
 * a marked cell are each within half a diagonal of their cells' middles.
 */
constexpr float DIAGONAL_SLACK = 1.415f;
} // namespace

ClearanceField::ClearanceField(std::vector<SolidOutline> foot, Kind kind)
    : ClearanceField(std::move(foot), kind, Options{})
{
}

ClearanceField::ClearanceField(std::vector<SolidOutline> foot,
                               Kind kind,
                               const Options& options)
    : m_all(boundsOf(foot)), m_foot(std::move(foot)), m_kind(kind),
      m_options(options), m_scan(m_foot), m_slack(DIAGONAL_SLACK * options.cell)
{
  if (m_foot.empty())
  {
    m_all = {glm::vec2(1.0f), glm::vec2(-1.0f)};
    return;
  }

  m_few = kind == Kind::Bound && m_foot.size() <= options.few;

  if (m_few)
    return;

  const float reach = options.reach;
  m_origin = m_all.lo - reach;
  const float side = options.cell * static_cast<float>(options.tile);
  m_tw = std::max(
      1, static_cast<int>(std::ceil((m_all.hi.x + reach - m_origin.x) / side)));
  m_th = std::max(
      1, static_cast<int>(std::ceil((m_all.hi.y + reach - m_origin.y) / side)));
  const Grid2 grid{.cell = side, .h = m_th, .origin = m_origin, .w = m_tw};
  const std::size_t tiles = grid.cells();

  if (kind == Kind::Bound)
    m_bounds.resize(tiles);
  else
    m_sites.resize(tiles);

  m_made = std::make_unique<std::atomic<bool>[]>(tiles);
  // Which footprints each tile's cells see: those within the reach of it.
  m_near.resize(tiles);

  for (uint32_t k = 0; k < m_foot.size(); ++k)
  {
    const SolidOutline& f = m_foot[k];
    const float r = reachOf(f) + reach + options.cell;
    const CellRange near = grid.rangeOf(f.centre - r, f.centre + r);

    for (int y = near.lo.y; y <= near.hi.y; ++y)
      for (int x = near.lo.x; x <= near.hi.x; ++x)
        m_near[grid.index(x, y)].push_back(k);
  }
}

float ClearanceField::at(glm::vec2 p) const
{
  if (m_all.lo.x > m_all.hi.x)
    return std::numeric_limits<float>::infinity();

  if (m_few)
    return std::max(
        m_scan.nearest(p, [](std::size_t) { return false; }).distance, 0.0f);

  const float cell = m_options.cell;
  const int tile = m_options.tile;
  const float fx = (p.x - m_origin.x) / cell;
  const float fy = (p.y - m_origin.y) / cell;

  if (!(fx >= 0.0f && fy >= 0.0f))
    return glm::length(p - glm::clamp(p, m_all.lo, m_all.hi));

  const int cx = static_cast<int>(fx);
  const int cy = static_cast<int>(fy);

  // Off the tiles: every footprint's within the box round them all.
  if (cx > m_tw * tile - 1 || cy > m_th * tile - 1)
    return glm::length(p - glm::clamp(p, m_all.lo, m_all.hi));

  const std::size_t t = tileAt(cx, cy);
  const float near = m_bounds[t][static_cast<std::size_t>(cy % tile) * tile +
                                 static_cast<std::size_t>(cx % tile)];
  return std::max(0.0f, near - m_slack);
}

bool ClearanceField::clear(glm::vec2 p, float r) const
{
  if (m_all.lo.x > m_all.hi.x)
    return true;

  if (m_few)
    return !m_scan.anyWithin(p, r);

  return at(p) > r;
}

Clearance ClearanceField::room(glm::vec2 p) const
{
  if (m_foot.empty())
    return {};

  const float cell = m_options.cell;
  const int tile = m_options.tile;
  const float reach = m_options.reach;
  const float fx = (p.x - m_origin.x) / cell;
  const float fy = (p.y - m_origin.y) / cell;
  const float lastX = static_cast<float>(m_tw * tile);
  const float lastY = static_cast<float>(m_th * tile);

  // Off the tiles: every footprint's within the box round them all.
  if (!(fx >= 0.0f && fy >= 0.0f && fx < lastX && fy < lastY))
    return {glm::length(p - glm::clamp(p, m_all.lo, m_all.hi))};

  const int cx = static_cast<int>(fx);
  const int cy = static_cast<int>(fy);

  const std::vector<Site>& sites = m_sites[tileAt(cx, cy)];

  if (sites.empty())
    return {reach};

  const Site& s = sites[static_cast<std::size_t>(cy % tile) * tile +
                        static_cast<std::size_t>(cx % tile)];

  if (s.nearest == NONE)
    return {reach};

  // Each cell knows the footprint nearest its middle, which near where two
  // footprints' regions meet may not be the point's: the nearest of the four
  // cells whose middles surround the point is.
  float near = m_scan.distance(s.nearest, p);
  const int x0 = std::clamp(
      static_cast<int>(std::floor(fx - 0.5f)), 0, static_cast<int>(lastX) - 2);
  const int y0 = std::clamp(
      static_cast<int>(std::floor(fy - 0.5f)), 0, static_cast<int>(lastY) - 2);
  uint32_t seen[4] = {s.nearest, NONE, NONE, NONE};
  int count = 1;

  for (int y = y0; y <= y0 + 1; ++y)
    for (int x = x0; x <= x0 + 1; ++x)
    {
      const std::vector<Site>& other = m_sites[tileAt(x, y)];

      if (other.empty())
        continue;

      const uint32_t k = other[static_cast<std::size_t>(y % tile) * tile +
                               static_cast<std::size_t>(x % tile)]
                             .nearest;

      if (k == NONE || std::find(seen, seen + count, k) != seen + count)
        continue;

      seen[count++] = k;
      near = std::min(near, m_scan.distance(k, p));
    }

  if (s.a == NONE)
    return {std::max(near, 0.0f)};

  // Down the middle between the edge's two footprints, half the difference of
  // the distances to them is the distance to it, to sub-cell precision; off
  // the edge's cell the grid's distance to it, less what the cells' middles
  // may be off, is a bound too.
  const float a = m_scan.distance(s.a, p);
  const float b = m_scan.distance(s.b, p);
  return {std::max(0.0f, std::min({near, a, b})),
          std::max(s.edge - m_slack, 0.5f * std::abs(a - b))};
}

void ClearanceField::make(int tx, int ty) const
{
  const float cell = m_options.cell;
  const int tile = m_options.tile;
  const int pad = static_cast<int>(std::ceil(m_options.reach / cell)) + 1;
  const int n = tile + 2 * pad;
  const glm::vec2 lo =
      m_origin + (glm::vec2(static_cast<float>(tx), static_cast<float>(ty)) *
                      static_cast<float>(tile) -
                  static_cast<float>(pad)) *
                     cell;
  const std::size_t t = static_cast<std::size_t>(ty) * m_tw + tx;

  if (m_kind == Kind::Bound)
    makeBound(t, pad, n, lo);
  else
    makeRoom(t, pad, n, lo);
}

void ClearanceField::makeBound(std::size_t t,
                               int pad,
                               int n,
                               glm::vec2 lo) const
{
  thread_local std::vector<SolidOutline> near;
  thread_local std::vector<uint8_t> solid;
  near.clear();

  for (uint32_t k : m_near[t])
    near.push_back(m_foot[k]);

  // Every cell any of them touches: a point of one lies within half a cell's
  // diagonal of its own cell's middle, so its cell is marked.
  const float cell = m_options.cell;
  const int side = m_options.tile;
  rasterOf(near,
           std::numeric_limits<float>::lowest(),
           std::numeric_limits<float>::max(),
           lo,
           cell,
           n,
           n,
           HALF_DIAGONAL * cell,
           solid);
  thread_local std::vector<float> field;
  distanceField(solid, n, n, cell, field);
  std::vector<float>& tile = m_bounds[t];
  tile.resize(static_cast<std::size_t>(side) * side);

  for (int y = 0; y < side; ++y)
    for (int x = 0; x < side; ++x)
      tile[static_cast<std::size_t>(y) * side + x] =
          std::min(field[static_cast<std::size_t>(y + pad) * n + x + pad],
                   m_options.reach);
}

void ClearanceField::makeRoom(std::size_t t, int pad, int n, glm::vec2 lo) const
{
  // A tile with no footprint within the reach stays empty: every read in it
  // is the reach from one, with no edge.
  if (m_near[t].empty())
    return;

  const float cell = m_options.cell;
  const int side = m_options.tile;
  const std::size_t cells = static_cast<std::size_t>(n) * n;
  thread_local std::vector<uint8_t> edges;
  thread_local std::vector<uint32_t> labels;
  thread_local std::vector<int32_t> nearest;
  thread_local std::vector<int32_t> nearestEdge;
  thread_local std::vector<uint32_t> sideA;
  thread_local std::vector<uint32_t> sideB;
  thread_local std::vector<uint8_t> solid;
  thread_local std::vector<float> toEdge;
  thread_local std::vector<float> toSolid;
  labels.assign(cells, NONE);
  solid.assign(cells, 0);

  // Each cell a footprint touches, labelled with the first to come.
  for (uint32_t k : m_near[t])
    forCellsNear(m_foot[k],
                 math::directionOf(m_foot[k].yaw),
                 lo,
                 cell,
                 n,
                 n,
                 HALF_DIAGONAL * cell,
                 [&](std::size_t i)
                 {
                   if (labels[i] == NONE)
                     labels[i] = k;

                   solid[i] = 1;
                 });

  distanceField(solid, n, n, cell, toSolid, &nearest);
  edges.assign(cells, 0);
  sideA.assign(cells, NONE);
  sideB.assign(cells, NONE);
  const float join = m_options.join / cell;
  const auto square = [](int dx, int dy) { return dx * dx + dy * dy; };

  // The integer medial axis: of two neighbouring free cells whose nearest
  // solid cells are more than the join apart, the one nearer the middle between
  // those is on an edge. Only where the window holds every solid nearer than
  // its border, so a solid off it can't be nearer.
  for (int y = 0; y < n; ++y)
    for (int x = 0; x < n; ++x)
    {
      const std::size_t i = static_cast<std::size_t>(y) * n + x;

      for (const glm::ivec2 step : {glm::ivec2(1, 0), glm::ivec2(0, 1)})
      {
        const int x2 = x + step.x;
        const int y2 = y + step.y;

        if (x2 >= n || y2 >= n)
          continue;

        const std::size_t j = static_cast<std::size_t>(y2) * n + x2;

        if (solid[i] || solid[j] || nearest[i] < 0 || nearest[j] < 0 ||
            nearest[i] == nearest[j])
          continue;

        const int fix = nearest[i] % n;
        const int fiy = nearest[i] / n;
        const int fjx = nearest[j] % n;
        const int fjy = nearest[j] / n;

        if (static_cast<float>(square(fix - fjx, fiy - fjy)) <= join * join)
          continue;

        const int di = square(x - fix, y - fiy),
                  dj = square(x2 - fjx, y2 - fjy);
        const int bi = std::min({x, y, n - 1 - x, n - 1 - y});
        const int bj = std::min({x2, y2, n - 1 - x2, n - 1 - y2});

        if (di > bi * bi || dj > bj * bj)
          continue;

        // How far each is off the middle: its distance to the other's nearest
        // less its distance to its own.
        const float offI =
            std::sqrt(static_cast<float>(square(x - fjx, y - fjy))) -
            std::sqrt(static_cast<float>(di));
        const float offJ =
            std::sqrt(static_cast<float>(square(x2 - fix, y2 - fiy))) -
            std::sqrt(static_cast<float>(dj));
        const std::size_t on = offI <= offJ ? i : j;
        edges[on] = 1;
        sideA[on] = labels[static_cast<std::size_t>(nearest[i])];
        sideB[on] = labels[static_cast<std::size_t>(nearest[j])];
      }
    }

  distanceField(edges, n, n, cell, toEdge, &nearestEdge);
  std::vector<Site>& tile = m_sites[t];
  tile.resize(static_cast<std::size_t>(side) * side);

  for (int y = 0; y < side; ++y)
    for (int x = 0; x < side; ++x)
    {
      const std::size_t i = static_cast<std::size_t>(y + pad) * n + x + pad;
      Site& s = tile[static_cast<std::size_t>(y) * side + x];
      s = Site{};

      if (nearest[i] >= 0)
        s.nearest = labels[static_cast<std::size_t>(nearest[i])];

      if (nearestEdge[i] < 0)
        continue;

      const std::size_t e = static_cast<std::size_t>(nearestEdge[i]);
      s.a = sideA[e];
      s.b = sideB[e];
      s.edge = toEdge[i];
    }
}

std::size_t ClearanceField::tileAt(int cx, int cy) const
{
  const int tx = cx / m_options.tile;
  const int ty = cy / m_options.tile;
  const std::size_t t = static_cast<std::size_t>(ty) * m_tw + tx;

  // Made once, by whichever read comes first; never a lock once made:
  // std::call_once takes one global lock a call on some platforms.
  if (!m_made[t].load(std::memory_order_acquire))
  {
    const std::lock_guard lock(m_making);

    if (!m_made[t].load(std::memory_order_relaxed))
    {
      make(tx, ty);
      m_made[t].store(true, std::memory_order_release);
    }
  }

  return t;
}

} // namespace sfs::nav
