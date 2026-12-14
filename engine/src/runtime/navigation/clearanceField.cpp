#include "engine/runtime/navigation/clearanceField.h"

#include "engine/runtime/navigation/distanceField.h"
#include "engine/runtime/navigation/geometry.h"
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

ClearanceField::ClearanceField(std::vector<SolidOutline> foot, Kind kind)
    : m_kind(kind)
{
  if (foot.empty())
    return;

  m_all = {glm::vec2(std::numeric_limits<float>::max()),
           glm::vec2(std::numeric_limits<float>::lowest())};

  for (const SolidOutline& f : foot)
  {
    m_all.lo = glm::min(m_all.lo, f.centre - reachOf(f));
    m_all.hi = glm::max(m_all.hi, f.centre + reachOf(f));
  }

  if (kind == Kind::Bound && foot.size() <= FEW)
  {
    m_few.reserve(foot.size());

    for (const SolidOutline& f : foot)
      m_few.push_back(
          {.axis = math::directionOf(f.yaw), .reach = reachOf(f), .solid = f});

    return;
  }

  m_foot = std::move(foot);
  m_axes.reserve(m_foot.size());

  for (const SolidOutline& f : m_foot)
    m_axes.push_back(math::directionOf(f.yaw));

  m_origin = m_all.lo - REACH;
  const float side = CELL * static_cast<float>(TILE);
  m_tw = std::max(
      1, static_cast<int>(std::ceil((m_all.hi.x + REACH - m_origin.x) / side)));
  m_th = std::max(
      1, static_cast<int>(std::ceil((m_all.hi.y + REACH - m_origin.y) / side)));
  const std::size_t tiles = static_cast<std::size_t>(m_tw) * m_th;

  if (kind == Kind::Bound)
    m_bounds.resize(tiles);
  else
    m_sites.resize(tiles);

  m_made = std::make_unique<std::atomic<bool>[]>(tiles);
  // Which footprints each tile's cells see: those within REACH of it.
  m_near.resize(tiles);

  for (uint32_t k = 0; k < m_foot.size(); ++k)
  {
    const SolidOutline& f = m_foot[k];
    const float r = reachOf(f) + REACH + CELL;
    const glm::ivec2 lo =
        glm::ivec2(glm::floor((f.centre - r - m_origin) / side));
    const glm::ivec2 hi =
        glm::ivec2(glm::floor((f.centre + r - m_origin) / side));

    for (int y = std::max(lo.y, 0); y <= std::min(hi.y, m_th - 1); ++y)
      for (int x = std::max(lo.x, 0); x <= std::min(hi.x, m_tw - 1); ++x)
        m_near[static_cast<std::size_t>(y) * m_tw + x].push_back(k);
  }
}

float ClearanceField::at(glm::vec2 p) const
{
  if (m_all.lo.x > m_all.hi.x)
    return std::numeric_limits<float>::infinity();

  if (!m_few.empty())
  {
    float least = std::numeric_limits<float>::infinity();

    // Each one's circle first: one further than the nearest so far by its
    // reach is no nearer.
    for (const Few& f : m_few)
    {
      const glm::vec2 d = p - f.solid.centre;
      const float out = least + f.reach;

      if (glm::dot(d, d) <= out * out)
        least = std::min(least, distanceTo(f.solid, f.axis, p));
    }

    return std::max(least, 0.0f);
  }

  const float fx = (p.x - m_origin.x) / CELL;
  const float fy = (p.y - m_origin.y) / CELL;

  if (!(fx >= 0.0f && fy >= 0.0f))
    return glm::length(p - glm::clamp(p, m_all.lo, m_all.hi));

  const int cx = static_cast<int>(fx);
  const int cy = static_cast<int>(fy);

  // Off the tiles: every footprint's within the box round them all.
  if (cx > m_tw * TILE - 1 || cy > m_th * TILE - 1)
    return glm::length(p - glm::clamp(p, m_all.lo, m_all.hi));

  const std::size_t t = tileAt(cx, cy);
  const float cell =
      m_bounds[t][static_cast<std::size_t>(cy % TILE) * TILE + cx % TILE];
  return std::max(0.0f, cell - SLACK);
}

bool ClearanceField::clear(glm::vec2 p, float r) const
{
  if (m_all.lo.x > m_all.hi.x)
    return true;

  if (!m_few.empty())
  {
    // A world of a few: each one's circle first, which needs no trig, and its
    // exact outline only when the circle's within reach.
    for (const Few& f : m_few)
    {
      const glm::vec2 d = p - f.solid.centre;
      const float out = f.reach + r;

      if (glm::dot(d, d) > out * out)
        continue;

      if (distanceTo(f.solid, f.axis, p) <= r)
        return false;
    }

    return true;
  }

  return at(p) > r;
}

Clearance ClearanceField::room(glm::vec2 p) const
{
  if (m_foot.empty())
    return {};

  const float fx = (p.x - m_origin.x) / CELL;
  const float fy = (p.y - m_origin.y) / CELL;
  const float lastX = static_cast<float>(m_tw * TILE),
              lastY = static_cast<float>(m_th * TILE);

  // Off the tiles: every footprint's within the box round them all.
  if (!(fx >= 0.0f && fy >= 0.0f && fx < lastX && fy < lastY))
    return {glm::length(p - glm::clamp(p, m_all.lo, m_all.hi))};

  const int cx = static_cast<int>(fx);
  const int cy = static_cast<int>(fy);

  const std::vector<Site>& tile = m_sites[tileAt(cx, cy)];

  if (tile.empty())
    return {REACH};

  const Site& s = tile[static_cast<std::size_t>(cy % TILE) * TILE + cx % TILE];

  if (s.nearest == NONE)
    return {REACH};

  // Each cell knows the footprint nearest its middle, which near where two
  // footprints' regions meet may not be the point's: the nearest of the four
  // cells whose middles surround the point is.
  float near = to(s.nearest, p);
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

      const uint32_t k =
          other[static_cast<std::size_t>(y % TILE) * TILE + x % TILE].nearest;

      if (k == NONE || std::find(seen, seen + count, k) != seen + count)
        continue;

      seen[count++] = k;
      near = std::min(near, to(k, p));
    }

  if (s.a == NONE)
    return {std::max(near, 0.0f)};

  // Down the middle between the edge's two footprints, half the difference of
  // the distances to them is the distance to it, to sub-cell precision; off
  // the edge's cell the grid's distance to it, less what the cells' middles
  // may be off, is a bound too.
  const float a = to(s.a, p);
  const float b = to(s.b, p);
  return {std::max(0.0f, std::min({near, a, b})),
          std::max(s.edge - SLACK, 0.5f * std::abs(a - b))};
}

void ClearanceField::make(int tx, int ty) const
{
  const int pad = static_cast<int>(std::ceil(REACH / CELL)) + 1;
  const int n = TILE + 2 * pad;
  const glm::vec2 lo =
      m_origin + (glm::vec2(static_cast<float>(tx), static_cast<float>(ty)) *
                      static_cast<float>(TILE) -
                  static_cast<float>(pad)) *
                     CELL;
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
  rasterOf(near,
           std::numeric_limits<float>::lowest(),
           std::numeric_limits<float>::max(),
           lo,
           CELL,
           n,
           n,
           0.71f * CELL,
           solid);
  const std::vector<float> field = distanceField(solid, n, n, CELL);
  std::vector<float>& tile = m_bounds[t];
  tile.resize(static_cast<std::size_t>(TILE) * TILE);

  for (int y = 0; y < TILE; ++y)
    for (int x = 0; x < TILE; ++x)
      tile[static_cast<std::size_t>(y) * TILE + x] = std::min(
          field[static_cast<std::size_t>(y + pad) * n + x + pad], REACH);
}

void ClearanceField::makeRoom(std::size_t t, int pad, int n, glm::vec2 lo) const
{
  // A tile with no footprint within REACH stays empty: every read in it is
  // REACH from one, with no edge.
  if (m_near[t].empty())
    return;

  const std::size_t cells = static_cast<std::size_t>(n) * n;
  thread_local std::vector<uint8_t> edges;
  thread_local std::vector<uint32_t> labels;
  thread_local std::vector<int32_t> nearest;
  thread_local std::vector<int32_t> nearestEdge;
  thread_local std::vector<uint32_t> sideA;
  thread_local std::vector<uint32_t> sideB;
  thread_local std::vector<uint8_t> solid;
  labels.assign(cells, NONE);
  solid.assign(cells, 0);

  // Each cell a footprint touches, labelled with the first to come.
  for (uint32_t k : m_near[t])
    forCellsNear(m_foot[k],
                 m_axes[k],
                 lo,
                 CELL,
                 n,
                 n,
                 0.71f * CELL,
                 [&](std::size_t i)
                 {
                   if (labels[i] == NONE)
                     labels[i] = k;

                   solid[i] = 1;
                 });

  distanceField(solid, n, n, CELL, &nearest);
  edges.assign(cells, 0);
  sideA.assign(cells, NONE);
  sideB.assign(cells, NONE);
  const float join = JOIN / CELL;
  const auto square = [](int dx, int dy) { return dx * dx + dy * dy; };

  // The integer medial axis: of two neighbouring free cells whose nearest
  // solid cells are more than JOIN apart, the one nearer the middle between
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

  const std::vector<float> toEdge =
      distanceField(edges, n, n, CELL, &nearestEdge);
  std::vector<Site>& tile = m_sites[t];
  tile.resize(static_cast<std::size_t>(TILE) * TILE);

  for (int y = 0; y < TILE; ++y)
    for (int x = 0; x < TILE; ++x)
    {
      const std::size_t i = static_cast<std::size_t>(y + pad) * n + x + pad;
      Site& s = tile[static_cast<std::size_t>(y) * TILE + x];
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
  const int tx = cx / TILE;
  const int ty = cy / TILE;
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

float ClearanceField::to(uint32_t k, glm::vec2 p) const
{
  return distanceTo(m_foot[k], m_axes[k], p);
}

} // namespace sfs::nav
